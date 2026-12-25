#include "Pd2Mounts.hpp"

#include "diesel/mount/DieselGameMount.hpp"
#include "diesel/mount/PackageSourceFactory.hpp"

#include <filesystem>

namespace core::package {
    namespace {
        DieselOverlayConfig pd2OverlayConfig(const std::filesystem::path& assetsDir) {
            const auto root = std::filesystem::absolute(assetsDir);
            return DieselOverlayConfig{
                {root / "mod_overrides", root / "assets" / "mod_overrides"},
                {
                    // PAYDAY 2 Update 42.
                    "texture", "material_config", "animation", "model", "bnk", "stream",
                    // Legacy override types documented by the Bundle Modder maintainers.
                    "font", "merged_font", "effect",
                    // PAYDAY 2 Update 242.
                    "object", "cooked_physics", "environment", "scene", "movie", "shaders",
                    "post_processor", "render_template_database", "decals", "camera_shakes", "world_sounds"
                },
                100
            };
        }
    }

    std::unique_ptr<IGameMount> makePd2Mount(uint64_t languageHash) {
        return std::make_unique<DieselGameMount>("pd2", "PAYDAY 2", 218620, languageHash);
    }

    std::unique_ptr<IGameMount> makePdthMount(uint64_t languageHash) {
        return std::make_unique<DieselGameMount>("pdth", "PAYDAY: The Heist", 24240, languageHash);
    }

    std::unique_ptr<IGameMount> makeRaidMount(uint64_t languageHash) {
        return std::make_unique<DieselGameMount>("raid", "RAID: World War II", 414740, languageHash);
    }

    std::unique_ptr<IPackageSource> makePd2Mounts(const std::filesystem::path& assetsDir,
                                                  uint64_t languageHash) {
        return makeDieselMountedSource(assetsDir, languageHash, pd2OverlayConfig(assetsDir));
    }

    std::unique_ptr<IPackageSource> makePd2OverlayMounts(const std::filesystem::path& assetsDir,
                                                         uint64_t languageHash) {
        return makeDieselOverlaySource(assetsDir, languageHash, pd2OverlayConfig(assetsDir));
    }
}
