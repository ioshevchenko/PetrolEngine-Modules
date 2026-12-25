#include "UnitNetworkManager.h"

namespace core::manager {

    UnitNetworkManager& UnitNetworkManager::instance() {
        // Units can be destroyed during static shutdown, after other singletons.
        static auto* s = new UnitNetworkManager();
        return *s;
    }

    void UnitNetworkManager::configure(bool is3x) {
        m_maxWireId = is3x ? kMaxWireId3x : kMaxUnitId;
        m_maxAllocId = is3x ? kMaxAllocId3x : kMaxUnitId;
        m_maxSlot = is3x ? kMaxSlotId3x : kMaxSlotId;
        m_roundRobin = is3x;
    }

    uint16_t UnitNetworkManager::allocId() {
        if (m_roundRobin) {
            // id = (id + 1) % 0x1FFE, skipping ids in use.
            const uint32_t modulus = static_cast<uint32_t>(m_maxAllocId) + 1u;
            for (uint32_t tries = 0; tries < modulus; ++tries) {
                m_cursor = static_cast<uint16_t>((m_cursor + 1u) % modulus);
                if (!m_byId.contains(m_cursor)) return m_cursor;
            }
            return kInvalidUnitId;
        }
        while (!m_free.empty()) {
            const uint16_t id = m_free.back();
            m_free.pop_back();
            if (!m_byId.contains(id)) return id;
        }
        while (m_next <= m_maxAllocId && m_byId.contains(m_next)) ++m_next;
        if (m_next > m_maxAllocId) return kInvalidUnitId;
        return m_next++;
    }

    uint16_t UnitNetworkManager::hostRegister(GameObject* u) {
        if (!u) return kInvalidUnitId;
        if (const auto it = m_idOf.find(u); it != m_idOf.end()) return it->second;
        const uint16_t id = allocId();
        if (id == kInvalidUnitId) return kInvalidUnitId;
        m_byId[id] = u;
        m_idOf[u] = id;
        return id;
    }

    void UnitNetworkManager::clientRegister(GameObject* u, uint16_t wireId) {
        if (!u || wireId > m_maxWireId) return;
        // Evict a stale occupant of this id (re-spawn) and any prior id for this unit.
        if (const auto it = m_byId.find(wireId); it != m_byId.end() && it->second != u)
            m_idOf.erase(it->second);
        if (const auto it = m_idOf.find(u); it != m_idOf.end() && it->second != wireId)
            m_byId.erase(it->second);
        m_byId[wireId] = u;
        m_idOf[u] = wireId;
    }

    uint16_t UnitNetworkManager::wireIdOf(GameObject* u) const {
        const auto it = m_idOf.find(u);
        return it == m_idOf.end() ? kInvalidUnitId : it->second;
    }

    GameObject* UnitNetworkManager::byWireId(uint16_t wireId) const {
        const auto it = m_byId.find(wireId);
        return it == m_byId.end() ? nullptr : it->second;
    }

    void UnitNetworkManager::registerPeerRef(uint64_t peer, int32_t id, GameObject* u) {
        if (!u || id < 0) return;
        m_peerRefs[{peer, id}] = u;
    }

    GameObject* UnitNetworkManager::byPeerRef(uint64_t peer, int32_t id) const {
        const auto it = m_peerRefs.find({peer, id});
        return it == m_peerRefs.end() ? nullptr : it->second;
    }

    void UnitNetworkManager::unregister(GameObject* u) {
        m_owner.erase(u);
        m_owned.erase(u);
        m_detached.erase(u);
        std::erase_if(m_peerRefs, [u](const auto& e) { return e.second == u; });
        std::erase_if(m_pending, [u](const auto& e) { return e.second == u; });
        if (const auto slot = m_slotOf.find(u); slot != m_slotOf.end()) {
            m_bySlot.erase(slot->second);
            m_slotOf.erase(slot);
        }
        const auto it = m_idOf.find(u);
        if (it == m_idOf.end()) return;
        const uint16_t id = it->second;
        m_byId.erase(id);
        m_idOf.erase(it);
        m_free.push_back(id);
    }

