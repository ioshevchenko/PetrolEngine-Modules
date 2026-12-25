#include "DistributionConfig.hpp"

namespace core {
    void applyNetworkOverrides(SystemInfoConfig& cfg, bool forceSteamMM, bool forceEpicMM) {
        if (cfg.matchmakingDistribution.empty())
            cfg.matchmakingDistribution = cfg.distribution;
        if (forceSteamMM) cfg.matchmakingDistribution = "STEAM";
        if (forceEpicMM)  cfg.matchmakingDistribution = "EPIC";
        cfg.matchmaking = "MM_" + cfg.matchmakingDistribution;
    }
}
