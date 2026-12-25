// Client/co-client lists, RPCCaller target sets clients()/server()/all() (+ *_except),
// host ownership (spawn_unit_on_client, owner, take/resign, detach_unit).
#include "test_main.hpp"
#include "FakeTransport.hpp"
#include "diesel/network/RpcManager.hpp"
#include "diesel/network/HostUnitSpawn.hpp"
#include "network/NetworkState.hpp"
#include "diesel/network/UnitNetworkManager.h"

#include <algorithm>
#include <cstring>
#include <utility>

using namespace network::rpc;
using network::NetworkRole;
using network::NetworkState;
using core::manager::UnitNetworkManager;

namespace {
    RpcManager& peersSetup(FakeTransport*& out) {
        auto& m = RpcManager::instance();
        m.setSendCallback({});
        m.reset(); m.clearReceivers();
        auto t = std::make_unique<FakeTransport>(); out = t.get();
        m.setTransport(std::move(t));
        m.setUseCompression(false);
        m.update();
        m.clearPeerLists();
        m.setDisconnected();
        NetworkState::instance().setRole(NetworkRole::Disconnected);
        return m;
    }
    void peersTeardown(RpcManager& m) {
        m.clearPeerLists(); m.reset(); m.update();
        NetworkState::instance().setRole(NetworkRole::Disconnected);
    }
    using V = std::vector<uint64_t>;
    V sorted(V v) { std::sort(v.begin(), v.end()); return v; }
    // Peers that received a datagram on the unreliable channel.
    V unreliableRecipients(FakeTransport* t) {
        V r;
        for (const auto& s : t->sent) if (s.ch == Channel::Unreliable) r.push_back(s.remoteId);
        std::sort(r.begin(), r.end()); r.erase(std::unique(r.begin(), r.end()), r.end());
        return r;
    }
    GameObject* U(void* p) { return reinterpret_cast<GameObject*>(p); }
}

// ---- lists --------------------------------------------------------------------------------

TEST_CASE(peers_add_and_remove_client_lists_are_independent) {
    FakeTransport* t; auto& m = peersSetup(t);
    m.addClient(10); m.addClient(20); m.addCoClient(30);
    CHECK((m.clientList() == V{10, 20}));
    CHECK((m.coClientList() == V{30}));
    CHECK(m.isClient(10)); CHECK(!m.isClient(30)); CHECK(m.isCoClient(30)); CHECK(!m.isCoClient(10));
    m.removeClient(10);
    CHECK((m.clientList() == V{20})); CHECK((m.coClientList() == V{30}));
    m.removeCoClient(30);
    CHECK(m.coClientList().empty());
    peersTeardown(m);
}

TEST_CASE(peers_add_client_twice_keeps_one_entry_and_creates_the_connection) {
    FakeTransport* t; auto& m = peersSetup(t);
    m.addClient(10); m.addClient(10);
    CHECK_EQ(m.clientList().size(), size_t(1));
    CHECK(m.hasConnection(10));            // find-or-creates the connection
    m.addCoClient(11); m.addCoClient(11);
    CHECK_EQ(m.coClientList().size(), size_t(1));
    CHECK(m.hasConnection(11));
    peersTeardown(m);
}

TEST_CASE(peers_reset_connection_removes_peer_from_both_lists) {
    FakeTransport* t; auto& m = peersSetup(t);
    m.addClient(10); m.addCoClient(10); m.addClient(20);
    m.resetConnection(10);
    CHECK(!m.isClient(10)); CHECK(!m.isCoClient(10)); CHECK(m.isClient(20));
    peersTeardown(m);
}

TEST_CASE(peers_set_disconnected_and_unbind_clear_lists) {
    FakeTransport* t; auto& m = peersSetup(t);
    m.addClient(10); m.addCoClient(20);
    m.setDisconnected();
    CHECK(m.clientList().empty()); CHECK(m.coClientList().empty());
    m.addClient(10); m.addCoClient(20);
    m.unbind();
    CHECK(m.clientList().empty()); CHECK(m.coClientList().empty());
    m.setTransport(std::make_unique<FakeTransport>());
}

