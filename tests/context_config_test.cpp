#include "test_main.hpp"
#include "diesel/formats/ContextLoader.hpp"
#include "diesel/formats/DistributionCredentials.hpp"
#include <string>
#include <vector>
#include <cstdint>

static std::vector<uint8_t> bytesOf(const std::string& s) { return {s.begin(), s.end()}; }

TEST_CASE(parse_context_3x_game_config) {
    auto xml = bytesOf(R"(<context>
      <game_name short_name="PAYDAY 2" long_name="PAYDAY 2" full_name="PAYDAY 2"/>
      <script exec="core/lib/CoreEntry" core="core"/>
      <distribution distribution="steam" matchmaking_distribution="epic"/>
      <steam id="218620"/>
      <epic product_name="PAYDAY 2" product_id="pid" client_id="cid"
            client_secret="sec" sandbox_id="sb" deployment_id="dep"/>
    </context>)");
    diesel::ContextConfig c = diesel::parseContext(xml);
    CHECK_EQ(c.gameNameFull, std::string("PAYDAY 2"));
    CHECK_EQ(c.scriptExec, std::string("core/lib/CoreEntry"));
    CHECK_EQ(c.distribution, std::string("steam"));
    CHECK_EQ(c.matchmakingDistribution, std::string("epic"));
    CHECK_EQ(c.steamAppId, std::string("218620"));
    CHECK_EQ(c.epic.productId, std::string("pid"));
    CHECK_EQ(c.epic.clientSecret, std::string("sec"));
    CHECK_EQ(c.epic.deploymentId, std::string("dep"));
}

TEST_CASE(parse_context_2x_has_no_distribution) {
    auto xml = bytesOf(R"(<context>
      <game_name short_name="PAYDAY 2" long_name="PAYDAY 2" full_name="PAYDAY 22"/>
      <script exec="core/lib/CoreEntry" core="core"/>
    </context>)");
    diesel::ContextConfig c = diesel::parseContext(xml);
    CHECK_EQ(c.gameNameFull, std::string("PAYDAY 22"));
    CHECK(c.distribution.empty());
    CHECK(c.steamAppId.empty());
    CHECK(c.epic.clientId.empty());
}

TEST_CASE(distribution_credentials_seed_from_context) {
    diesel::ContextConfig c;
    c.steamAppId = "218620";
    c.epic.clientId = "cid";
    core::DistributionCredentials::init(c.steamAppId, c.epic);
    CHECK_EQ(core::DistributionCredentials::instance()->steamAppId(), std::string("218620"));
    CHECK_EQ(core::DistributionCredentials::instance()->epic().clientId, std::string("cid"));
}
