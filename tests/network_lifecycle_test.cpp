// Network lifecycle: per-connection reset_connection, unbind full teardown,
// set_disconnected keeping connections, snapshot ACK + chunk acceptance, and
// client send callback around each connection flush.
#include "test_main.hpp"
#include "FakeTransport.hpp"
#include "diesel/network/RpcManager.hpp"
#include "diesel/network/SnapshotReceiver.hpp"
#include "network/NetworkState.hpp"

#include <algorithm>
#include <utility>

using namespace network::rpc;

namespace {
    RpcManager& lifecycleSetup(FakeTransport*& out) {
        auto& m = RpcManager::instance();
        m.setSendCallback({});
        m.reset(); m.clearReceivers();
        auto t = std::make_unique<FakeTransport>(); out = t.get();
        m.setTransport(std::move(t));
        m.setUseCompression(false);
        m.update(); // apply any deferred teardown from the previous case
        return m;
    }
}

TEST_CASE(lifecycle_reset_connection_affects_only_that_peer) {
    FakeTransport* t; auto& m = lifecycleSetup(t);
    m.handshake(111); m.handshake(222); m.handshake(333);
    m.resetConnection(222);
    CHECK(m.hasConnection(222));            // deferred, like the native Network+128 pending-reset vector
    m.update();
    CHECK(m.hasConnection(111)); CHECK(!m.hasConnection(222)); CHECK(m.hasConnection(333));
    CHECK(m.accepting());                   // the session as a whole stays up
    m.reset(); m.update();
}

TEST_CASE(lifecycle_reset_connection_of_unknown_peer_is_harmless) {
    FakeTransport* t; auto& m = lifecycleSetup(t);
    m.handshake(111);
    m.resetConnection(999); m.update();
    CHECK(m.hasConnection(111)); CHECK(!m.hasConnection(999));
    m.reset(); m.update();
}

TEST_CASE(lifecycle_unbind_tears_down_everything) {
    FakeTransport* t; auto& m = lifecycleSetup(t);
    CHECK(m.bindIp(0));
    m.handshake(111); m.handshake(222);
    m.setServerAddress(111);
    CHECK(m.ipTransport() && m.ipTransport()->isBound());
    m.unbind();
    CHECK(!m.hasConnection(111)); CHECK(!m.hasConnection(222));
    CHECK(m.connectionIds().empty());
    CHECK(m.ipTransport() && !m.ipTransport()->isBound());
    CHECK(!m.serverAddress().has_value());
    CHECK(!m.accepting());
    m.setTransport(std::make_unique<FakeTransport>());
}

TEST_CASE(lifecycle_set_disconnected_keeps_connections_and_clears_server_address) {
    FakeTransport* t; auto& m = lifecycleSetup(t);
    m.handshake(111); m.handshake(222);
    m.setServerAddress(111);
    m.setDisconnected();
    CHECK(m.hasConnection(111)); CHECK(m.hasConnection(222));
    CHECK(m.accepting());
    CHECK(!m.serverAddress().has_value());
    m.reset(); m.update();
}

TEST_CASE(lifecycle_unbind_inside_pump_defers_structural_clear) {
    FakeTransport* t; auto& m = lifecycleSetup(t);
    m.handshake(111);
    m.setSendCallback([&](uint64_t, bool post) { if (!post) m.unbind(); });
    m.update();                              // must not crash with the connection executing
    CHECK(!m.hasConnection(111));
    m.setSendCallback({});
}

// ---- client send callback ------------------------------------------------------------------

TEST_CASE(send_callback_runs_before_and_after_flush_per_connection) {
    FakeTransport* t; auto& m = lifecycleSetup(t);
    m.handshake(111); m.handshake(222);
    struct Call { uint64_t id; bool post; size_t sent; };
    std::vector<Call> calls;
    m.setSendCallback([&](uint64_t id, bool post) { calls.push_back({id, post, t->sent.size()}); });
    m.update();
    CHECK_EQ(calls.size(), size_t(4));
    for (uint64_t id : {uint64_t(111), uint64_t(222)}) {
        const auto pre = std::find_if(calls.begin(), calls.end(), [&](const Call& c) { return c.id == id && !c.post; });
        const auto post = std::find_if(calls.begin(), calls.end(), [&](const Call& c) { return c.id == id && c.post; });
        CHECK(pre != calls.end()); CHECK(post != calls.end());
        if (pre == calls.end() || post == calls.end()) continue;
        CHECK(pre < post);
        CHECK(post->sent > pre->sent);       // the flush (handshake frame) happened between the two calls
    }
    m.setSendCallback({}); m.reset(); m.update();
}

TEST_CASE(send_callback_cleared_is_not_called) {
    FakeTransport* t; auto& m = lifecycleSetup(t);
    m.handshake(111);
    int n = 0;
    m.setSendCallback([&](uint64_t, bool) { ++n; });
    m.setSendCallback({});
    m.update();
    CHECK_EQ(n, 0);
    m.reset(); m.update();
}

