// Steam completion contracts.
// All tests use the injected backends; no live Steam call is made.
#include "test_main.hpp"
#include "source/SAHandler.hpp"
#include "source/LobbyBrowser.hpp"
#include "source/InventoryHandler.hpp"

using network::LobbyBrowser;
using network::steam::InventoryHandler;
using network::steam::InventoryItem;
using network::steam::SAHandler;

namespace {
    constexpr uint64 kApp = 218620;
    constexpr uint64 kSelf = 76561198000000001ULL;

    struct SaFake {
        int storeCalls = 0;
        bool storeResult = true;
        int globalCalls = 0;
        int lastDays = 0;
        int cancelCalls = 0;
        int currentCalls = 0;
        bool loggedOn = true;
        SteamAPICall_t nextCall = 1;

        SAHandler::Backend backend() {
            SAHandler::Backend b;
            b.gameId = kApp;
            b.userId = kSelf;
            b.loggedOn = [this] { return loggedOn; };
            b.requestCurrent = [this] { ++currentCalls; return nextCall++; };
            b.store = [this] { ++storeCalls; return storeResult; };
            b.requestGlobal = [this](int days) { ++globalCalls; lastDays = days; return nextCall++; };
            b.cancelGlobal = [this] { ++cancelCalls; };
            return b;
        }
    };
}

// ---- SAHandler ------------------------------------------------------------------------------

TEST_CASE(sa_store_data_only_marks_dirty_until_update_tick) {
    SaFake f;
    SAHandler h(f.backend());
    h.storeData();
    h.storeData();
    h.storeData();
    CHECK_EQ(f.storeCalls, 0);
    h.update();
    CHECK_EQ(f.storeCalls, 1); // coalesced: ONE StoreStats for N store_data calls
    h.update();
    CHECK_EQ(f.storeCalls, 1); // dirty flag cleared
    h.storeData();
    h.update();
    CHECK_EQ(f.storeCalls, 2);
}

TEST_CASE(sa_store_failure_is_not_reported_synchronously) {
    SaFake f;
    f.storeResult = false; // StoreStats returns false: native ignores the return value
    SAHandler h(f.backend());
    std::vector<std::string> got;
    h.statsStoreCallback([&](const std::string& s) { got.push_back(s); });
    h.storeData();
    h.update();
    CHECK(got.empty());
}

TEST_CASE(sa_store_callback_receives_status_string_on_success_and_failure) {
    SaFake f;
    SAHandler h(f.backend());
    std::vector<std::string> got;
    h.statsStoreCallback([&](const std::string& s) { got.push_back(s); });
    h.receiveStore(kApp, k_EResultOK);
    h.receiveStore(kApp, k_EResultFail);
    h.receiveStore(kApp + 1, k_EResultOK); // other game: ignored
    CHECK_EQ(got.size(), size_t(2));
    CHECK_EQ(got[0], std::string("success:stats"));
    CHECK_EQ(got[1], std::string("failed(2):stats"));
}

TEST_CASE(sa_refresh_global_stats_uses_60_days) {
    SaFake f;
    SAHandler h(f.backend());
    h.refreshGlobalStats();
    CHECK_EQ(f.globalCalls, 1);
    CHECK_EQ(f.lastDays, 60);
}

TEST_CASE(sa_refresh_global_stats_reissues_and_cancels_previous) {
    SaFake f;
    SAHandler h(f.backend());
    h.refreshGlobalStats();
    CHECK_EQ(f.cancelCalls, 0);
    h.refreshGlobalStats(); // still pending: native cancels and re-issues
    CHECK_EQ(f.globalCalls, 2);
    CHECK_EQ(f.cancelCalls, 1);
    CHECK_EQ(f.lastDays, 60);
}

TEST_CASE(sa_global_stats_callback_gets_one_bool_and_fires_on_failure) {
    SaFake f;
    SAHandler h(f.backend());
    std::vector<bool> got;
    h.refreshGlobalStatsCb([&](bool ok) { got.push_back(ok); });
    h.refreshGlobalStats();
    h.receiveGlobal(kApp, k_EResultOK, false);
    h.refreshGlobalStats();
    h.receiveGlobal(kApp, k_EResultFail, false);
    h.refreshGlobalStats();
    h.receiveGlobal(kApp, k_EResultOK, true); // ioFailure
    CHECK_EQ(got.size(), size_t(3));
    CHECK(got[0]);
    CHECK(!got[1]);
    CHECK(!got[2]);
}

