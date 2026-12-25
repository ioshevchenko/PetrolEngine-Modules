#ifndef PETROLENGINE_BUNDLEPACKAGESOURCE_HPP
#define PETROLENGINE_BUNDLEPACKAGESOURCE_HPP
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "core/Package/IPackageSource.hpp"
#include "Bundle.hpp"
#include "BundleDatabase.hpp"
#include "MultiBundle.hpp"

namespace core::package {

    enum class BundleLoadPolicy { ExplicitPackages, OnDemand };

    class BundlePackageSource : public IPackageSource {
    public:
        explicit BundlePackageSource(const std::filesystem::path& assets_dir,
                                     BundleLoadPolicy policy = BundleLoadPolicy::ExplicitPackages);

        [[nodiscard]] PackageFormat format() const override { return PackageFormat::Bundle; }

        [[nodiscard]] bool exists(uint64_t path_hash, uint64_t ext_hash) const override;
        [[nodiscard]] bool has(uint64_t path_hash, uint64_t ext_hash) const override;
        [[nodiscard]] std::optional<AssetData>
            read(uint64_t path_hash, uint64_t ext_hash) override;
        [[nodiscard]] std::vector<AssetRef> findByExtension(uint64_t ext_hash) const override;

        void load(uint64_t package_hash) override;
        void unload(uint64_t package_hash) override;
        [[nodiscard]] bool loaded(uint64_t package_hash) const override;
        [[nodiscard]] bool package_exists(uint64_t package_hash) const override;

    private:
        void scanOnDemandHeaders();

        std::filesystem::path m_assets;
        BundleDatabase m_db;
        MultiBundle m_all;
        BundleLoadPolicy m_policy;
        // file_id -> package_hash. Populated only in OnDemand mode before sharing.
        std::unordered_map<uint32_t, uint64_t> m_on_demand_index;
        // Guards loaded bundles and lazy data-file opens in m_all.
        mutable std::mutex m_mutex;
        std::unordered_map<uint64_t, std::shared_ptr<const Bundle>> m_loaded;
        uint32_t m_language = 0;
    };

}
#endif
