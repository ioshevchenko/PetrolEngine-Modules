#ifndef PETROLENGINE_UNITNETWORKMANAGER_H
#define PETROLENGINE_UNITNETWORKMANAGER_H
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <vector>

class GameObject;

namespace core::manager {
    // Bidirectional registry for wire ids 0..4094. UINT16_MAX means unregistered;
    // the bit-packed wire sentinel is signed -1 (raw 0 with base -1).
    // The host authoritatively allocates an id when a unit first goes onto the wire; clients
    // register a unit under the id carried in the spawn message. The RPC binding uses this to
    // (de)serialize `unit`/`body`/`object3d` params: GameObject* -> wire id on send, wire id -> GameObject*
    // on receive. Mirrors the engine's per-session unit-id table (MAX_UNIT_ID = 4094).
    class UnitNetworkManager {
    public:
        static constexpr uint16_t kMaxUnitId = 4094;
        static constexpr uint16_t kInvalidUnitId = 0xFFFF;
        static constexpr int32_t kMaxSlotId = 1048576;
        // 3.0 values: network id range -1..8190 (13-bit), allocator round-robin
        // `(id+1) % 0x1FFE` so the highest allocated id is 8189; slot range -1..0x2000000.
        static constexpr uint16_t kMaxWireId3x = 8190;
        static constexpr uint16_t kMaxAllocId3x = 8189;
        static constexpr int32_t kMaxSlotId3x = 33554432;

        // Select the wire dialect. 2.x (default): ids 0..4094, freed ids reused immediately.
        // 3.0: ids up to 8189, round-robin cursor that does not reuse a freed id until it wraps.
        // Does not clear existing registrations.
        void configure(bool is3x);
        [[nodiscard]] uint16_t maxWireId() const { return m_maxWireId; }
        [[nodiscard]] uint16_t maxAllocId() const { return m_maxAllocId; }
        [[nodiscard]] int32_t maxSlotId() const { return m_maxSlot; }
        [[nodiscard]] bool roundRobin() const { return m_roundRobin; }

        static UnitNetworkManager& instance();

        // Host side: return the unit's wire id, allocating a fresh one on first use. kInvalidUnitId if the
        // id space is exhausted or `u` is null.
        uint16_t hostRegister(GameObject* u);
        // Client side: bind `u` to a wire id received from the host (handles re-spawn collisions).
        void clientRegister(GameObject* u, uint16_t wireId);

        [[nodiscard]] uint16_t wireIdOf(GameObject* u) const; // kInvalidUnitId if not registered
        [[nodiscard]] GameObject* byWireId(uint16_t wireId) const; // nullptr if unknown
        // Separate tag1/global slot domain, bound from the snapshot descriptor.
        void registerSlot(GameObject* u, int32_t slotId);
        int32_t ensureSlot(GameObject* u, int32_t preferredId);
        [[nodiscard]] int32_t slotIdOf(GameObject* u) const;
        [[nodiscard]] GameObject* bySlotId(int32_t slotId) const;

        // 3.0 tag2 unit references: a per-sender client-assigned id (looked up by peer address
        // and id). Not a world index and not shared between senders.
        void registerPeerRef(uint64_t peer, int32_t id, GameObject* u);
        [[nodiscard]] GameObject* byPeerRef(uint64_t peer, int32_t id) const;

        // Scene-snapshot apply-in-progress counter.
        void beginApply() { ++m_applyDepth; }
        void endApply() { if (m_applyDepth > 0) --m_applyDepth; }
        [[nodiscard]] int applyDepth() const { return m_applyDepth; }
        [[nodiscard]] bool applyInProgress() const { return m_applyDepth > 0; }

        // GameObject -> owning peer address (written by spawn_unit_on_client). Units without an entry
        // belong to the host itself.
        void setOwner(GameObject* u, uint64_t address);
        [[nodiscard]] std::optional<uint64_t> ownerOf(GameObject* u) const;
        // take_ownership / resign_ownership: insert/erase in the locally owned set.
        void takeOwnership(GameObject* u);
        void resignOwnership(GameObject* u);
        [[nodiscard]] bool isOwned(GameObject* u) const;
        // detach_unit: unregister and mark detached. The unit then has no network id
        // (wireIdOf() reports kInvalidUnitId).
        void detach(GameObject* u);
        [[nodiscard]] bool isDetached(GameObject* u) const;

        // Client-local spawn bookkeeping (counter + pending map). A client spawn of a
        // network_sync "client" unit gets a u16 local id
        // (post-increment from 0, wraps) and waits in the pending map until the host's
        // AssignClientUnit supplies the network id. While pending the unit encodes as tag2.
        uint16_t nextLocalSpawnId();
        void registerPending(uint16_t localId, GameObject* u);
        [[nodiscard]] GameObject* pendingByLocal(uint16_t localId) const;
        [[nodiscard]] std::optional<uint16_t> pendingLocalOf(GameObject* u) const;
        [[nodiscard]] size_t pendingCount() const;
        // AssignClientUnit: unit = pending[local]; network id bound; owned set insert; pending
        // erased. False when no unit waits under `localId`.
        bool assignClientUnit(uint16_t localId, uint16_t netId);

        // While > 0 the network-aware World:spawn_unit path is bypassed (raw local spawn for
        // host-side spawns that are announced explicitly).
        void beginRawSpawn() { ++m_rawSpawnDepth; }
        void endRawSpawn() { if (m_rawSpawnDepth > 0) --m_rawSpawnDepth; }
        [[nodiscard]] bool rawSpawnActive() const { return m_rawSpawnDepth > 0; }

        void unregister(GameObject* u);
        void clear(); // on session teardown

    private:
        UnitNetworkManager() = default;
        uint16_t allocId();

        std::unordered_map<uint16_t, GameObject*> m_byId;
        std::unordered_map<GameObject*, uint16_t> m_idOf;
        std::unordered_map<int32_t, GameObject*> m_bySlot;
        std::unordered_map<GameObject*, int32_t> m_slotOf;
        std::map<std::pair<uint64_t, int32_t>, GameObject*> m_peerRefs;
        std::unordered_map<GameObject*, uint64_t> m_owner;
        std::set<GameObject*> m_owned;
        std::set<GameObject*> m_detached;
        std::map<uint16_t, GameObject*> m_pending;   // client: own spawns waiting for a network id
        uint16_t m_localSpawnCounter = 0;
        int      m_rawSpawnDepth = 0;
        std::vector<uint16_t> m_free; // recycled ids, reused before m_next (2.x mode only)
        uint16_t m_next = 1;          // next never-used id (2.x mode)
        uint16_t m_cursor = 0;        // round-robin cursor (3.0 mode)
        uint16_t m_maxWireId = kMaxUnitId;
        uint16_t m_maxAllocId = kMaxUnitId;
        int32_t  m_maxSlot = kMaxSlotId;
        bool     m_roundRobin = false;
        int      m_applyDepth = 0;
    };
}

#endif