// ---- callers ------------------------------------------------------------------------------

TEST_CASE(peers_clients_targets_only_clients_on_a_server) {
    FakeTransport* t; auto& m = peersSetup(t);
    m.addClient(10); m.addClient(20); m.addCoClient(30);
    NetworkState::instance().setRole(NetworkRole::Server);
    CHECK((sorted(m.clientsTargets()) == V{10, 20}));
    NetworkState::instance().setRole(NetworkRole::Client);
    CHECK(m.clientsTargets().empty());
    NetworkState::instance().setRole(NetworkRole::Disconnected);
    CHECK(m.clientsTargets().empty());
    peersTeardown(m);
}

TEST_CASE(peers_server_targets_by_role) {
    FakeTransport* t; auto& m = peersSetup(t);
    m.setServerAddress(777);
    NetworkState::instance().setRole(NetworkRole::Disconnected);
    CHECK(m.serverTargets(1).empty());
    NetworkState::instance().setRole(NetworkRole::Server);
    CHECK((m.serverTargets(1) == V{1}));
    NetworkState::instance().setRole(NetworkRole::Client);
    CHECK((m.serverTargets(1) == V{777}));
    m.setDisconnected();
    CHECK(m.serverTargets(1).empty());     // no stored server address
    peersTeardown(m);
}

TEST_CASE(peers_all_targets_by_role) {
    FakeTransport* t; auto& m = peersSetup(t);
    m.addClient(10); m.addClient(20); m.addCoClient(30);
    NetworkState::instance().setRole(NetworkRole::Client);
    CHECK(m.allTargets(1).empty());
    NetworkState::instance().setRole(NetworkRole::Server);
    CHECK((sorted(m.allTargets(1)) == V{1, 10, 20}));   // clients + self, co-clients excluded
    NetworkState::instance().setRole(NetworkRole::Disconnected);
    CHECK((m.allTargets(1) == V{1}));
    peersTeardown(m);
}

TEST_CASE(peers_except_removes_the_address) {
    CHECK((RpcManager::withoutAddress(V{1, 2, 3}, 2) == V{1, 3}));
    CHECK((RpcManager::withoutAddress(V{1, 2, 3}, 9) == V{1, 2, 3}));
}

TEST_CASE(peers_send_to_targets_reaches_exactly_those_peers) {
    auto& reg = RpcRegistry::instance(); reg.clear();
    RpcMessageDef def{}; def.name = "pl_msg"; def.channel = Channel::Unreliable; reg.add(def);
    FakeTransport* t; auto& m = peersSetup(t);
    m.handshake(10); m.handshake(20); m.handshake(30);
    m.update(); t->sent.clear();
    CHECK_EQ(m.sendToTargets(V{10, 30}, "pl_msg", {}), size_t(2));
    m.update();
    CHECK((unreliableRecipients(t) == V{10, 30}));
    CHECK_EQ(m.sendToTargets(V{10}, "no_such_msg", {}), size_t(0));
    peersTeardown(m); reg.clear();
}

TEST_CASE(peers_loopback_address_is_127_0_0_1) {
    FakeTransport* t; auto& m = peersSetup(t);
    const auto ep = IPv4Endpoint::fromToken(m.loopbackAddress());
    CHECK(ep.has_value());
    if (ep) CHECK_EQ(ep->address, 0x7f000001u);
    peersTeardown(m);
}

// ---- ownership ----------------------------------------------------------------------------

