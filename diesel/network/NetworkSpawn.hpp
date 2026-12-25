#pragma once
// Network-aware unit spawn (x64) and the ClientSpawnUnit / AssignClientUnit handshake
// (on the host, on the client), sol-free so it is unit-testable.
// Also the unit-reference encoder that emits tag2 for a client's still-pending spawn.
#include "RpcConnection.hpp"
#include "RpcValue.hpp"
#include "HostUnitSpawn.hpp"   // kSyncClient
#include "diesel/network/UnitNetworkManager.h"
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace network::rpc {

    enum class NetSpawnRole { None, Server, Client };

    // x64: unit_data network_sync enum in {0 none, 4 husk, 6 save} spawns locally only; every
    // other mode (1 spawn, 2 bodies, 3 client, 5 unit) takes the networked path. Unknown strings = enum 0.
    inline bool syncIsNetworked(const std::string& sync) {
        return sync == "spawn" || sync == "bodies" || sync == kSyncClient || sync == "unit";
    }

    struct NetSpawnRequest {
        NetSpawnRole role = NetSpawnRole::None;
        std::string networkSync;                 // unit_data network_sync ("none" when undeclared)
        uint64_t nameHash = 0;
        float pos[3] = {0, 0, 0};
        float rot[4] = {0, 0, 0, 1};             // x y z w
        std::optional<uint64_t> server;          // client: stored server address (Network+296)
    };

    struct NetSpawnHooks {
        std::function<GameObject*()> spawnLocal;                                  // plain local spawn
        std::function<void(std::vector<uint8_t>)> broadcast;                // server: SpawnUnit to every peer
        std::function<void(uint64_t, std::vector<uint8_t>)> send;           // client: ClientSpawnUnit to the server
    };

    namespace detail {
        inline uint32_t floatBits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
        inline std::vector<uint8_t> spawnPacket(uint64_t name, const float* p, const float* q, uint16_t id,
                                                RpcConnection::SubType type) {
            return RpcConnection::buildSpawnUnit(name, floatBits(p[0]), floatBits(p[1]), floatBits(p[2]),
                                                 floatBits(q[0]), floatBits(q[1]), floatBits(q[2]), floatBits(q[3]),
                                                 id, type);
        }
    }

    // Scene spawn path (x64). role None or a local-only sync mode: plain spawn. Server: spawn,
    // allocate the network id, announce SpawnUnit to every peer unless a snapshot apply is running
    // (mgr+144 != 0), sync "client" units join the owned set. Client: only sync "client" is allowed (else
    // nil); the unit spawns with network id -1 under a fresh local id, ClientSpawnUnit (0x0A) goes to the
    // stored server and the unit waits in the pending map for AssignClientUnit. Local spawn happens
    // before id allocation/sending (native sends first) so a failed spawn sends nothing.
    inline GameObject* networkAwareSpawn(const NetSpawnRequest& req, core::manager::UnitNetworkManager& mgr,
                                   const NetSpawnHooks& hooks) {
        if (!hooks.spawnLocal) return nullptr;
        if (req.role == NetSpawnRole::None || !syncIsNetworked(req.networkSync)) return hooks.spawnLocal();
        const bool clientSync = req.networkSync == kSyncClient;
        if (req.role == NetSpawnRole::Server) {
            GameObject* unit = hooks.spawnLocal();
            if (!unit) return nullptr;
            const uint16_t id = mgr.hostRegister(unit);
            if (id == core::manager::UnitNetworkManager::kInvalidUnitId) return unit;   // id space exhausted: local only
            if (!mgr.applyInProgress() && hooks.broadcast)
                hooks.broadcast(detail::spawnPacket(req.nameHash, req.pos, req.rot, id, RpcConnection::SubType::SpawnUnit));
            if (clientSync) mgr.takeOwnership(unit);
            return unit;
        }
        if (!clientSync) return nullptr;
        GameObject* unit = hooks.spawnLocal();
        if (!unit) return nullptr;
        const uint16_t local = mgr.nextLocalSpawnId();
        if (req.server && hooks.send)
            hooks.send(*req.server, detail::spawnPacket(req.nameHash, req.pos, req.rot, local,
                                                        RpcConnection::SubType::ClientSpawnUnit));
        mgr.registerPending(local, unit);
        return unit;
    }

    // Client handler for AssignClientUnit (0x0B), x64: role client and sender == stored server
    // only. Payload after the type byte is [u16 client local id][u16 net id].
    inline bool handleAssignClientUnit(core::manager::UnitNetworkManager& mgr, bool roleIsClient,
                                       std::optional<uint64_t> server, uint64_t sender,
                                       const uint8_t* data, size_t size) {
        if (!roleIsClient || !server || *server != sender || !data || size < 4) return false;
        const auto local = static_cast<uint16_t>(data[0] | (data[1] << 8));
        const auto net = static_cast<uint16_t>(data[2] | (data[3] << 8));
        return mgr.assignClientUnit(local, net);
    }

    struct ClientSpawnRequest {
        bool isServer = false;          // Network role == 1
        bool senderIsClient = false;    // sender is in the client list
        uint64_t sender = 0;
        std::vector<uint64_t> peers;    // every connection
        const uint8_t* data = nullptr;  // payload after the type byte
        size_t size = 0;
    };
    struct ClientSpawnHooks {
        std::function<GameObject*(uint64_t nameHash, const float* pos, const float* rot)> spawnLocal;
        std::function<void(uint64_t to, std::vector<uint8_t>)> send;
        std::function<void(GameObject*)> destroyLocal;   // optional rollback when no network id is left
    };

    // Host handler for ClientSpawnUnit (0x0A), x64: role server and sender in the
    // client list only. Allocates the net id, SpawnUnit (0x07) to every connection but the sender,
    // AssignClientUnit (0x0B, [u16 local][u16 net]) to the sender, owner = sender, peer ref (sender,
    // local) for tag2 resolution, then UnitSpawned (0x18, u32 local id) to the sender.
    inline GameObject* handleClientSpawnUnit(const ClientSpawnRequest& req, core::manager::UnitNetworkManager& mgr,
                                       const ClientSpawnHooks& hooks) {
        if (!req.isServer || !req.senderIsClient || !req.data || req.size < 38) return nullptr;
        if (!hooks.spawnLocal || !hooks.send) return nullptr;
        uint64_t name; float pos[3], rot[4];
        std::memcpy(&name, req.data, 8);
        std::memcpy(pos, req.data + 8, 12);
        std::memcpy(rot, req.data + 20, 16);
        const auto local = static_cast<uint16_t>(req.data[36] | (req.data[37] << 8));
        GameObject* unit = hooks.spawnLocal(name, pos, rot);
        if (!unit) return nullptr;
        const uint16_t id = mgr.hostRegister(unit);
        if (id == core::manager::UnitNetworkManager::kInvalidUnitId) {
            if (hooks.destroyLocal) hooks.destroyLocal(unit);
            return nullptr;
        }
        for (const uint64_t peer : req.peers)
            if (peer != req.sender)
                hooks.send(peer, detail::spawnPacket(name, pos, rot, id, RpcConnection::SubType::SpawnUnit));
        hooks.send(req.sender, RpcConnection::buildAssignClientUnitId(local, id));
        mgr.setOwner(unit, req.sender);
        mgr.registerPeerRef(req.sender, local, unit);
        hooks.send(req.sender, RpcConnection::buildUnitSpawned(local));
        return unit;
    }

    // GameObject-reference encoder (x64): null -> tag0 -1; network id -> tag0; else world/slot id ->
    // tag1; else a pending client-local spawn -> tag2 + local id; else tag0 -1. The wire writer clamps to
    // the range table.
    inline UnitRef encodeUnitRef(const core::manager::UnitNetworkManager& mgr, GameObject* u) {
        if (!u) return UnitRef{};
        const uint16_t id = mgr.wireIdOf(u);
        if (id != core::manager::UnitNetworkManager::kInvalidUnitId) return UnitRef{static_cast<int32_t>(id)};
        const auto slot = mgr.slotIdOf(u);
        if (slot >= 0) return UnitRef{slot, 1};
        if (const auto local = mgr.pendingLocalOf(u)) return UnitRef{static_cast<int32_t>(*local), 2};
        return UnitRef{};
    }
}