    void UnitNetworkManager::clear() {
        m_owner.clear();
        m_owned.clear();
        m_detached.clear();
        m_bySlot.clear();
        m_slotOf.clear();
        m_byId.clear();
        m_idOf.clear();
        m_free.clear();
        m_peerRefs.clear();
        m_pending.clear();
        m_localSpawnCounter = 0;
        m_next = 1;
        m_cursor = 0;
    }

    void UnitNetworkManager::registerSlot(GameObject* u, int32_t slotId) {
        if (!u || slotId < -1 || slotId > m_maxSlot) return;
        if (const auto old = m_slotOf.find(u); old != m_slotOf.end()) {
            m_bySlot.erase(old->second);
            m_slotOf.erase(old);
        }
        if (slotId == -1) return;
        if (const auto occupied = m_bySlot.find(slotId); occupied != m_bySlot.end())
            m_slotOf.erase(occupied->second);
        m_bySlot[slotId] = u;
        m_slotOf[u] = slotId;
    }

    int32_t UnitNetworkManager::slotIdOf(GameObject* u) const {
        const auto it = m_slotOf.find(u);
        return it == m_slotOf.end() ? -1 : it->second;
    }

    int32_t UnitNetworkManager::ensureSlot(GameObject* u, int32_t preferredId) {
        if (!u) return -1;
        if (slotIdOf(u) >= 0) return slotIdOf(u);
        if (preferredId < 0 || preferredId > m_maxSlot || m_bySlot.contains(preferredId)) {
            preferredId = 0;
            while (preferredId <= m_maxSlot && m_bySlot.contains(preferredId)) ++preferredId;
            if (preferredId > m_maxSlot) return -1;
        }
        registerSlot(u, preferredId);
        return slotIdOf(u);
    }

    GameObject* UnitNetworkManager::bySlotId(int32_t slotId) const {
        const auto it = m_bySlot.find(slotId);
        return it == m_bySlot.end() ? nullptr : it->second;
    }
}

namespace core::manager {
    void UnitNetworkManager::setOwner(GameObject* u, uint64_t address) {
        if (u) m_owner[u] = address;
    }
    std::optional<uint64_t> UnitNetworkManager::ownerOf(GameObject* u) const {
        const auto it = m_owner.find(u);
        return it == m_owner.end() ? std::nullopt : std::optional<uint64_t>(it->second);
    }
    void UnitNetworkManager::takeOwnership(GameObject* u) { if (u) m_owned.insert(u); }
    void UnitNetworkManager::resignOwnership(GameObject* u) { m_owned.erase(u); }
    bool UnitNetworkManager::isOwned(GameObject* u) const { return m_owned.contains(u); }
    void UnitNetworkManager::detach(GameObject* u) {
        if (!u) return;
        unregister(u);
        m_detached.insert(u);
    }
    bool UnitNetworkManager::isDetached(GameObject* u) const { return m_detached.contains(u); }
}

namespace core::manager {
    uint16_t UnitNetworkManager::nextLocalSpawnId() { return m_localSpawnCounter++; }   // mgr+2, wraps at u16
    void UnitNetworkManager::registerPending(uint16_t localId, GameObject* u) { if (u) m_pending[localId] = u; }
    GameObject* UnitNetworkManager::pendingByLocal(uint16_t localId) const {
        const auto it = m_pending.find(localId);
        return it == m_pending.end() ? nullptr : it->second;
    }
    std::optional<uint16_t> UnitNetworkManager::pendingLocalOf(GameObject* u) const {
        for (const auto& [local, unit] : m_pending)
            if (unit == u) return local;
        return std::nullopt;
    }
    size_t UnitNetworkManager::pendingCount() const { return m_pending.size(); }
    bool UnitNetworkManager::assignClientUnit(uint16_t localId, uint16_t netId) {
        const auto it = m_pending.find(localId);
        if (it == m_pending.end()) return false;
        GameObject* u = it->second;
        m_pending.erase(it);
        clientRegister(u, netId);   // unit+440 = net id, mgr+8[net] = unit
        m_owned.insert(u);          // the client owns the unit it spawned
        return true;
    }
}
