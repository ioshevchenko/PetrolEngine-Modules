#include "DieselGameMount.hpp"
#include "BundlePackageSource.hpp"
#include "PackageSourceFactory.hpp"
#include "core/Package/GameDiscovery.hpp"

namespace core::package {
    DieselGameMount::DieselGameMount(std::string id, std::string title, uint32_t appId, uint64_t languageHash)
        : m_id(std::move(id)), m_title(std::move(title)), m_appId(appId), m_languageHash(languageHash) {}

    void DieselGameMount::initialize(const GameDiscoveryContext& ctx) {
        auto directory = ctx.overridePath(m_id);
        if (!directory) directory = ctx.getAppDirectory(m_appId);

        m_installDir.clear();
        m_assetsDir.clear();
        if (directory) {
            std::error_code ec;
            if (hasDieselPackageIndex(*directory)) {
                // Explicit --assets / profile override can point straight at the assets dir.
                m_installDir = *directory;
                m_assetsDir = std::move(*directory);
            } else if (std::filesystem::is_directory(*directory / "assets", ec)) {
                m_installDir = std::move(*directory);
                m_assetsDir = m_installDir / "assets";
            }
        }
    }

    std::shared_ptr<IPackageSource> DieselGameMount::mount() {
        if (!m_source && isInstalled()) {
            const auto& assetsDir = m_assetsDir;
            if (!std::filesystem::is_regular_file(assetsDir / "crates.properties") &&
                (std::filesystem::is_regular_file(assetsDir / "bundle_db.blb") ||
                 std::filesystem::is_regular_file(assetsDir / "all.blb"))) {
                m_source = std::make_shared<BundlePackageSource>(assetsDir, BundleLoadPolicy::OnDemand);
            } else {
                m_source = makePackageSource(assetsDir, m_languageHash);
            }
        }
        return m_source;
    }

    void DieselGameMount::unmount() noexcept {
        m_source.reset();
    }
}
