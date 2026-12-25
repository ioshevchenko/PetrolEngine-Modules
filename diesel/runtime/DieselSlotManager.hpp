#ifndef PETROLENGINE_DIESEL_SLOT_MANAGER_HPP
#define PETROLENGINE_DIESEL_SLOT_MANAGER_HPP

#include <algorithm>
#include <array>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "world/GameObject.hpp"
#include "world/ObjectMembership.hpp"
#include "world/Scene.hpp"
#include "world/UnitStateRules.hpp"

namespace diesel {
    // Diesel slot ownership and policy sidecar, keyed by GameObject*. Core world only knows the
    // neutral world::objectMembership() hooks; all slot state, bucket ordering, migration and
    // limit/timed/dual policies live here. Installed through the neutral membership seam.
    class DieselSlotManager {
    public:
        struct SlotPolicy {
            enum class Kind { Limited, Timed, DualLimited };
            Kind kind = Kind::Limited;
            int limit = 0;
            int partnerSlot = -1;
            float seconds = 0.f;
        };
        struct SlotBucket {
            std::vector<GameObject*> units;   // front = head (newest enabled), back = eviction victim
            std::vector<SlotPolicy> policies; // evaluated in install order
        };

        static DieselSlotManager& instance() {
            // Immortal storage: hooks may still be notified during engine/static shutdown.
            static auto* manager = new DieselSlotManager();
            return *manager;
        }

        void install() {
            if (m_installed) return;
            world::ObjectMembershipHooks hooks;
            hooks.matches = &hookMatches;
            hooks.categoryOf = &hookCategoryOf;
            hooks.applyInitialCategory = &hookApplyInitialCategory;
            hooks.unitAdded = &hookUnitAdded;
            hooks.unitRemoved = &hookUnitRemoved;
            hooks.unitStateChanged = &hookUnitStateChanged;
            hooks.unitsCleared = &hookUnitsCleared;
            hooks.unitDestroyed = &hookUnitDestroyed;
            hooks.sceneUpdated = &hookSceneUpdated;
            world::objectMembership().install(hooks, this);
            m_installed = true;
            // Catch up units already registered in a live Scene before this provider was installed.
            if (auto* scene = core::Scene::instance()) {
                if (auto* manager = scene->unitManager()) {
                    for (const auto& unit : manager->getUnits())
                        if (unit) onUnitAdded(unit.get());
                }
            }
        }

        void shutdown() {
            clearRuntimeState();
            for (auto& bucket : m_slotBuckets) bucket.policies.clear();
            m_nowSeconds = 0.0;
            if (m_installed) {
                world::objectMembership().uninstall(this);
                m_installed = false;
            }
        }

        [[nodiscard]] bool installed() const { return m_installed; }

        void setSlot(GameObject* unit, int32_t slot) {
            if (!unit) return;
            const auto it = m_slotValue.find(unit);
            const int32_t current = it == m_slotValue.end() ? -1 : it->second;
            if (current == slot) return;
            if (slot == -1) m_slotValue.erase(unit);
            else m_slotValue[unit] = slot;
            if (unit->isDead()) return;
            if (m_managed.find(unit) == m_managed.end()) return;
            if (std::find(m_pendingMoves.begin(), m_pendingMoves.end(), unit) == m_pendingMoves.end())
                m_pendingMoves.push_back(unit);
        }

        [[nodiscard]] int32_t slotOf(const GameObject* unit) const {
            if (!unit) return -1;
            const auto it = m_slotValue.find(const_cast<GameObject*>(unit));
            return it == m_slotValue.end() ? -1 : it->second;
        }

        [[nodiscard]] bool inSlot(const GameObject* unit, uint64_t mask) const {
            return world::unit_state::categoryMatches(slotOf(unit), mask);
        }

        void setSlotLimited(int slot, int limit) {
            if (!inRange(slot)) return;
            SlotPolicy p;
            p.kind = SlotPolicy::Kind::Limited;
            p.limit = limit;
            m_slotBuckets[slot].policies = {p};
        }

        void setSlotInfinite(int slot) {
            if (!inRange(slot)) return;
            m_slotBuckets[slot].policies.clear();
        }

