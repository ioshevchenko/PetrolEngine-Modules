#pragma once
// Host-side Network:spawn_unit_on_client (x64), sol-free so it is unit-testable.
// Order differs from native only in that the local spawn happens first (so a failed spawn sends nothing).
#include "RpcConnection.hpp"
#include "diesel/network/UnitNetworkManager.h"
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace network::rpc {

    // Idstring hash of "" - native falls back to the unit's own name when the unit_data
    // remote_unit (+688) equals it.
    inline constexpr uint64_t kEmptyIdstringHash = 0x8DB63936938575BFull;
    // <network sync="client"> == enum 3; the only mode the host may spawn remotely.
    inline constexpr const char* kSyncClient = "client";

    struct HostSpawnRequest {
        bool isServer = false;          // Network role == 1
        bool targetIsClient = false;    // rpc is in the client list
        uint64_t target = 0;            // the client's address
        std::vector<uint64_t> peers;    // every connection (the SpawnUnit goes to all except target)
        uint64_t nameHash = 0;          // requested unit name (both packets carry it)
        std::string networkSync;        // unit_data network_sync mode ("none" when undeclared)
        uint64_t remoteUnitHash = kEmptyIdstringHash; // unit_data remote_unit (+688)
        float pos[3] = {0, 0, 0};
        float rot[4] = {0, 0, 0, 1};    // x y z w
    };

    struct HostSpawnHooks {
        std::function<GameObject*(uint64_t nameHash)> spawnLocal;                        // spawns at request pos/rot
        std::function<void(uint64_t target, std::vector<uint8_t>)> send;           // queue a sub-packet to a peer
        std::function<void(GameObject*)> destroyLocal;                                   // optional rollback
    };

    inline GameObject* hostSpawnUnitOnClient(const HostSpawnRequest& req, core::manager::UnitNetworkManager& mgr,
                                       const HostSpawnHooks& hooks) {
        // server role + the rpc must be in the client list. The unit_data
        // network_sync must be enum 3 ("client").
        if (!req.isServer || !req.targetIsClient) return nullptr;
        if (req.networkSync != kSyncClient) return nullptr;
        if (!hooks.spawnLocal || !hooks.send) return nullptr;

        // The host keeps the unit_data remote_unit (+688) version locally (original name when empty).
        const uint64_t localName = req.remoteUnitHash == kEmptyIdstringHash ? req.nameHash : req.remoteUnitHash;
        GameObject* unit = hooks.spawnLocal(localName);
        if (!unit) return nullptr;
        const uint16_t id = mgr.hostRegister(unit);
        if (id == core::manager::UnitNetworkManager::kInvalidUnitId) {
            if (hooks.destroyLocal) hooks.destroyLocal(unit);
            return nullptr;
        }

        const auto bits = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; };
        const auto packet = [&](RpcConnection::SubType type) {
            return RpcConnection::buildSpawnUnit(req.nameHash,
                bits(req.pos[0]), bits(req.pos[1]), bits(req.pos[2]),
                bits(req.rot[0]), bits(req.rot[1]), bits(req.rot[2]), bits(req.rot[3]), id, type);
        };
        hooks.send(req.target, packet(RpcConnection::SubType::SpawnUnitOnClient));
        for (const uint64_t peer : req.peers)
            if (peer != req.target) hooks.send(peer, packet(RpcConnection::SubType::SpawnUnit));
        mgr.setOwner(unit, req.target);
        return unit;
    }
}
