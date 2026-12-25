#include "test_main.hpp"
#include "diesel/formats/DistributionConfig.hpp"
#include <string>

TEST_CASE(apply_overrides_empty_mm_falls_back_to_distribution) {
    core::SystemInfoConfig cfg; cfg.distribution = "STEAM"; cfg.matchmakingDistribution = "";
    core::applyNetworkOverrides(cfg, false, false);
    CHECK_EQ(cfg.matchmakingDistribution, std::string("STEAM"));
    CHECK_EQ(cfg.matchmaking, std::string("MM_STEAM"));
}

TEST_CASE(apply_overrides_steamMM_wins) {
    core::SystemInfoConfig cfg; cfg.distribution = "STEAM"; cfg.matchmakingDistribution = "EPIC";
    core::applyNetworkOverrides(cfg, true, false);
    CHECK_EQ(cfg.matchmakingDistribution, std::string("STEAM"));
    CHECK_EQ(cfg.matchmaking, std::string("MM_STEAM"));
}

#include "diesel/formats/Distribution.hpp"
#include "diesel/runtime/SystemInfo.hpp"

TEST_CASE(distribution_type_reflects_config) {
    core::SystemInfoConfig cfg;
    cfg.distribution = "STEAM";
    cfg.matchmakingDistribution = "EPIC";
    cfg.matchmaking = "MM_EPIC";
    core::SystemInfo systemInfo(cfg);
    CHECK(core::Distribution::instance().type() == core::Idstring("STEAM"));
    CHECK(core::DistributionMatchmaking::instance().type() == core::Idstring("EPIC"));
}
