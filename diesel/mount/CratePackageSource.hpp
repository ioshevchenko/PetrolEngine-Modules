#ifndef PETROLENGINE_CRATEPACKAGESOURCE_HPP
#define PETROLENGINE_CRATEPACKAGESOURCE_HPP
#include <cstddef>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "core/Package/IPackageSource.hpp"
#include "core/Package/MappedFile.h"

namespace core::package {

    class CratePackageSource : public IPackageSource {
    public:
        // languageHash = Hash64(language name, e.g. "russian"); selects which localized asset
        // variant wins. 0 / unknown falls back to the default (flag 0 = master/english) assets.
        explicit CratePackageSource(const std::filesystem::path& assets_dir, uint64_t languageHash = 0);

        [[nodiscard]] PackageFormat format() const override { return PackageFormat::Crate; }

        [[nodiscard]] bool exists(uint64_t path_hash, uint64_t ext_hash) const override;
        [[nodiscard]] bool has(uint64_t path_hash, uint64_t ext_hash) const override;
        [[nodiscard]] std::optional<AssetData>
            read(uint64_t path_hash, uint64_t ext_hash) override;
        [[nodiscard]] std::vector<AssetRef> findByExtension(uint64_t ext_hash) const override;

        void load(uint64_t) override {}          // all crates mounted at ctor
        void unload(uint64_t) override {}
        [[nodiscard]] bool loaded(uint64_t) const override { return true; }
        [[nodiscard]] bool package_exists(uint64_t) const override { return true; }

    private:
        struct Located { MappedFile* crate; uint64_t offset, comp_size, decomp_size, ext_hash; uint64_t path_hash; uint32_t lang_flag; };
        // Preference of a variant's language flag for the selected language: exact match wins over
        // the default (flag 0) master, which wins over any other language.
        int langScore(uint32_t flag) const { return flag == m_selectedFlag ? 2 : (flag == 0 ? 1 : 0); }
        static uint64_t key(uint64_t path_hash, uint64_t ext_hash) { return path_hash ^ (ext_hash * 1099511628211ull); }

        std::vector<std::unique_ptr<MappedFile>> m_crates;      // owns mmaps
        std::unordered_map<uint64_t, Located> m_index;          // (name,type) -> location
        // ext_hash -> the path_hashes carrying it. Built once, after mounting, from the
        // final m_index (so overridden entries are not double-listed). Without it
        // findByExtension is a linear scan of ~276k entries, and PackageManager::loadStrings
        // calls it on every package load.
        std::unordered_map<uint64_t, std::vector<uint64_t>> m_by_ext;
        // Inflated blobs, held WEAKLY: the buffer lives exactly as long as some caller
        // still holds the AssetData it came from. A strong cache here would be a leak by
        // construction — 97% of the shipped volume is texture/stream/movie/model, whose
        // raw bytes are dead the moment they reach the GPU or a decoder, and nothing ever
        // unloads them (crate `unload()` is a no-op). Keeping the entry lets repeat and
        // overlapping reads share one buffer without pinning it forever.
        using Blob = std::vector<uint8_t>;
        std::mutex m_cacheMutex;
        std::unordered_map<uint64_t, std::weak_ptr<const Blob>> m_cache;

        // ...with one exception. A weak-only cache would re-inflate small assets that are
        // read, parsed and dropped over and over — material_config on every unit spawn,
        // fonts, gui XML. So blobs under kHotBlobMax are also held strongly, oldest-out,
        // within a fixed byte budget. The ceiling deliberately sits far below a texture
        // (they average ~660 KB), so the types that motivated the weak cache can never
        // enter this one.
        static constexpr std::size_t kHotBlobMax = 64u * 1024;
        static constexpr std::size_t kHotBudget  = 64u * 1024 * 1024;
        void retainHot(const std::shared_ptr<const Blob>& blob);
        std::deque<std::shared_ptr<const Blob>> m_hot;
        std::size_t m_hotBytes = 0;
        uint32_t m_selectedFlag = 0;                            // language flag for the selected language
    };

}
#endif
