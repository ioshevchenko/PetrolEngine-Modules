#pragma once

#include "core/Package/IGameMount.hpp"
#include "core/Package/IPackageSource.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>

namespace core::package {
    std::unique_ptr<IGameMount> makePd2Mount(uint64_t languageHash = 0);
    std::unique_ptr<IGameMount> makePdthMount(uint64_t languageHash = 0);
    std::unique_ptr<IGameMount> makeRaidMount(uint64_t languageHash = 0);

    // PAYDAY 2 base packages plus the PD2 override directories and allowed extension policy.
    std::unique_ptr<IPackageSource> makePd2Mounts(const std::filesystem::path& assetsDir,
                                                   uint64_t languageHash);

    // PAYDAY 2 override directories only; the game mount (pd2) adds the base.
    std::unique_ptr<IPackageSource> makePd2OverlayMounts(const std::filesystem::path& assetsDir,
                                                          uint64_t languageHash);
}
