#ifndef PETROLENGINE_DISTRIBUTIONCONFIG_HPP
#define PETROLENGINE_DISTRIBUTIONCONFIG_HPP
#include "diesel/runtime/Configs.hpp"

namespace core {
    // cfg.distribution / cfg.matchmakingDistribution are pre-filled (uppercased) from the
    // context. Apply cmdline overrides and derive the 2.x matchmaking string.
    void applyNetworkOverrides(SystemInfoConfig& cfg, bool forceSteamMM, bool forceEpicMM);
}
#endif
