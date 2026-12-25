#ifndef PETROLENGINE_UNITSNAPSHOTADAPTER_HPP
#define PETROLENGINE_UNITSNAPSHOTADAPTER_HPP

#include <functional>
#include <optional>
#include <span>
#include <vector>
#include <unordered_map>
#include "diesel/network/UnitDataBlob.hpp"
#include "diesel/network/WorldSyncProfile.hpp"

class GameObject;

namespace core {
    class Scene;
    // Host: unit -> raw scriptdata bytes (empty => present=0). Client: apply raw
    // scriptdata bytes to the unit's mission_element_data. Both are injected by the
    // scripting module at startup (sol2 lives there, not in world/).
    using TailSerializer = std::function<std::vector<uint8_t>(GameObject&)>;
    using TailApplier    = std::function<void(GameObject&, std::span<const uint8_t>)>;
    // 3.0: the per-unit tail is a Lua value (x64), serialized/applied through the same
    // injected scripting bridge.
    using TailValueSerializer = std::function<std::optional<network::rpc::worldsync::LuaValue>(GameObject&)>;
    using TailValueApplier    = std::function<void(GameObject&, const network::rpc::worldsync::LuaValue&)>;

    // Collect units in record order, registering network IDs for the outgoing snapshot.
    std::vector<GameObject*> snapshotUnits(const Scene& world);
    std::vector<network::rpc::worldsync::UnitSnapshot> serializeSnapshot(
        const Scene& world, const network::rpc::worldsync::WorldSyncProfile& profile,
        const TailSerializer& tail, const TailValueSerializer& tailValue);

    // Spawn and post-initialize the records, filling their unit-key map for Lua references.
    bool applySnapshot(const Scene& world, const std::vector<network::rpc::worldsync::UnitSnapshot>& snapshots,
                       const network::rpc::worldsync::WorldSyncProfile& profile,
                       std::unordered_map<uint64_t, GameObject*>& keyMap,
                       const TailApplier& applyTail, const TailValueApplier& applyTailValue);
}

#endif
