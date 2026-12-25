#include "CratePackageSource.hpp"
#include "CrateFormat.hpp"
#include <zlib.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>

namespace core::package {

    CratePackageSource::CratePackageSource(const std::filesystem::path& assets_dir, uint64_t languageHash) {
        // Resolve the selected language to its asset flag via crates.properties: every
        // localized asset (e.g. .strings) stores 15+ variants under the same (name,type) key,
        // distinguished by CrateAssetEntry.flags == the language flag. Without this we'd keep an
        // arbitrary variant (whichever crate mounts last) and show the wrong language.
        {
            std::error_code ec;
            auto propPath = assets_dir / "crates.properties";
            if (std::filesystem::exists(propPath, ec)) {
                MappedFile prop(propPath);
                for (auto& [h, f] : parseCratesLanguages(prop.bytes()))
                    if (h == languageHash) { m_selectedFlag = f; break; }
            }
        }

        // Collect *.crate and mount in the engine's own layering order: ascending header
        // `priority`, so a higher-priority crate is mounted later and overrides. Filename is only
        // a tie-breaker for the many
        // crates that share priority 0. Sorting by name alone would be wrong the moment a
        // patch_10_* appears, since it sorts before patch_2_*.
        std::vector<std::pair<uint16_t, std::filesystem::path>> crates;
        for (auto& e : std::filesystem::directory_iterator(assets_dir)) {
            if (!e.is_regular_file() || e.path().extension() != ".crate") continue;
            // Header only: 16 bytes, no need to map the whole (often multi-GB) crate yet.
            uint16_t prio = 0;
            std::array<uint8_t, 16> hdr{};
            std::ifstream f(e.path(), std::ios::binary);
            if (f.read(reinterpret_cast<char*>(hdr.data()), hdr.size())) {
                if (auto h = parseCrateHeader(hdr)) prio = h->priority;
                // A bad header is left at priority 0; parseCrateTable below reports it.
            }
            crates.emplace_back(prio, e.path());
        }
        std::sort(crates.begin(), crates.end(), [](auto& a, auto& b){
            if (a.first != b.first) return a.first < b.first;
            return a.second.filename() < b.second.filename();
        });

        for (auto& [prio, p] : crates) {
            auto mf = std::make_unique<MappedFile>(p);
            auto table = parseCrateTable(mf->bytes());
            if (!table) { std::printf("[crate] bad table: %s\n", p.string().c_str()); continue; }
            MappedFile* raw = mf.get();
            for (auto& e : *table) {
                Located loc{raw, e.offset, e.comp_size, e.decomp_size, e.type_id, e.name_id,
                            static_cast<uint32_t>(e.flags)};
                auto k = key(e.name_id, e.type_id);
                auto it = m_index.find(k);
                // Language-aware override: keep the variant that best matches the selected language.
                // On an equal score a later crate still wins, i.e. the higher-priority one.
                if (it == m_index.end() || langScore(loc.lang_flag) >= langScore(it->second.lang_flag))
                    m_index[k] = loc;
            }
            m_crates.push_back(std::move(mf));
        }
        // Build the extension index once the winning variant of every asset is settled.
        for (auto& [k, L] : m_index) m_by_ext[L.ext_hash].push_back(L.path_hash);

        std::printf("[crate] mounted %zu crate(s), %zu assets, %zu types, langFlag=%u\n",
                    m_crates.size(), m_index.size(), m_by_ext.size(), m_selectedFlag);
    }

    bool CratePackageSource::exists(uint64_t path_hash, uint64_t ext_hash) const {
        auto it = m_index.find(key(path_hash, ext_hash));
        if (it == m_index.end()) return false;
        return it->second.path_hash == path_hash && it->second.ext_hash == ext_hash;
    }
    bool CratePackageSource::has(uint64_t path_hash, uint64_t ext_hash) const {
        return exists(path_hash, ext_hash);
    }

    void CratePackageSource::retainHot(const std::shared_ptr<const Blob>& blob) {
        if (!blob || blob->size() > kHotBlobMax) return;
        m_hot.push_back(blob);
        m_hotBytes += blob->size();
        while (m_hotBytes > kHotBudget && !m_hot.empty()) {
            m_hotBytes -= m_hot.front()->size();
            m_hot.pop_front();
        }
    }

    std::optional<AssetData>
    CratePackageSource::read(uint64_t path_hash, uint64_t ext_hash) {
        std::lock_guard lock(m_cacheMutex);
        uint64_t k = key(path_hash, ext_hash);
        if (auto c = m_cache.find(k); c != m_cache.end()) {
            if (auto live = c->second.lock())
                return AssetData(std::span<const uint8_t>(*live), live);
            m_cache.erase(c);  // last holder let go; re-inflate below
        }
        auto it = m_index.find(k);
        if (it == m_index.end()) return std::nullopt;
        const Located& L = it->second;
        if (L.path_hash != path_hash || L.ext_hash != ext_hash) return std::nullopt;
        auto file = L.crate->bytes();
        if (L.offset > file.size() || L.comp_size > file.size() - L.offset) return std::nullopt;

        // comp_size == 0 marks an UNCOMPRESSED asset: the stored bytes ARE the payload (stored
        // size == decomp_size, verified byte-exact on real 3.0 crates — e.g. the type that was
        // failing zlib with rc=-3). Copy them directly instead of inflating.
        // An uncompressed asset is still copied out of the mapping rather than borrowed:
        // it shares the cache slot and lifetime rules with the inflated ones, and the
        // saving would not be worth two different ownership stories in one function.
        if (L.comp_size == 0) {
            if (L.decomp_size > file.size() - L.offset) return std::nullopt;
            auto raw = std::make_shared<Blob>(file.data() + L.offset,
                                              file.data() + L.offset + L.decomp_size);
            m_cache[k] = raw;
            retainHot(raw);
            return AssetData(std::span<const uint8_t>(*raw), raw);
        }

        std::shared_ptr<Blob> out;
        try {
            out = std::make_shared<Blob>(L.decomp_size);
        } catch (const std::bad_alloc&) {
            return std::nullopt;
        }
        uLongf dlen = (uLongf)out->size();
        int rc = uncompress(out->data(), &dlen, file.data() + L.offset, (uLong)L.comp_size);
        if (rc != Z_OK || dlen != L.decomp_size) {
            std::printf("[crate] inflate failed rc=%d for %016llx/%016llx\n",
                        rc, (unsigned long long)path_hash, (unsigned long long)ext_hash);
            return std::nullopt;
        }
        m_cache[k] = out;
        retainHot(out);
        return AssetData(std::span<const uint8_t>(*out), out);
    }

    std::vector<AssetRef> CratePackageSource::findByExtension(uint64_t ext_hash) const {
        std::vector<AssetRef> out;
        auto it = m_by_ext.find(ext_hash);
        if (it == m_by_ext.end()) return out;
        out.reserve(it->second.size());
        for (uint64_t path_hash : it->second) out.push_back(AssetRef{path_hash, ext_hash, 0});
        return out;
    }

}