        void setSlotDualLimited(int slot, int partnerSlot, int limit) {
            if (!inRange(slot) || !inRange(partnerSlot)) return;
            SlotPolicy p;
            p.kind = SlotPolicy::Kind::DualLimited;
            p.partnerSlot = partnerSlot;
            p.limit = limit;
            m_slotBuckets[slot].policies = {p};
        }

        void setSlotTimed(int slot, float seconds) {
            if (!inRange(slot)) return;
            SlotPolicy p;
            p.kind = SlotPolicy::Kind::Timed;
            p.seconds = seconds;
            m_slotBuckets[slot].policies = {p};
        }

        void setSlotTimedLimited(int slot, float seconds, int limit) {
            if (!inRange(slot)) return;
            SlotPolicy timed;
            timed.kind = SlotPolicy::Kind::Timed;
            timed.seconds = seconds;
            SlotPolicy limited;
            limited.kind = SlotPolicy::Kind::Limited;
            limited.limit = limit;
            m_slotBuckets[slot].policies = {timed, limited};
        }

        [[nodiscard]] const SlotBucket* slotBucket(int slot) const {
            return inRange(slot) ? &m_slotBuckets[slot] : nullptr;
        }

    private:
        static bool inRange(int slot) { return slot >= 0 && slot < 64; }

        static bool hookMatches(void* context, const GameObject* unit, uint64_t mask) {
            return static_cast<DieselSlotManager*>(context)->inSlot(unit, mask);
        }
        static int32_t hookCategoryOf(void* context, const GameObject* unit) {
            return static_cast<DieselSlotManager*>(context)->slotOf(unit);
        }
        static void hookApplyInitialCategory(void* context, GameObject* unit, int32_t category) {
            static_cast<DieselSlotManager*>(context)->setSlot(unit, category);
        }
        static void hookUnitAdded(void* context, GameObject* unit) {
            static_cast<DieselSlotManager*>(context)->onUnitAdded(unit);
        }
        static void hookUnitRemoved(void* context, GameObject* unit) {
            static_cast<DieselSlotManager*>(context)->onUnitRemoved(unit);
        }
        static void hookUnitStateChanged(void* context, GameObject* unit) {
            static_cast<DieselSlotManager*>(context)->repositionInBucket(unit);
        }
        static void hookUnitsCleared(void* context) {
            static_cast<DieselSlotManager*>(context)->onUnitsCleared();
        }
        static void hookUnitDestroyed(void* context, GameObject* unit) {
            static_cast<DieselSlotManager*>(context)->onUnitDestroyed(unit);
        }
        static void hookSceneUpdated(void* context, core::Scene& scene, float nowSeconds) {
            static_cast<DieselSlotManager*>(context)->update(scene, nowSeconds);
        }

        void onUnitAdded(GameObject* unit) {
            if (!unit) return;
            m_managed.insert(unit);
            const int32_t slot = slotOf(unit);
            if (inRange(slot)) insertIntoBucket(unit, slot);
        }

        void onUnitRemoved(GameObject* unit) {
            if (!unit) return;
            std::erase(m_pendingMoves, unit);
            removeFromBucket(unit);
            m_managed.erase(unit);
        }

        void onUnitsCleared() {
            m_managed.clear();
            m_pendingMoves.clear();
            m_bucketOf.clear();
            m_bucketTimestamp.clear();
            for (auto& bucket : m_slotBuckets) bucket.units.clear(); // policies stay installed
        }

        void onUnitDestroyed(GameObject* unit) {
            if (!unit) return;
            std::erase(m_pendingMoves, unit);
            removeFromBucket(unit);
            m_managed.erase(unit);
            m_slotValue.erase(unit);
        }

        void clearRuntimeState() {
            m_pendingMoves.clear();
            m_managed.clear();
            m_bucketOf.clear();
            m_bucketTimestamp.clear();
            m_slotValue.clear();
            for (auto& bucket : m_slotBuckets) bucket.units.clear();
        }

        void insertIntoBucket(GameObject* unit, int slot) {
            if (!unit || !inRange(slot)) return;
            auto& bucket = m_slotBuckets[slot];
            world::unit_state::categoryBucketInsert(bucket.units, unit, unit->isEnabled());
            m_bucketOf[unit] = slot;
            // Timestamp bucket membership for timed policies; refreshed on every insertion/move.
            m_bucketTimestamp[unit] = static_cast<float>(m_nowSeconds);
        }

