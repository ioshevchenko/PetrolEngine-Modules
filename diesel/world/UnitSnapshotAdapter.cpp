#include "UnitSnapshotAdapter.hpp"
#include "DieselUnitMetadata.hpp"
#include "physics/PhysicsWorld.hpp"
#include "diesel/network/SnapshotApply.hpp"
#include "diesel/network/UnitNetworkManager.h"
#include "diesel/runtime/DieselUnitRegistry.hpp"
#include "world/Scene.hpp"

#include <iostream>

namespace core {
    using namespace network::rpc::worldsync;

    static UnitSnapshot toSnapshot(GameObject& unit, const TailSerializer& tail, const WorldSyncProfile& prof,
                            const TailValueSerializer& tailValue) {
        // The profile's quantization is applied by the BitWriter; the snapshot keeps raw floats.
        auto& phys = physics::PhysicsWorld::instance();
        UnitSnapshot s;
        s.name_id = unit.getName().raw_hash();   // wire carries the unswapped hash; applySnapshot reads Idstring(raw)
        s.unit_id = diesel::DieselUnitRegistry::instance()->editorId(&unit);
        const auto wireId = manager::UnitNetworkManager::instance().wireIdOf(&unit);
        s.spawn_index = wireId != manager::UnitNetworkManager::kInvalidUnitId ? wireId : -1;
        auto& registry = manager::UnitNetworkManager::instance();
        s.ext_id = registry.ensureSlot(&unit, unit.id()); // native desc+60: separate GameObject slot/key id
        s.flag0 = false; // no known unit-level flag mapped yet
        s.flag1 = false;

        const auto& components = unit.componentState();
        s.state_mask.resize(components.componentCount());
        for (size_t i = 0; i < components.componentCount(); ++i)
            s.state_mask[i] = components.componentEnabled(i);

        for (const auto& body : unit.physicsBodies()) {
            UnitSnapshotElement e;
            e.flagA = body.bodyId != physics::INVALID_BODY;
            e.flagB = false;
            e.mode = body.keyframed ? 0 : 1; // mode 1 = dynamic (only mode whose payload is written)
            if (e.flagA && e.mode == 1) {
                core::math::Vector3 pos, lin, ang;
                core::math::Quaternion rot;
                phys.getBodyTransform(body.bodyId, pos, rot);
                lin = phys.getBodyLinearVelocity(body.bodyId);
                ang = phys.getBodyAngularVelocity(body.bodyId);
                // m -> cm (position, linear velocity); angular velocity stays rad/s.
                e.position = core::math::Vector3(pos.x * 100.f, pos.y * 100.f, pos.z * 100.f);
                e.rotation = rot;
                e.linvel = core::math::Vector3(lin.x * 100.f, lin.y * 100.f, lin.z * 100.f);
                e.angvel = ang;
            }
            s.elements.push_back(e);
        }

        if (prof.v3Layout) {
            // x64 desc+24 / desc+36: the unit's spawn position and rotation.
            s.spawn_pos = unit.getPosition();
            s.spawn_rot = unit.getRotation();
            if (tailValue) s.tail_value = tailValue(unit);
        } else if (tail) {
            s.scriptdata_tail = tail(unit);
        }
        return s;
    }

    static void applyBodies(GameObject& unit, const UnitSnapshot& snap) {
        auto& phys = physics::PhysicsWorld::instance();
        auto& bodies = unit.physicsBodies();
        for (size_t i = 0; i < snap.elements.size() && i < bodies.size(); ++i) {
            const auto& e = snap.elements[i];
            if (!(e.flagA && e.mode == 1)) continue;
            // cm -> m (position, linear velocity); angular velocity stays rad/s.
            core::math::Vector3 pos(e.position.x * 0.01f, e.position.y * 0.01f, e.position.z * 0.01f);
            phys.setBodyTransform(bodies[i].bodyId, pos, e.rotation);
            core::math::Vector3 lin(e.linvel.x * 0.01f, e.linvel.y * 0.01f, e.linvel.z * 0.01f);
            phys.setBodyVelocity(bodies[i].bodyId, lin, e.angvel);
        }

        for (size_t i = 0; i < snap.state_mask.size(); ++i)
            unit.componentState().setComponentEnabled(i, snap.state_mask[i]);
    }

    std::vector<GameObject*> snapshotUnits(const Scene& world) {
        std::vector<GameObject*> out;
        auto& registry = manager::UnitNetworkManager::instance();
        for (const auto& u : world.getUnits()) {
            if (!u || !GameObject::isLive(u.get())) continue;
            const auto& spec = diesel::DieselUnitMetadataRegistry::instance()->network(u->getName().raw_hash());
            if (registry.wireIdOf(u.get()) == registry.kInvalidUnitId && (!spec || spec->sync.empty() || spec->sync == "none")) continue;
            if (registry.hostRegister(u.get()) == registry.kInvalidUnitId) continue;
            out.push_back(u.get());
        }
        return out;
    }

    std::vector<UnitSnapshot> serializeSnapshot(const Scene& world, const WorldSyncProfile& prof,
                                               const TailSerializer& tail, const TailValueSerializer& tailValue) {
        std::vector<UnitSnapshot> out;
        for (GameObject* u : snapshotUnits(world))
            out.push_back(toSnapshot(*u, tail, prof, tailValue));
        return out;
    }

    bool applySnapshot(const Scene& world, const std::vector<UnitSnapshot>& snaps,
                       const WorldSyncProfile& prof, std::unordered_map<uint64_t, GameObject*>& keyMap,
                       const TailApplier& applyTail, const TailValueApplier& applyTailValue) {
        SnapshotApplyHooks hooks;
        // x64: world units whose type has network_sync != none are deleted BEFORE the
        // snapshot units are spawned (attached children / UnitsToDeleteOnLoad set: not modelled).
        hooks.purge = [&world] {
            std::vector<GameObject*> victims;
            for (const auto& u : world.getUnits()) {
                if (!u || !GameObject::isLive(u.get())) continue;
                const auto& spec = diesel::DieselUnitMetadataRegistry::instance()->network(u->getName().raw_hash());
                if (spec && unitSyncIsNetworked(spec->sync))
                    victims.push_back(u.get());
            }
            for (GameObject* u : victims) world.deleteUnit(u);
        };
        hooks.spawn = [&world, &prof, &keyMap](const UnitSnapshot& s) -> GameObject* {
            const auto [pos, rot] = snapshotSpawnTransform(s, prof);
            GameObject* u = world.spawnUnit(Idstring(s.name_id), pos, rot);
            if (!u) { std::cerr << "[World] applySnapshot: unresolved unit " << s.name_id << std::endl; return nullptr; }
            diesel::DieselUnitRegistry::instance()->setEditorId(u, s.unit_id);
            if (s.unit_id != 0) keyMap[s.unit_id] = u;
            return u;
        };
        hooks.postInit = [&prof, &applyTail, &applyTailValue](GameObject& u, const UnitSnapshot& s) {
            applyBodies(u, s);
            if (prof.v3Layout) {
                if (applyTailValue && s.tail_value) applyTailValue(u, *s.tail_value);
            } else if (applyTail && !s.scriptdata_tail.empty()) {
                applyTail(u, s.scriptdata_tail);
            }
        };
        return applySnapshotTransaction(snaps, hooks);
    }
}
