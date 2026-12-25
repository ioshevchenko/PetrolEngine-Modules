#include "BundlePackageSource.hpp"

#include <charconv>
#include <cstdio>
#include <fstream>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include "core/Math/Hash64.hpp"

namespace core::package {

    namespace {
        std::filesystem::path findBundleDatabase(const std::filesystem::path& assets_dir) {
            if (std::filesystem::is_regular_file(assets_dir / "bundle_db.blb"))
                return assets_dir / "bundle_db.blb";
            if (std::filesystem::is_regular_file(assets_dir / "all.blb"))
                return assets_dir / "all.blb";
            return assets_dir / "bundle_db.blb";
        }
    }

    BundlePackageSource::BundlePackageSource(const std::filesystem::path& assets_dir,
                                             BundleLoadPolicy policy)
      : m_assets(assets_dir)
      , m_db(findBundleDatabase(assets_dir))
      , m_all(assets_dir, "all")
      , m_policy(policy)
    {
        if (m_policy == BundleLoadPolicy::OnDemand) scanOnDemandHeaders();
        m_language = m_db.language_repr(core::math::Hash64::hashString("russian", 0));
    }

    void BundlePackageSource::scanOnDemandHeaders() {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::directory_iterator it(m_assets, ec);
        if (ec) return;

        constexpr std::string_view suffix = "_h.bundle";
        for (const fs::directory_iterator end; it != end; it.increment(ec)) {
            if (ec) break;
            std::error_code entry_ec;
            if (!it->is_regular_file(entry_ec) || entry_ec) continue;

            const auto filename = it->path().filename().string();
            if (!filename.ends_with(suffix) || filename == "all_h.bundle") continue;

            const std::string_view stem(filename.data(), filename.size() - suffix.size());
            uint64_t package_hash = 0;
            const auto [number_end, parse_error] =
                std::from_chars(stem.data(), stem.data() + stem.size(), package_hash, 16);
            if (parse_error != std::errc{} || number_end != stem.data() + stem.size()) continue;

            std::ifstream file(it->path(), std::ios::binary);
            if (!file) continue;

            uint32_t header[4];
            if (!file.read(reinterpret_cast<char*>(header), sizeof(header))) continue;
            const uint32_t count = header[1];
            if (count != header[2] || count == 0) continue;

            const auto entries_offset = static_cast<uint64_t>(header[3]) + 4;
            file.seekg(static_cast<std::streamoff>(entries_offset), std::ios::beg);
            if (!file) continue;

            for (uint32_t i = 0; i < count; ++i) {
                uint32_t entry[2];
                if (!file.read(reinterpret_cast<char*>(entry), sizeof(entry))) break;
                m_on_demand_index.try_emplace(entry[0], package_hash);
            }
        }
    }

    void BundlePackageSource::load(uint64_t package_hash) {
        std::lock_guard lock(m_mutex);
        if (m_loaded.contains(package_hash)) return;

        char hex[17];
        std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)package_hash);

        auto header_path = m_assets / (std::string(hex) + "_h.bundle");
        if (!std::filesystem::exists(header_path))
            return;

        auto base = m_assets / hex;
        auto bundle = std::make_shared<const Bundle>(base);

        std::printf("[bundle] load(%s) — %zu files\n", hex, bundle->file_count());

        m_loaded[package_hash] = std::move(bundle);
    }

    void BundlePackageSource::unload(uint64_t package_hash) {
        std::lock_guard lock(m_mutex);
        m_loaded.erase(package_hash);
    }

    bool BundlePackageSource::loaded(uint64_t package_hash) const {
        std::lock_guard lock(m_mutex);
        return m_loaded.contains(package_hash);
    }

    bool BundlePackageSource::package_exists(uint64_t package_hash) const {
        char hex[17];
        std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)package_hash);
        auto header_path = m_assets / (std::string(hex) + "_h.bundle");
        return std::filesystem::exists(header_path);
    }

    bool BundlePackageSource::exists(uint64_t path_hash, uint64_t ext_hash) const {
        return m_db.find(path_hash, ext_hash).has_value();
    }

    bool BundlePackageSource::has(uint64_t path_hash, uint64_t ext_hash) const {
        std::lock_guard lock(m_mutex);
        auto entry = m_db.find(path_hash, ext_hash);
        if (!entry) return false;

        for (auto& [_, bundle] : m_loaded) {
            if (bundle->has(entry->file_id)) return true;
        }
        if (m_all.has(entry->file_id)) return true;
        return m_policy == BundleLoadPolicy::OnDemand && m_on_demand_index.contains(entry->file_id);
    }

    std::optional<AssetData> BundlePackageSource::read(uint64_t path_hash, uint64_t ext_hash) {
        std::lock_guard lock(m_mutex);
        auto entry = m_db.find(path_hash, ext_hash);
        if (!entry) return std::nullopt;

        for (const auto& [_, bundle] : m_loaded) {
            if (auto data = bundle->read(entry->file_id))
                return AssetData(*data, bundle);
        }
        if (auto data = m_all.readOwned(entry->file_id))
            return data;
        if (m_policy != BundleLoadPolicy::OnDemand) return std::nullopt;

        const auto indexed = m_on_demand_index.find(entry->file_id);
        if (indexed == m_on_demand_index.end()) return std::nullopt;

        const uint64_t package_hash = indexed->second;
        std::shared_ptr<const Bundle> bundle;
        if (const auto cached = m_loaded.find(package_hash); cached != m_loaded.end()) {
            bundle = cached->second;
        } else {
            char hex[17];
            std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)package_hash);
            auto header_path = m_assets / (std::string(hex) + "_h.bundle");
            if (!std::filesystem::exists(header_path)) return std::nullopt;

            bundle = std::make_shared<const Bundle>(m_assets / hex);
            m_loaded.emplace(package_hash, bundle);
        }

        if (auto data = bundle->read(entry->file_id))
            return AssetData(*data, bundle);
        return std::nullopt;
    }

    std::vector<AssetRef> BundlePackageSource::findByExtension(uint64_t ext_hash) const {
        std::vector<AssetRef> result;

        auto preferred = m_db.find_all(ext_hash, m_language);
        std::unordered_set<uint64_t> seen;
        seen.reserve(preferred.size());
        result.reserve(preferred.size());
        for (auto& e : preferred) {
            seen.insert(e.path_hash);
            result.push_back(AssetRef{e.path_hash, e.extension_hash, e.language});
        }

        auto base = m_db.find_all(ext_hash, 0);
        for (auto& e : base) {
            if (seen.contains(e.path_hash)) continue;
            result.push_back(AssetRef{e.path_hash, e.extension_hash, e.language});
        }

        return result;
    }

}
