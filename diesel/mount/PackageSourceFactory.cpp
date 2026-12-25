#include "PackageSourceFactory.hpp"
#include "CratePackageSource.hpp"
#include "BundlePackageSource.hpp"
#include "core/Package/MountManager.hpp"
#include <stdexcept>

namespace core::package {
    namespace {
        std::optional<PackageFormat> detectPackageFormat(const std::filesystem::path& assetsDir) {
            namespace fs = std::filesystem;
            if (fs::is_regular_file(assetsDir / "crates.properties")) return PackageFormat::Crate;
            if (fs::is_regular_file(assetsDir / "bundle_db.blb")) return PackageFormat::Bundle;
            if (fs::is_regular_file(assetsDir / "all.blb")) return PackageFormat::Bundle;
            return std::nullopt;
        }
    }

    namespace {
        MountManager::DirectoryOverlays toMountOverlays(const DieselOverlayConfig& config) {
            return MountManager::DirectoryOverlays{
                config.roots, config.allowedExtensions, config.priority
            };
        }
    }

    bool hasDieselPackageIndex(const std::filesystem::path& assetsDir) {
        return detectPackageFormat(assetsDir).has_value();
    }

    std::unique_ptr<IPackageSource> makePackageSource(const std::filesystem::path& assets_dir,
                                                      uint64_t languageHash) {
        const auto format = detectPackageFormat(assets_dir);
        if (format == PackageFormat::Crate)
            return std::make_unique<CratePackageSource>(assets_dir, languageHash);
        if (format == PackageFormat::Bundle)
            return std::make_unique<BundlePackageSource>(assets_dir);
        const auto path = assets_dir.u8string();
        throw std::runtime_error(std::string("No package index found in ") + reinterpret_cast<const char*>(path.c_str()) +
                                 ". Expected crates.properties, bundle_db.blb or all.blb.");
        // To add a format: detect its index file here and return a new IPackageSource.
    }

    std::unique_ptr<IPackageSource> makeDieselMountedSource(const std::filesystem::path& assetsDir,
                                                            uint64_t languageHash,
                                                            const DieselOverlayConfig& overlays) {
        auto base = makePackageSource(assetsDir, languageHash);
        auto mounts = std::make_unique<MountManager>(base->format(), toMountOverlays(overlays));
        mounts->mount("diesel_base", std::move(base), 0);
        mounts->reloadDirectoryOverlays();
        return mounts;
    }

    std::unique_ptr<IPackageSource> makeDieselOverlaySource(const std::filesystem::path& assetsDir,
                                                            uint64_t languageHash,
                                                            const DieselOverlayConfig& overlays) {
        const auto format = detectPackageFormat(assetsDir);
        if (!format) {
            const auto path = assetsDir.u8string();
            throw std::runtime_error(std::string("No package index found in ") +
                                     reinterpret_cast<const char*>(path.c_str()) +
                                     ". Expected crates.properties, bundle_db.blb or all.blb.");
        }
        (void)languageHash;
        auto mounts = std::make_unique<MountManager>(*format, toMountOverlays(overlays));
        mounts->reloadDirectoryOverlays();
        return mounts;
    }
}