TEST_CASE(send_callback_rpc_goes_out_in_the_same_frame) {
    auto& reg = RpcRegistry::instance(); reg.clear();
    RpcMessageDef def{}; def.name = "cb_flush"; def.channel = Channel::Unreliable; reg.add(def);
    FakeTransport* t; auto& m = lifecycleSetup(t);
    m.handshake(111);
    m.update();
    t->sent.clear();
    m.setSendCallback([&](uint64_t id, bool post) { if (!post) m.send(id, "cb_flush", {}); });
    m.update();
    bool unreliable = false;
    for (const auto& s : t->sent) if (s.remoteId == 111 && s.ch == Channel::Unreliable) unreliable = true;
    CHECK(unreliable);
    m.setSendCallback({}); m.reset(); m.update(); reg.clear();
}

TEST_CASE(send_callback_may_reset_connections_without_crashing) {
    FakeTransport* t; auto& m = lifecycleSetup(t);
    m.handshake(111); m.handshake(222); m.handshake(333);
    int pre = 0;
    m.setSendCallback([&](uint64_t id, bool post) {
        if (post) return;
        ++pre;
        m.resetConnection(id);               // resets the very connection being flushed
        m.resetConnection(222);              // and another one
        m.send(111, "does_not_exist", {});   // unknown rpc: ignored, must not disturb iteration
    });
    m.update();
    CHECK(pre >= 1);
    m.setSendCallback({});
    m.update();
    CHECK(!m.hasConnection(222));
    m.reset(); m.update();
}

// ---- snapshot ACK + chunk acceptance ---------------------------------------------------------

namespace {
    using namespace network::rpc::worldsync;
    struct Probe {
        std::vector<std::pair<int, int>> progress;
        std::vector<std::string> order;
        bool applyResult = true;
        int applies = 0;
        SnapshotReceiver::Hooks hooks() {
            SnapshotReceiver::Hooks h;
            h.apply = [this](const std::vector<uint8_t>&) { ++applies; order.push_back("apply"); return applyResult; };
            h.loaded = [this] { order.push_back("loaded"); };
            h.sendAck = [this] { order.push_back("ack"); };
            h.progress = [this](int i, int n) { progress.emplace_back(i, n); order.push_back("progress"); };
            return h;
        }
    };
    std::vector<WorldChunk> threeChunks() {
        std::vector<uint8_t> framed(kChunkBytes * 2 + 10, 0x5A);
        return chunkFramed(framed, 7);
    }
    const SnapshotReceiver::Context kClient{true, uint64_t(500)};
}

TEST_CASE(snapshot_ack_and_loaded_fire_even_when_apply_fails) {
    SnapshotReceiver r; Probe p; p.applyResult = false;
    auto chunks = threeChunks();
    for (const auto& c : chunks) r.onChunk(c, 500, kClient, p.hooks());
    CHECK_EQ(p.applies, 1);
    CHECK(p.order.size() >= 4);
    if (p.order.size() < 4) return;
    const std::vector<std::string> tail(p.order.end() - 4, p.order.end());
    CHECK((tail == std::vector<std::string>{"apply", "loaded", "ack", "progress"}));
    CHECK_EQ(std::count(p.order.begin(), p.order.end(), std::string("ack")), 1);
}

TEST_CASE(snapshot_ack_fires_on_success_too) {
    SnapshotReceiver r; Probe p;
    for (const auto& c : threeChunks()) r.onChunk(c, 500, kClient, p.hooks());
    CHECK_EQ(std::count(p.order.begin(), p.order.end(), std::string("ack")), 1);
    CHECK_EQ(std::count(p.order.begin(), p.order.end(), std::string("loaded")), 1);
}

TEST_CASE(snapshot_chunk_from_non_server_or_non_client_is_ignored) {
    SnapshotReceiver r; Probe p;
    auto chunks = threeChunks();
    r.onChunk(chunks[0], 501, kClient, p.hooks());                                       // wrong sender
    r.onChunk(chunks[0], 500, SnapshotReceiver::Context{false, 500}, p.hooks());         // not a client
    r.onChunk(chunks[0], 500, SnapshotReceiver::Context{true, std::nullopt}, p.hooks()); // no server stored
    CHECK(p.progress.empty()); CHECK(p.order.empty());
    for (const auto& c : chunks) r.onChunk(c, 501, kClient, p.hooks());
    CHECK(p.order.empty()); CHECK_EQ(p.applies, 0);
}

TEST_CASE(snapshot_progress_index_is_chunk_idx_plus_one) {
    SnapshotReceiver r; Probe p;
    auto chunks = threeChunks();                // idx 0,1,2
    r.onChunk(chunks[2], 500, kClient, p.hooks());
    r.onChunk(chunks[0], 500, kClient, p.hooks());
    r.onChunk(chunks[0], 500, kClient, p.hooks()); // duplicate still reports its own index
    r.onChunk(chunks[1], 500, kClient, p.hooks());
    CHECK_EQ(p.progress.size(), size_t(4));
    if (p.progress.size() != 4) return;
    CHECK_EQ(p.progress[0].first, 3); CHECK_EQ(p.progress[1].first, 1);
    CHECK_EQ(p.progress[2].first, 1); CHECK_EQ(p.progress[3].first, 2);
    for (const auto& pr : p.progress) CHECK_EQ(pr.second, 3);
}
