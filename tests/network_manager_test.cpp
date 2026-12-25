#include "test_main.hpp"
#include "FakeTransport.hpp"
#include "diesel/network/RpcManager.hpp"
#include "network/NetworkState.hpp"

using namespace network::rpc;
struct AuditPump : FakeTransport {
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> incoming;
    void pump() override {
        auto packets = std::move(incoming); incoming.clear();
        for (const auto& [id, bytes] : packets) deliver(id, bytes.data(), bytes.size());
    }
};
static std::vector<uint8_t> managerFrame(const std::vector<uint8_t>& sub) {
    std::vector<uint8_t> d{0, 42, 0}; d.insert(d.end(), sub.begin(), sub.end()); return d;
}
static AuditPump* managerSetup() {
    auto& m = RpcManager::instance();
    m.reset(); m.clearReceivers(); m.setPacketHandler({}); m.setTransformHandler({}); m.setBodyHandler({}); m.setWorldChunkHandler({});
    auto t = std::make_unique<AuditPump>(); auto* raw = t.get();
    m.setTransport(std::move(t)); m.setUseCompression(false); m.handshake(111);
    network::NetworkState::instance().setRole(network::NetworkRole::Server);
    return raw;
}

TEST_CASE(manager_script_teardown_releases_send_callback_before_state_dies) {
    managerSetup(); auto& m = RpcManager::instance();
    auto lifetime = std::make_shared<int>(0);
    std::weak_ptr<int> retained = lifetime;
    int calls = 0;
    m.setSendCallback([lifetime, &calls](uint64_t, bool) { ++calls; });
    lifetime.reset();
    CHECK(!retained.expired());
    // ScriptEngine calls this before destroying the old Lua state on exec/shutdown.
    m.clearReceivers();
    CHECK(retained.expired());
    CHECK(m.hasConnection(111)); // exec keeps the network session alive
    m.update();
    CHECK_EQ(calls, 0);
    m.setSendCallback({}); m.reset();
}

TEST_CASE(manager_spawn_broadcast_does_not_queue_to_host_self_connection) {
    managerSetup(); auto& m = RpcManager::instance();
    m.clearPeerLists();
    // Lua's self RPC may open a connection to the host's own SteamID. It is
    // not a client and must not receive a second copy of locally spawned units.
    m.broadcastSubpacket(RpcConnection::buildSpawnUnit(1, 0, 0, 0, 0, 0, 0, 0x3f800000, 7));
    CHECK(m.sendStatus(111).empty());
    m.reset();
}

TEST_CASE(manager_spawn_broadcast_queues_only_to_registered_clients) {
    managerSetup(); auto& m = RpcManager::instance();
    m.clearPeerLists();
    m.addClient(222);
    m.addCoClient(333);
    m.handshake(444); // another connection that is not a client
    m.broadcastSubpacket(RpcConnection::buildSpawnUnit(1, 0, 0, 0, 0, 0, 0, 0x3f800000, 7));
    CHECK(!m.sendStatus(222).empty());
    CHECK(m.sendStatus(111).empty());
    CHECK(m.sendStatus(333).empty());
    CHECK(m.sendStatus(444).empty());
    m.clearPeerLists(); m.reset();
}

TEST_CASE(manager_loading_pumps_transport_without_running_send_callback) {
    auto* t = managerSetup(); auto& m = RpcManager::instance();
    std::vector<bool> calls;
    m.setSendCallback([&](uint64_t, bool post) { calls.push_back(post); });
    m.setLoadingState(true);
    t->sent.clear();
    m.update();
    CHECK(calls.empty());
    CHECK(!t->sent.empty()); // handshake/keepalive still reaches the transport
    m.setLoadingState(false);
    m.update();
    CHECK_EQ(calls.size(), size_t(2));
    if (calls.size() == 2) { CHECK(!calls[0]); CHECK(calls[1]); }
    m.setSendCallback({}); m.reset();
}

TEST_CASE(manager_remove_during_receive_does_not_deliver_remaining_packets) {
    auto* t = managerSetup(); auto& m = RpcManager::instance();
    int calls = 0;
    m.setPacketHandler([&](auto, const uint8_t*, size_t, uint64_t id) { ++calls; m.removeConnection(id); });
    auto sub = RpcConnection::buildUnitSpawned(1);
    auto second = RpcConnection::buildUnitSpawned(2); sub.insert(sub.end(), second.begin(), second.end());
    t->incoming.push_back({111, managerFrame(sub)});
    m.update(); CHECK_EQ(calls, 1); CHECK(!m.hasConnection(111));
    m.setPacketHandler({}); m.reset();
}

TEST_CASE(manager_removed_peer_does_not_flush_old_loading_deliveries) {
    auto* t = managerSetup(); auto& m = RpcManager::instance();
    int calls = 0;
    m.setPacketHandler([&](auto, const uint8_t*, size_t, uint64_t) { ++calls; });
    m.setLoadingState(true);
    t->incoming.push_back({111, managerFrame(RpcConnection::buildUnitSpawned(1))}); m.update();
    m.removeConnection(111); m.handshake(111); m.setLoadingState(false);
    CHECK_EQ(calls, 0); m.setPacketHandler({}); m.reset();
}

TEST_CASE(manager_reentrant_reset_stops_loading_flush) {
    auto* t = managerSetup(); auto& m = RpcManager::instance();
    int calls = 0;
    m.setPacketHandler([&](auto, const uint8_t*, size_t, uint64_t) { ++calls; m.reset(); });
    m.setLoadingState(true);
    auto sub = RpcConnection::buildUnitSpawned(1);
    auto second = RpcConnection::buildUnitSpawned(2); sub.insert(sub.end(), second.begin(), second.end());
    t->incoming.push_back({111, managerFrame(sub)}); m.update(); m.setLoadingState(false);
    CHECK_EQ(calls, 1); CHECK(!m.hasConnection(111)); CHECK(!m.loadingState()); m.setPacketHandler({});
}