TEST_CASE(owner_map_take_resign_and_detach) {
    auto& mgr = UnitNetworkManager::instance(); mgr.clear(); mgr.configure(true);
    int a = 0, b = 0;
    CHECK(!mgr.ownerOf(U(&a)).has_value());            // no entry -> caller falls back to the host
    mgr.setOwner(U(&a), 42);
    CHECK(mgr.ownerOf(U(&a)).has_value());
    if (mgr.ownerOf(U(&a))) CHECK_EQ(*mgr.ownerOf(U(&a)), uint64_t(42));
    CHECK(!mgr.isOwned(U(&a)));
    mgr.takeOwnership(U(&a)); CHECK(mgr.isOwned(U(&a)));
    mgr.resignOwnership(U(&a)); CHECK(!mgr.isOwned(U(&a)));

    const uint16_t id = mgr.hostRegister(U(&b));
    CHECK(id != UnitNetworkManager::kInvalidUnitId);
    mgr.setOwner(U(&b), 7); mgr.takeOwnership(U(&b));
    mgr.detach(U(&b));
    CHECK_EQ(mgr.wireIdOf(U(&b)), UnitNetworkManager::kInvalidUnitId);   // network id -1
    CHECK(mgr.byWireId(id) == nullptr);                                  // unregistered
    CHECK(mgr.isDetached(U(&b)));
    CHECK(!mgr.ownerOf(U(&b)).has_value());
    mgr.clear(); mgr.configure(false);
}

namespace {
    struct SpawnEnv {
        int dummy = 0;
        std::vector<std::pair<uint64_t, std::vector<uint8_t>>> sent;
        V spawned;
        HostSpawnRequest req;
        HostSpawnHooks hooks;
        SpawnEnv() {
            req.isServer = true; req.targetIsClient = true; req.target = 10;
            req.peers = {10, 20, 30}; req.nameHash = 0xAABBCCDD11223344ull; req.networkSync = "client";
            req.pos[0] = 1; req.pos[1] = 2; req.pos[2] = 3;
            hooks.spawnLocal = [this](uint64_t h) -> GameObject* { spawned.push_back(h); return U(&dummy); };
            hooks.send = [this](uint64_t to, std::vector<uint8_t> p) { sent.emplace_back(to, std::move(p)); };
        }
    };
    uint64_t hashOf(const std::vector<uint8_t>& p) { uint64_t h; std::memcpy(&h, p.data() + 1, 8); return h; }
}

TEST_CASE(spawn_on_client_rejects_non_host_non_client_and_wrong_sync) {
    auto& mgr = UnitNetworkManager::instance(); mgr.clear(); mgr.configure(true);
    { SpawnEnv e; e.req.isServer = false;
      CHECK(hostSpawnUnitOnClient(e.req, mgr, e.hooks) == nullptr); CHECK(e.sent.empty()); CHECK(e.spawned.empty()); }
    { SpawnEnv e; e.req.targetIsClient = false;
      CHECK(hostSpawnUnitOnClient(e.req, mgr, e.hooks) == nullptr); CHECK(e.sent.empty()); CHECK(e.spawned.empty()); }
    for (const char* mode : {"none", "spawn", "bodies", "husk", "unit", "save", ""}) {
      SpawnEnv e; e.req.networkSync = mode;
      CHECK(hostSpawnUnitOnClient(e.req, mgr, e.hooks) == nullptr); CHECK(e.sent.empty()); CHECK(e.spawned.empty()); }
    mgr.clear(); mgr.configure(false);
}

TEST_CASE(spawn_on_client_sends_the_two_messages_and_records_owner) {
    auto& mgr = UnitNetworkManager::instance(); mgr.clear(); mgr.configure(true);
    SpawnEnv e;
    GameObject* u = hostSpawnUnitOnClient(e.req, mgr, e.hooks);
    CHECK(u == U(&e.dummy));
    const uint16_t id = mgr.wireIdOf(u);
    CHECK(id != UnitNetworkManager::kInvalidUnitId);
    CHECK(mgr.byWireId(id) == u);
    CHECK(mgr.ownerOf(u).has_value());
    if (mgr.ownerOf(u)) CHECK_EQ(*mgr.ownerOf(u), uint64_t(10));
    CHECK_EQ(e.sent.size(), size_t(3));                     // target + 2 others
    CHECK_EQ(e.spawned.size(), size_t(1));
    for (const auto& [to, p] : e.sent) {
        CHECK_EQ(p.size(), size_t(1 + 8 + 12 + 16 + 2));
        if (p.size() < 39) continue;
        const bool isTarget = to == 10;
        CHECK_EQ(p[0], static_cast<uint8_t>(isTarget ? RpcConnection::SubType::SpawnUnitOnClient
                                                       : RpcConnection::SubType::SpawnUnit));
        CHECK_EQ(hashOf(p), e.req.nameHash);                // both carry the requested name
        CHECK_EQ(static_cast<uint16_t>(p[37] | (p[38] << 8)), id);
    }
    V to; for (const auto& s : e.sent) to.push_back(s.first);
    CHECK((sorted(to) == V{10, 20, 30}));
    CHECK_EQ(e.sent.front().first, uint64_t(10));           // the client packet goes first
    mgr.clear(); mgr.configure(false);
}