TEST_CASE(sa_init_is_synchronous_bool_after_logged_on) {
    SaFake f;
    SAHandler h(f.backend());
    CHECK(h.init());
    CHECK(h.initialized());
    CHECK_EQ(f.currentCalls, 1); // RequestUserStats(self)
    CHECK_EQ(f.globalCalls, 1);  // RequestGlobalStats(60) without call result
    CHECK_EQ(f.lastDays, 60);
    CHECK(h.init());             // already initialized -> true, no new requests
    CHECK_EQ(f.currentCalls, 1);
}

TEST_CASE(sa_init_returns_false_when_not_logged_on) {
    SaFake f;
    f.loggedOn = false;
    SAHandler h(f.backend());
    std::vector<std::string> got;
    h.initializedCallback([&](const std::string& s) { got.push_back(s); });
    CHECK(!h.init());
    CHECK(!h.initialized());
    CHECK(got.empty()); // never sends "failed"
    CHECK_EQ(f.currentCalls, 0);
}

TEST_CASE(sa_init_without_steam_does_not_initialize_or_fire) {
    SAHandler h; // no backend, no Steam
    std::vector<std::string> got;
    h.initializedCallback([&](const std::string& s) { got.push_back(s); });
    CHECK(!h.init());
    CHECK(!h.initialized());
    CHECK(got.empty());
}

TEST_CASE(sa_initialized_callback_fires_success_on_eresult_2_once) {
    SaFake f;
    SAHandler h(f.backend());
    std::vector<std::string> got;
    h.initializedCallback([&](const std::string& s) { got.push_back(s); });
    h.init();
    h.receiveStats(kApp, kSelf + 7, k_EResultFail); // any user, EResult 2 counts as success
    CHECK_EQ(got.size(), size_t(1));
    CHECK_EQ(got[0], std::string("success"));
    h.receiveStats(kApp, kSelf, k_EResultOK); // one-shot: reference released
    CHECK_EQ(got.size(), size_t(1));
}

TEST_CASE(sa_initialized_callback_fires_on_eresult_1_and_never_sends_failed) {
    SaFake f;
    SAHandler h(f.backend());
    std::vector<std::string> got;
    h.initializedCallback([&](const std::string& s) { got.push_back(s); });
    h.receiveStats(kApp, kSelf, k_EResultAccessDenied); // not 1 or 2
    CHECK(got.empty());
    h.receiveStats(kApp + 1, kSelf, k_EResultOK); // other game
    CHECK(got.empty());
    h.receiveStats(kApp, kSelf, k_EResultOK);
    CHECK_EQ(got.size(), size_t(1));
    CHECK_EQ(got[0], std::string("success"));
}

// ---- LobbyBrowser ---------------------------------------------------------------------------

namespace {
    struct LobbyFake {
        struct Str { std::string k, v; int cmp; };
        struct Num { std::string k; int v; int cmp; };
        std::vector<Str> strs;
        std::vector<Num> nums;
        std::vector<int> counts;
        int requests = 0;
        std::vector<uint64> friends;
        std::string country = "RU";
        std::string region;
        int refreshCbs = 0;

        LobbyBrowser::Backend backend() {
            LobbyBrowser::Backend b;
            b.available = [] { return true; };
            b.stringFilter = [this](const std::string& k, const std::string& v, int c) { strs.push_back({k, v, c}); };
            b.numberFilter = [this](const std::string& k, int v, int c) { nums.push_back({k, v, c}); };
            b.resultCountFilter = [this](int n) { counts.push_back(n); };
            b.requestList = [this] { ++requests; return SteamAPICall_t(100 + requests); };
            b.friendLobbies = [this] { return friends; };
            b.country = [this] { return country; };
            b.region = [this] { return region; };
            return b;
        }
        void clear() { strs.clear(); nums.clear(); counts.clear(); }
    };
}

TEST_CASE(lobby_comparison_codes_map_diesel_to_steam) {
    CHECK_EQ(LobbyBrowser::toSteamComparison(0), 0);
    CHECK_EQ(LobbyBrowser::toSteamComparison(1), 3);
    CHECK_EQ(LobbyBrowser::toSteamComparison(2), -1);
    CHECK_EQ(LobbyBrowser::toSteamComparison(3), 1);
    CHECK_EQ(LobbyBrowser::toSteamComparison(4), -2);
    CHECK_EQ(LobbyBrowser::toSteamComparison(5), 2);
}

TEST_CASE(lobby_refresh_applies_mapped_comparisons) {
    LobbyFake f;
    LobbyBrowser b(f.backend());
    b.addStringFilter("mods", "x", 1);
    b.addNumberFilter("min_level", 30, 4);
    CHECK(b.refresh());
    CHECK_EQ(f.strs.size(), size_t(1));
    CHECK_EQ(f.strs[0].cmp, 3);
    CHECK_EQ(f.nums.size(), size_t(1));
    CHECK_EQ(f.nums[0].cmp, -2);
    CHECK_EQ(f.requests, 1);
}