TEST_CASE(manager_forward_binds_claimed_sender_to_actual_peer) {
    auto* t = managerSetup(); auto& m = RpcManager::instance();
    m.setConnectionId(0, 1); m.setConnectionId(111, 2); m.handshake(222); m.setConnectionId(222, 3);
    int calls = 0; uint64_t sender = 0;
    m.setPacketHandler([&](auto, const uint8_t*, size_t, uint64_t id) { ++calls; sender = id; });
    auto nested = managerFrame(RpcConnection::buildUnitSpawned(7));
    auto spoof = managerFrame(RpcConnection::buildForward(1, 3, nested.data(), static_cast<uint16_t>(nested.size())));
    t->incoming.push_back({111, spoof}); m.update(); CHECK_EQ(calls, 0);
    auto valid = managerFrame(RpcConnection::buildForward(1, 2, nested.data(), static_cast<uint16_t>(nested.size())));
    t->incoming.push_back({111, valid}); m.update(); CHECK_EQ(calls, 1); CHECK_EQ(sender, uint64_t(111));
    m.setPacketHandler({}); m.reset();
}

TEST_CASE(manager_receiver_and_direction_are_respected) {
    auto* t = managerSetup(); auto& m = RpcManager::instance(); auto& reg = RpcRegistry::instance(); reg.clear();
    RpcMessageDef def{}; def.name = "audit"; def.receiver = "target"; def.direction = 1; reg.add(def);
    int target = 0, other = 0;
    m.setReceiver("target", [&](const auto&, const auto&, const auto&, auto) { ++target; });
    m.setReceiver("other", [&](const auto&, const auto&, const auto&, auto) { ++other; });
    t->incoming.push_back({111, managerFrame({4, 0, 0})}); m.update();
    CHECK_EQ(target, 1); CHECK_EQ(other, 0);
    network::NetworkState::instance().setRole(network::NetworkRole::Client);
    t->incoming.push_back({111, managerFrame({4, 0, 0})}); m.update(); CHECK_EQ(target, 1);
    m.clearReceivers(); m.reset(); reg.clear();
}

TEST_CASE(manager_client_accepts_forward_from_its_host) {
    auto* t = managerSetup(); auto& m = RpcManager::instance();
    m.reset(); network::NetworkState::instance().setRole(network::NetworkRole::Client);
    m.handshake(111); m.setConnectionId(111, 1); m.setConnectionId(0, 2);
    m.handshake(222); m.setConnectionId(222, 3);
    int calls = 0;
    m.setPacketHandler([&](auto, const uint8_t*, size_t, uint64_t id) { ++calls; CHECK_EQ(id, uint64_t(222)); });
    auto nested = managerFrame(RpcConnection::buildUnitSpawned(7));
    auto forwarded = managerFrame(RpcConnection::buildForward(2, 3, nested.data(), static_cast<uint16_t>(nested.size())));
    t->incoming.push_back({111, forwarded}); m.update(); CHECK_EQ(calls, 1);
    m.setPacketHandler({}); m.reset();
}

TEST_CASE(manager_server_relays_forward_to_target_connection) {
    auto* t = managerSetup(); auto& m = RpcManager::instance();
    m.setConnectionId(0, 1); m.setConnectionId(111, 2); m.handshake(222); m.setConnectionId(222, 3);
    auto nested = managerFrame(RpcConnection::buildUnitSpawned(7));
    auto sub = RpcConnection::buildForward(3, 2, nested.data(), static_cast<uint16_t>(nested.size()));
    t->incoming.push_back({111, managerFrame(sub)}); m.update();
    bool relayed = false;
    for (const auto& sent : t->sent) {
        if (sent.remoteId == 222 && sent.data.size() > 6 && sent.data[6] == 26) relayed = true;
    }
    CHECK(relayed); m.reset();
}

TEST_CASE(manager_delivers_exact_vector_once_from_native_aligned_wire) {
    auto* transport = managerSetup(); auto& manager = RpcManager::instance(); auto& registry = RpcRegistry::instance();
    const std::string xml = "<network><message name='vector_message' receiver='unit'><param type='bool'/><param type='vector3' exact='true'/><param type='int' min='0' max='255'/></message></network>";
    CHECK_EQ(registry.loadFromSettings({reinterpret_cast<const uint8_t*>(xml.data()), xml.size()}), size_t(1));
    int calls = 0;
    manager.setReceiver("unit", [&](const auto&, const auto&, const RpcArgs& args, uint64_t peer) {
        ++calls; CHECK_EQ(peer, uint64_t(111)); CHECK_EQ(args.size(), size_t(3));
        if (args.size() != 3) return;
        CHECK(args[0].asBool()); CHECK_EQ(args[1].asVec3().x, 1.25f);
        CHECK_EQ(args[1].asVec3().y, -2.5f); CHECK_EQ(args[1].asVec3().z, .125f); CHECK_EQ(args[2].asInt(), 127);
    });
    const std::vector<uint8_t> sub{4, 0,0,1, 0,0,0xA0,0x3F, 0,0,0x20,0xC0, 0,0,0,0x3E, 127};
    transport->incoming.push_back({111, managerFrame(sub)});
    manager.update(); CHECK_EQ(calls, 1);
    manager.clearReceivers(); manager.reset(); registry.clear();
}