TEST_CASE(spawn_on_client_local_unit_uses_remote_unit_name_unless_empty) {
    auto& mgr = UnitNetworkManager::instance(); mgr.clear(); mgr.configure(true);
    { SpawnEnv e; e.req.remoteUnitHash = 0x1111;
      hostSpawnUnitOnClient(e.req, mgr, e.hooks);
      CHECK_EQ(e.spawned.size(), size_t(1)); if (!e.spawned.empty()) CHECK_EQ(e.spawned[0], uint64_t(0x1111)); }
    mgr.clear();
    { SpawnEnv e; // default remote hash == empty idstring -> original name
      hostSpawnUnitOnClient(e.req, mgr, e.hooks);
      CHECK_EQ(e.spawned.size(), size_t(1)); if (!e.spawned.empty()) CHECK_EQ(e.spawned[0], e.req.nameHash); }
    mgr.clear(); mgr.configure(false);
}

TEST_CASE(spawn_on_client_failed_local_spawn_returns_nil_and_sends_nothing) {
    auto& mgr = UnitNetworkManager::instance(); mgr.clear(); mgr.configure(true);
    SpawnEnv e; e.hooks.spawnLocal = [](uint64_t) -> GameObject* { return nullptr; };
    CHECK(hostSpawnUnitOnClient(e.req, mgr, e.hooks) == nullptr);
    CHECK(e.sent.empty());
    mgr.clear(); mgr.configure(false);
}

TEST_CASE(peers_client_positions_drive_the_distance_filter) {
    FakeTransport* t; auto& m = peersSetup(t);
    m.addClient(10); m.addClient(20);
    m.setClientPosition(10, 0.f, 0.f, 0.f);
    m.setClientPosition(20, 100.f, 0.f, 0.f);
    m.setClientPosition(30, 0.f, 0.f, 0.f);   // not a client: ignored
    NetworkState::instance().setRole(NetworkRole::Server);
    CHECK((sorted(m.clientsWithinDistance(0.f, 0.f, 0.f, 50.f)) == V{10}));
    CHECK((sorted(m.clientsWithinDistance(0.f, 0.f, 0.f, 150.f)) == V{10, 20}));
    NetworkState::instance().setRole(NetworkRole::Client);
    CHECK(m.clientsWithinDistance(0.f, 0.f, 0.f, 150.f).empty());
    NetworkState::instance().setRole(NetworkRole::Server);
    m.removeClient(10);
    CHECK((sorted(m.clientsWithinDistance(0.f, 0.f, 0.f, 150.f)) == V{20}));
    m.clearPeerLists();
    CHECK(m.clientsWithinDistance(0.f, 0.f, 0.f, 150.f).empty());
    peersTeardown(m);
}

TEST_CASE(peers_connection_limit_and_position_ack_clock_are_tracked) {
    FakeTransport* t; auto& m = peersSetup(t);
    CHECK_EQ(m.connectionNrLimit(), 0);
    m.setConnectionNrLimit(8);
    CHECK_EQ(m.connectionNrLimit(), 8);
    CHECK_EQ(m.timeSincePositionAck(), 0.f);
    m.notePositionUpdate();
    CHECK(m.timeSincePositionAck() >= 0.f);
    peersTeardown(m);
}