TEST_CASE(lobby_filters_persist_until_cleared) {
    LobbyFake f;
    LobbyBrowser b(f.backend());
    b.addNumberFilter("one_down", 0, 4);
    CHECK(b.refresh());
    b.receiveLobbyList({}, false);
    CHECK_EQ(f.nums.size(), size_t(1));
    f.clear();
    CHECK(b.refresh()); // second search still carries the filter
    CHECK_EQ(f.nums.size(), size_t(1));
    b.receiveLobbyList({}, false);
    b.clearFilters();
    f.clear();
    CHECK(b.refresh());
    CHECK(f.nums.empty());
}

TEST_CASE(lobby_setting_same_key_replaces_filter) {
    LobbyFake f;
    LobbyBrowser b(f.backend());
    b.addNumberFilter("k", 1, 0);
    b.addNumberFilter("k", 2, 0);
    b.refresh();
    CHECK_EQ(f.nums.size(), size_t(1));
    CHECK_EQ(f.nums[0].v, 2);
}

TEST_CASE(lobby_refresh_refused_while_in_flight_and_allowed_after_result) {
    LobbyFake f;
    LobbyBrowser b(f.backend());
    CHECK(b.refresh());
    CHECK(b.inFlight());
    CHECK(!b.refresh());
    CHECK_EQ(f.requests, 1);
    b.receiveLobbyList({1, 2}, false);
    CHECK(!b.inFlight());
    CHECK(b.refresh());
    CHECK_EQ(f.requests, 2);
    b.receiveLobbyList({}, true); // failure also releases
    CHECK(!b.inFlight());
    CHECK(b.refresh());
}

TEST_CASE(lobby_result_replaces_list_and_fires_callback) {
    LobbyFake f;
    LobbyBrowser b(f.backend());
    int cbs = 0;
    b.setRefreshCallback([&] { ++cbs; });
    b.refresh();
    b.receiveLobbyList({10, 20, 30}, false);
    CHECK_EQ(cbs, 1);
    CHECK_EQ(b.lobbies().size(), size_t(3));
    b.refresh();
    b.receiveLobbyList({40}, false);
    CHECK_EQ(b.lobbies().size(), size_t(1));
    CHECK_EQ(cbs, 2);
}

TEST_CASE(lobby_friends_only_lists_friend_lobbies_synchronously_without_search) {
    LobbyFake f;
    f.friends = {111, 222};
    LobbyBrowser b(f.backend());
    int cbs = 0;
    b.setRefreshCallback([&] { ++cbs; });
    b.addNumberFilter("k", 1, 0);
    b.setFriendsOnly(true);
    CHECK(b.refresh());
    CHECK_EQ(f.requests, 0);   // no RequestLobbyList
    CHECK(f.nums.empty());     // no Steam filters either
    CHECK_EQ(cbs, 1);          // callback is synchronous
    CHECK(!b.inFlight());
    CHECK_EQ(b.lobbies().size(), size_t(2));
    CHECK_EQ(b.lobbies()[0], uint64(111));
    CHECK(b.refresh());        // set semantics: no duplicates, not cleared first
    CHECK_EQ(b.lobbies().size(), size_t(2));
}

TEST_CASE(lobby_geo_mode_uses_country_region_filters_and_never_distance) {
    LobbyFake f;
    LobbyBrowser b(f.backend());
    b.setDistanceFilter(0); // country
    b.refresh();
    CHECK_EQ(f.strs.size(), size_t(1));
    CHECK_EQ(f.strs[0].k, std::string("country"));
    CHECK_EQ(f.strs[0].v, std::string("RU"));
    CHECK_EQ(f.strs[0].cmp, 0);
    b.receiveLobbyList({}, false);

    f.clear();
    b.setDistanceFilter(2); // other number -> region mode, empty region falls back to country
    b.refresh();
    CHECK_EQ(f.strs.size(), size_t(1));
    CHECK_EQ(f.strs[0].k, std::string("country"));
    b.receiveLobbyList({}, false);

    f.clear();
    f.region = "eu";
    b.refresh();
    CHECK_EQ(f.strs.size(), size_t(1));
    CHECK_EQ(f.strs[0].k, std::string("region"));
    CHECK_EQ(f.strs[0].v, std::string("eu"));
    b.receiveLobbyList({}, false);

    f.clear();
    b.setDistanceFilter(3); // worldwide
    b.refresh();
    CHECK(f.strs.empty());
}

