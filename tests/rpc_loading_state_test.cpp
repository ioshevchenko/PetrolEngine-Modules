// Network:receive_silent_time and Network:set_loading_state.
// receive_silent_time = now - time of the last datagram received
// from that peer. set_loading_state makes Network::update
// take the reduced path: connections keep acking/resending, but nothing is
// delivered to Lua until loading ends.
#include "test_main.hpp"
#include "diesel/network/RpcConnection.hpp"
#include "diesel/network/DeferredDispatch.hpp"
#include "diesel/network/LoadingKeepalive.hpp"

#include <cmath>
#include <vector>

using network::rpc::DeferredDispatch;
using network::rpc::RpcConnection;

TEST_CASE(rpc_receive_silent_time_counts_from_last_received_packet) {
    RpcConnection c(42, false);
    c.markReceived(10.0);
    CHECK(std::fabs(c.receiveSilentTime(15.5) - 5.5) < 1e-6);
    c.markReceived(15.0);
    CHECK(std::fabs(c.receiveSilentTime(15.5) - 0.5) < 1e-6);
}

TEST_CASE(rpc_receive_silent_time_is_zero_before_any_stamp) {
    // A connection that was never stamped reports no silence rather than "since epoch".
    // RpcManager stamps the creation time, matching the original's find-or-create.
    RpcConnection c(42, false);
    CHECK(c.receiveSilentTime(100.0) == 0.0);
}

TEST_CASE(deferred_dispatch_runs_immediately_when_not_loading) {
    DeferredDispatch d;
    int n = 0;
    d.post([&] { ++n; });
    CHECK_EQ(n, 1);
}

TEST_CASE(deferred_dispatch_holds_while_loading_and_flushes_in_order) {
    DeferredDispatch d;
    std::vector<int> order;
    d.setLoading(true);
    d.post([&] { order.push_back(1); });
    d.post([&] { order.push_back(2); });
    CHECK(order.empty());
    d.setLoading(false);
    CHECK_EQ(order.size(), size_t(2));
    if (order.size() == 2) { CHECK_EQ(order[0], 1); CHECK_EQ(order[1], 2); }
}

TEST_CASE(deferred_dispatch_item_posted_during_flush_keeps_order) {
    // A Lua handler run during the flush may trigger more deliveries; they must land after the
    // already-queued ones, not jump ahead.
    DeferredDispatch d;
    std::vector<int> order;
    d.setLoading(true);
    d.post([&] { order.push_back(1); d.post([&] { order.push_back(3); }); });
    d.post([&] { order.push_back(2); });
    d.setLoading(false);
    CHECK_EQ(order.size(), size_t(3));
    if (order.size() == 3) { CHECK_EQ(order[0], 1); CHECK_EQ(order[1], 2); CHECK_EQ(order[2], 3); }
}

TEST_CASE(deferred_dispatch_clear_drops_held_items) {
    // reset/disconnect while loading: held messages belong to a session that no longer exists.
    DeferredDispatch d;
    int n = 0;
    d.setLoading(true);
    d.post([&] { ++n; });
    d.clear();
    d.setLoading(false);
    CHECK_EQ(n, 0);
}

// The level load runs synchronously inside one frame, so the per-frame RpcManager::update never
// runs and vanilla peers see silence (LOADING_CONNECTION_TIMEOUT = 20 s). LoadingKeepalive decides
// when an asset read during that load should pump the network: only while set_loading_state is on
// (deliveries are held then, so no Lua runs mid-init) and at most once per interval.
using network::rpc::LoadingKeepalive;

TEST_CASE(loading_keepalive_never_pumps_outside_loading) {
    LoadingKeepalive k(0.05);
    CHECK(!k.shouldPump(10.0, false));
    CHECK(!k.shouldPump(20.0, false));
}

TEST_CASE(loading_keepalive_pumps_at_most_once_per_interval) {
    LoadingKeepalive k(0.05);
    CHECK(k.shouldPump(10.00, true));
    CHECK(!k.shouldPump(10.01, true));
    CHECK(!k.shouldPump(10.04, true));
    CHECK(k.shouldPump(10.06, true));
}
