#pragma once
#include <sol/sol.hpp>
#include "network/IPv4Endpoint.hpp"
#include "core/Idstring.hpp"
#include "core/Math/Vector3.hpp"
#include "core/Math/Quaternion.hpp"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class GameObject;

namespace scripting::bindings {
    // An RPC connection handle exposed to Lua: it carries the remote peer's SteamID and,
    // via its __index, turns `rpc:message_name(args)` into an encoded send to that peer.
    // Pure data, so the exec state swap carries it in Global (NetworkPeer:save keeps data.rpc).
    struct RpcConnection {
        uint64_t remoteId = 0;     // SteamID64, or an IPv4Endpoint token for "TCP_IP" peers
        // Network:broadcast(port) caller: rpc:name(args) goes to every LAN broadcast address.
        bool lanBroadcast = false;
        uint16_t broadcastPort = 0;
        // Multi-address RPCCaller (Network:clients()/all()/server()...): rpc:name(args) goes to every
        // address in `targets`; num_peers/ip_at_index enumerate them. Plain handles use remoteId only.
        bool multi = false;
        std::vector<uint64_t> targets;
        [[nodiscard]] std::vector<uint64_t> addresses() const { return multi ? targets : std::vector<uint64_t>{remoteId}; }
        [[nodiscard]] bool isIp() const { return network::rpc::IPv4Endpoint::isToken(remoteId); }
        // "a.b.c.d:port" for IPv4 peers (Lua splits it on ':'), decimal SteamID64 otherwise.
        [[nodiscard]] static std::string idStrOf(uint64_t id) {
            if (const auto ep = network::rpc::IPv4Endpoint::fromToken(id)) return ep->toString();
            return std::to_string(id);
        }
        [[nodiscard]] std::string idStr() const {
            if (const auto ep = network::rpc::IPv4Endpoint::fromToken(remoteId)) return ep->toString();
            return std::to_string(remoteId);
        }
    };

    void registerNetwork(sol::state_view& lua);
    // Network-aware World:spawn_unit (x64). `plain` spawns the unit locally (and instantiates its
    // extensions). Server: network id + SpawnUnit broadcast; client: only network_sync "client" units
    // (ClientSpawnUnit to the server, pending until AssignClientUnit), others return nullptr.
    GameObject* spawnUnitNetworked(const core::Idstring& name, const core::math::Vector3& pos,
                             const core::math::Quaternion& rot, const std::function<GameObject*()>& plain);
    // Release RPC receivers and the send callback (which hold sol references) before Lua dies.
    void clearNetworkReceivers();
}