TEST_CASE(lobby_geo_mode_string_names) {
    LobbyFake f;
    LobbyBrowser b(f.backend());
    b.setDistanceFilter(std::string("worldwide"));
    b.refresh();
    CHECK(f.strs.empty());
    b.receiveLobbyList({}, false);
    b.setDistanceFilter(std::string("close"));
    b.refresh();
    CHECK_EQ(f.strs.size(), size_t(1));
    CHECK_EQ(f.strs[0].k, std::string("country"));
    b.receiveLobbyList({}, false);
    f.clear();
    f.region = "eu";
    b.setDistanceFilter(std::string("far"));
    b.refresh();
    CHECK_EQ(f.strs[0].k, std::string("region"));
}

TEST_CASE(lobby_result_count_filter_applied_unless_minus_one) {
    LobbyFake f;
    LobbyBrowser b(f.backend());
    b.refresh();
    CHECK(f.counts.empty());
    b.receiveLobbyList({}, false);
    b.setMaxReturnCount(50);
    b.refresh();
    CHECK_EQ(f.counts.size(), size_t(1));
    CHECK_EQ(f.counts[0], 50);
}

// ---- InventoryHandler -----------------------------------------------------------------------

namespace {
    struct InvFake {
        bool ownerOk = true;
        int checked = 0;
        uint64 checkedOwner = 0;
        SteamInventoryResult_t next = 1;
        EResult status = k_EResultOK;

        InventoryHandler::Backend backend() {
            InventoryHandler::Backend b;
            b.deserialize = [this](SteamInventoryResult_t* h, const std::string&) { *h = next++; return true; };
            b.status = [this](SteamInventoryResult_t) { return status; };
            b.checkOwner = [this](SteamInventoryResult_t, uint64 id) { ++checked; checkedOwner = id; return ownerOk; };
            b.items = [](SteamInventoryResult_t, std::vector<InventoryItem>& out) {
                InventoryItem it; it.instanceId = 5; out.push_back(it); return true; };
            b.destroy = [](SteamInventoryResult_t) {};
            return b;
        }
    };
}

TEST_CASE(inventory_verify_unparseable_steamid_reports_steamid_failed) {
    InvFake f;
    InventoryHandler h(f.backend());
    std::vector<std::string> errs;
    h.verifySignature("not-a-number", "blob", [&](const std::string& e, const std::vector<InventoryItem>&) { errs.push_back(e); });
    CHECK_EQ(errs.size(), size_t(1));
    CHECK_EQ(errs[0], std::string("steamid_failed"));
    CHECK_EQ(f.checked, 0);
}

TEST_CASE(inventory_verify_accepts_any_parseable_id_without_isvalid) {
    InvFake f;
    InventoryHandler h(f.backend());
    std::vector<std::string> errs;
    // 12345 is not a valid CSteamID, but native only requires %lld to parse.
    h.verifySignature("12345", "blob", [&](const std::string& e, const std::vector<InventoryItem>&) { errs.push_back(e); });
    CHECK_EQ(errs.size(), size_t(1));
    CHECK_EQ(errs[0], std::string(""));
    CHECK_EQ(f.checkedOwner, uint64(12345));
}

TEST_CASE(inventory_verify_owner_mismatch_reports_invalid_steamid) {
    InvFake f;
    f.ownerOk = false;
    InventoryHandler h(f.backend());
    std::vector<std::string> errs;
    h.verifySignature("76561198000000001", "blob", [&](const std::string& e, const std::vector<InventoryItem>&) { errs.push_back(e); });
    CHECK_EQ(errs.size(), size_t(1));
    CHECK_EQ(errs[0], std::string("invalid_steamid"));
}

TEST_CASE(inventory_verify_result_errors_keep_native_strings) {
    InvFake f;
    f.status = k_EResultExpired;
    InventoryHandler h(f.backend());
    std::vector<std::string> errs;
    h.verifySignature("76561198000000001", "blob", [&](const std::string& e, const std::vector<InventoryItem>&) { errs.push_back(e); });
    CHECK_EQ(errs.size(), size_t(1));
    CHECK_EQ(errs[0], std::string("result_expired"));
}

TEST_CASE(inventory_parse_steam_id_matches_sscanf_lld) {
    uint64 id = 0;
    CHECK(InventoryHandler::parseSteamId("76561198000000001", id));
    CHECK_EQ(id, uint64(76561198000000001ULL));
    CHECK(InventoryHandler::parseSteamId("42abc", id)); // sscanf accepts a numeric prefix
    CHECK_EQ(id, uint64(42));
    CHECK(!InventoryHandler::parseSteamId("", id));
    CHECK(!InventoryHandler::parseSteamId("abc", id));
}
