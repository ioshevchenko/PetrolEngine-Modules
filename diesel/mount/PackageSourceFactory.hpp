#ifndef PETROLENGINE_PACKAGESOURCEFACTORY_HPP
#define PETROLENGINE_PACKAGESOURCEFACTORY_HPP
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "core/Package/IPackageSource.hpp"

namespace core::package {
    // Profile-owned directory overlay policy passed to the generic Diesel mount helpers.
    struct DieselOverlayConfig {
        std::vector<std::filesystem::path> roots;
        std::vector<std::string> allowedExtensions;
        int priority = 0;
    };

    [[nodiscard]] bool hasDieselPackageIndex(const std::filesystem::path& assetsDir);

    // Detects the on-disk index and builds the matching source.
    // Throws std::runtime_error if no known package format is present.
    // languageHash = Hash64(language name) selects the localized asset variant (0 = default).
    std::unique_ptr<IPackageSource> makePackageSource(const std::filesystem::path& assets_dir,
                                                      uint64_t languageHash = 0);

    // Mounts the base packages and the caller-configured override directories.
    std::unique_ptr<IPackageSource> makeDieselMountedSource(const std::filesystem::path& assetsDir,
                                                            uint64_t languageHash,
                                                            const DieselOverlayConfig& overlays);

    // Mount manager with the caller-configured override directories only; a game mount adds the base.
    std::unique_ptr<IPackageSource> makeDieselOverlaySource(const std::filesystem::path& assetsDir,
                                                             uint64_t languageHash,
                                                             const DieselOverlayConfig& overlays);
}
#endif
