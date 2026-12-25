#pragma once
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include "diesel/network/UnitNetworkManager.h"
#include "diesel/network/UnitDataBlob.hpp"

class GameObject;

namespace core {

    // Scene-agnostic transactional snapshot apply (x64), so the order of operations is
    // testable without a World:
    //   1. apply-in-progress counter (native mgr+144) goes up for the whole call and is restored
    //      even if a hook throws;
    //   2. `purge` deletes the units that exist before the snapshot (native: every world unit whose
    // unit_data network_sync != none, via predicate, plus attached
    // children) BEFORE anything is spawned;
    // 3. pass 1 spawns every record (native) and registers its network id / slot id;
    // 4. pass 2 post-initialises every spawned unit (native).
    struct SnapshotApplyHooks {
        std::function<void()> purge;
        std::function<GameObject*(const network::rpc::worldsync::UnitSnapshot&)> spawn;
        std::function<void(GameObject&, const network::rpc::worldsync::UnitSnapshot&)> postInit;
    };

    // Purge criterion: a pre-existing world unit is deleted when its unit_data network_sync
    // enum != 0, i.e. the <network sync> mode is not "none". Attached children are not modelled
    // and the `UnitsToDeleteOnLoad` set has no counterpart in this engine.
    inline bool unitSyncIsNetworked(const std::string& sync) {
        return !sync.empty() && sync != "none";
    }

    // Transform the unit is spawned at. In 3.0 the descriptor carries the spawn transform. The
    // 2.x record has no spawn transform: the first dynamic body (flagA && mode 1) stands in for
    // it, else the origin.
    inline std::pair<core::math::Vector3, core::math::Quaternion> snapshotSpawnTransform(
        const network::rpc::worldsync::UnitSnapshot& s, const network::rpc::worldsync::WorldSyncProfile& prof) {
        if (prof.v3Layout) return {s.spawn_pos, s.spawn_rot};
        for (const auto& e : s.elements)
            if (e.flagA && e.mode == 1) return {e.position, e.rotation};
        return {core::math::Vector3{}, core::math::Quaternion{}};
    }

    // Returns false if any record could not be applied (invalid id, spawn failed); the rest are
    // still applied (native applies what it can).
    inline bool applySnapshotTransaction(const std::vector<network::rpc::worldsync::UnitSnapshot>& snaps,
                                         const SnapshotApplyHooks& hooks) {
        auto& registry = manager::UnitNetworkManager::instance();
        struct Guard {
            manager::UnitNetworkManager& m;
            explicit Guard(manager::UnitNetworkManager& mm) : m(mm) { m.beginApply(); }
            ~Guard() { m.endApply(); }
        } guard(registry);

        bool complete = true;
        if (hooks.purge) hooks.purge();

        std::vector<std::pair<GameObject*, const network::rpc::worldsync::UnitSnapshot*>> spawned;
        spawned.reserve(snaps.size());
        for (const auto& s : snaps) {
            if (s.networkId() < -1 || s.networkId() > static_cast<int32_t>(registry.maxWireId())) {
                complete = false;
                continue;
            }
            GameObject* u = hooks.spawn ? hooks.spawn(s) : nullptr;
            if (!u) { complete = false; continue; }
            registry.registerSlot(u, s.ext_id);
            if (s.networkId() >= 0)
                registry.clientRegister(u, static_cast<uint16_t>(s.networkId()));
            spawned.emplace_back(u, &s);
        }
        if (hooks.postInit)
            for (const auto& [u, s] : spawned) hooks.postInit(*u, *s);
        return complete;
    }

}