        void removeFromBucket(GameObject* unit) {
            if (!unit) return;
            const auto it = m_bucketOf.find(unit);
            if (it == m_bucketOf.end()) return;
            const int slot = it->second;
            if (inRange(slot)) std::erase(m_slotBuckets[slot].units, unit);
            m_bucketOf.erase(it);
            m_bucketTimestamp.erase(unit);
        }

        void repositionInBucket(GameObject* unit) {
            if (!unit) return;
            const auto it = m_bucketOf.find(unit);
            if (it == m_bucketOf.end()) return;
            const int slot = it->second;
            if (!inRange(slot)) return;
            auto& bucket = m_slotBuckets[slot];
            std::erase(bucket.units, unit);
            world::unit_state::categoryBucketInsert(bucket.units, unit, unit->isEnabled());
            m_bucketTimestamp[unit] = static_cast<float>(m_nowSeconds);
        }

        void update(core::Scene& world, float nowSeconds) {
            m_nowSeconds = nowSeconds;
            // Phase 1: migrate pending slot changes between buckets.
            std::vector<GameObject*> pending;
            pending.swap(m_pendingMoves);
            for (GameObject* unit : pending) {
                if (!unit || unit->isDead()) continue;
                if (m_managed.find(unit) == m_managed.end()) continue;
                const int newSlot = slotOf(unit);
                const auto it = m_bucketOf.find(unit);
                const int oldSlot = it == m_bucketOf.end() ? -1 : it->second;
                if (newSlot == oldSlot) continue;
                if (oldSlot >= 0) removeFromBucket(unit);
                if (inRange(newSlot)) insertIntoBucket(unit, newSlot);
            }

            // Phase 2: apply slot policies in install order. Each policy evicts the bucket tail
            // while its condition holds; Timed+Limited then sees the post-timed count.
            for (int slot = 0; slot < 64; ++slot) {
                auto& bucket = m_slotBuckets[slot];
                for (size_t pi = 0; pi < bucket.policies.size(); ++pi) {
                    const SlotPolicy policy = bucket.policies[pi];
                    GameObject* lastRemoved = nullptr;
                    while (!bucket.units.empty()) {
                        GameObject* tail = bucket.units.back();
                        if (tail == lastRemoved) break;
                        bool evict = false;
                        switch (policy.kind) {
                            case SlotPolicy::Kind::Limited:
                                evict = world::unit_state::categoryLimitExceeded(
                                    static_cast<int>(bucket.units.size()), policy.limit);
                                break;
                            case SlotPolicy::Kind::Timed: {
                                const auto tit = m_bucketTimestamp.find(tail);
                                const float inserted = tit == m_bucketTimestamp.end()
                                                           ? nowSeconds : tit->second;
                                evict = world::unit_state::categoryTimedExpired(
                                    nowSeconds, inserted, policy.seconds);
                                break;
                            }
                            case SlotPolicy::Kind::DualLimited: {
                                int partnerCount = 0;
                                if (inRange(policy.partnerSlot) && policy.partnerSlot != slot)
                                    partnerCount = static_cast<int>(
                                        m_slotBuckets[policy.partnerSlot].units.size());
                                evict = world::unit_state::categoryDualLimitExceeded(
                                    static_cast<int>(bucket.units.size()), partnerCount,
                                    policy.limit);
                                break;
                            }
                        }
                        if (!evict) break;
                        lastRemoved = tail;
                        world::unit_state::categoryBucketEvictTail(bucket.units);
                        m_bucketOf.erase(tail);
                        m_bucketTimestamp.erase(tail);
                        world.requestUnitDeletion(tail);
                    }
                }
            }
        }

        std::array<SlotBucket, 64> m_slotBuckets{};
        std::unordered_map<GameObject*, int32_t> m_slotValue;
        std::unordered_map<GameObject*, int> m_bucketOf;
        std::unordered_map<GameObject*, float> m_bucketTimestamp;
        std::unordered_set<GameObject*> m_managed;
        std::vector<GameObject*> m_pendingMoves;
        double m_nowSeconds = 0.0;
        bool m_installed = false;
    };

    inline DieselSlotManager& slotManager() {
        auto& manager = DieselSlotManager::instance();
        manager.install();
        return manager;
    }
}

#endif
