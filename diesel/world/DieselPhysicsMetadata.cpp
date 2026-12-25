#include "DieselPhysicsMetadata.hpp"

#include <algorithm>

#include "physics/PhysicsWorld.hpp"
#include "world/GameObject.hpp"
#include "world/PhysicsMetadata.hpp"
#include "world/RayCastService.hpp"
#include "world/SceneAsset.hpp"

namespace diesel {
    namespace {
        void applyColliderHook(void* context, const GameObject& unit, uint32_t bodyId,
                               const core::SceneAssetCollider& collider) {
            static_cast<DieselPhysicsMetadata*>(context)->applyCollider(unit, bodyId, collider);
        }

        bool bodyCollidesWithMoverHook(void* context, const GameObject& unit,
                                       uint32_t bodyId) {
            return static_cast<DieselPhysicsMetadata*>(context)->collidesWithMover(unit, bodyId);
        }

        bool bodyAnswersRayTypeHook(void* context, const GameObject& unit, uint32_t bodyId,
                                    uint64_t rayType) {
            return static_cast<DieselPhysicsMetadata*>(context)->answersRayType(unit, bodyId,
                                                                                 rayType);
        }

        bool bodyDrivesAttachNodeHook(void* context, const GameObject& unit, uint32_t bodyId) {
            return static_cast<DieselPhysicsMetadata*>(context)->drivesAttachNode(unit, bodyId);
        }

        void addConstraintHook(void* context, const GameObject& unit,
                               const core::SceneAssetConstraint& constraint) {
            static_cast<DieselPhysicsMetadata*>(context)->addConstraint(unit, constraint);
        }

        bool enableConstraintHook(void* context, GameObject& unit, uint64_t nameHash,
                                  uint32_t& runtimeId) {
            auto* self = static_cast<DieselPhysicsMetadata*>(context);
            auto* c = self->findConstraint(unit, nameHash);
            if (!c) return false;
            auto& phys = physics::PhysicsWorld::instance();
            if (!phys.ready()) return false;
            // An unresolved/@world body reference is a null physics actor, i.e. the constraint
            // is attached to the world on that side. Reject only when both sides are world and
            // require at least one actually simulated (dynamic) actor, as the original does
            // before creating the joint.
            const bool hasA = c->bodyA != physics::INVALID_BODY;
            const bool hasB = c->bodyB != physics::INVALID_BODY;
            if (!hasA && !hasB) return false;
            const bool dynamicA = hasA &&
                phys.getBodyMotionType(c->bodyA) == physics::MotionType::Dynamic;
            const bool dynamicB = hasB &&
                phys.getBodyMotionType(c->bodyB) == physics::MotionType::Dynamic;
            if (!dynamicA && !dynamicB) return false;
            if (runtimeId != physics::INVALID_CONSTRAINT) {
                phys.setConstraintEnabled(runtimeId, true);
                return true;
            }

            // Build the joint from the bodies' CURRENT frames. switch_to_ragdoll runs inside the
            // animation key callback after the new pose was applied to the bones, while the
            // disabled ragdoll bodies still sit on last frame's pre-sync transform; without this
            // refresh Jolt would compute local anchors from stale body transforms against pivot
            // axes taken from the new bones, and the first step would snap every limb back to the
            // previous animation frame. Only bodies that follow animation (keyframed, ragdoll
            // parts, or just marked for a pose sync) are refreshed — a freely simulated prop body
            // already sits at its real simulated transform.
            const auto syncForJoint = [&](uint32_t bodyId) {
                auto* pb = unit.physicsBodyById(bodyId);
                if (!pb) return;
                if (pb->keyframed || pb->needsPoseSync || self->drivesAttachNode(unit, bodyId))
                    unit.syncBodyToAttachNode(*pb);
            };
            if (hasA) syncForJoint(c->bodyA);
            if (hasB) syncForJoint(c->bodyB);

            const auto axisFor = [&](uint64_t nodeHash, uint8_t kind) {
                const SceneNode* node = nodeHash ? unit.getObject(core::Idstring(nodeHash)) : nullptr;
                const core::math::Quaternion rot = node ? node->getRotation() : unit.getRotation();
                const core::math::Vector3 local(kind == 0 ? 1.f : 0.f,
                                                kind == 1 ? 1.f : 0.f,
                                                kind == 2 ? 1.f : 0.f);
                return rot.rotate(local);
            };
            const SceneNode* pivotNode =
                c->pivotNodeHash ? unit.getObject(core::Idstring(c->pivotNodeHash)) : nullptr;
            const core::math::Vector3 pivot =
                pivotNode ? pivotNode->getPosition() : unit.getPosition();
            constexpr float kDegToRad = 3.14159265358979323846f / 180.f;

            uint32_t id = physics::INVALID_CONSTRAINT;
            // Same type dispatch as the original: the four hashed type names are ragdoll,
            // limited_hinge (revolute), ball_and_socket (spherical cone) and fixed (fixed joint).
            if (c->type == "limited_hinge") {
                const core::math::Vector3 hingeAxis =
                    axisFor(c->twistAxisNodeHash, c->twistAxisKind);
                const core::math::Vector3 normalAxis =
                    axisFor(c->planeAxisNodeHash, c->planeAxisKind);
                id = phys.createHingeConstraint(c->bodyA, c->bodyB, pivot, hingeAxis, normalAxis,
                                                c->minAngle * kDegToRad, c->maxAngle * kDegToRad,
                                                c->springConstant, c->damping);
            } else if (c->type == "ball_and_socket") {
                const core::math::Vector3 twistAxis =
                    axisFor(c->twistAxisNodeHash, c->twistAxisKind);
                const core::math::Vector3 planeAxis =
                    axisFor(c->planeAxisNodeHash, c->planeAxisKind);
                // PhysX PxSphericalJoint: swing cone limit only, twist free. Jolt's swing-twist
                // with +/-180 deg twist is the same DOF set.
                id = phys.createSwingTwistConstraint(c->bodyA, c->bodyB, pivot, twistAxis,
                                                     planeAxis, c->coneY * kDegToRad,
                                                     c->coneZ * kDegToRad, -180.f * kDegToRad,
                                                     180.f * kDegToRad);
            } else if (c->type == "ragdoll") {
                const core::math::Vector3 twistAxis =
                    axisFor(c->twistAxisNodeHash, c->twistAxisKind);
                const core::math::Vector3 planeAxis =
                    axisFor(c->planeAxisNodeHash, c->planeAxisKind);
                id = phys.createSwingTwistConstraint(c->bodyA, c->bodyB, pivot, twistAxis,
                                                     planeAxis, c->coneY * kDegToRad,
                                                     c->coneZ * kDegToRad,
                                                     c->twistMin * kDegToRad,
                                                     c->twistMax * kDegToRad);
            } else if (c->type == "fixed") {
                id = phys.createFixedConstraint(c->bodyA, c->bodyB, pivot);
            } else {
                // static / powered_ragdoll are legacy tags absent from the original's dispatch
                // (it falls through and returns null); do not invent a joint for them.
                return false;
            }
            if (id == physics::INVALID_CONSTRAINT) return false;
            runtimeId = id;
            return true;
        }

        void forgetConstraintHook(void* context, const GameObject& unit, uint64_t nameHash) {
            static_cast<DieselPhysicsMetadata*>(context)->forgetConstraint(unit, nameHash);
        }

        void clearUnitHook(void* context, const GameObject& unit) {
            static_cast<DieselPhysicsMetadata*>(context)->clearUnit(unit);
        }
    }

    void DieselPhysicsMetadata::installHooks() {
        world::PhysicsMetadataHooks hooks;
        hooks.applyCollider = &applyColliderHook;
        hooks.bodyCollidesWithMover = &bodyCollidesWithMoverHook;
        hooks.bodyAnswersRayType = &bodyAnswersRayTypeHook;
        hooks.bodyDrivesAttachNode = &bodyDrivesAttachNodeHook;
        hooks.addConstraint = &addConstraintHook;
        hooks.enableConstraint = &enableConstraintHook;
        hooks.forgetConstraint = &forgetConstraintHook;
        hooks.clearUnit = &clearUnitHook;
        world::physicsMetadata().install(hooks, this);
    }

    void DieselPhysicsMetadata::uninstallHooks() {
        world::physicsMetadata().uninstall(this);
    }

    DieselPhysicsBodyMetadata& DieselPhysicsMetadata::applyCollider(
            const GameObject& unit, uint32_t bodyId,
            const core::SceneAssetCollider& collider) {
        auto& m = ensureBody(unit, bodyId);
        m = DieselPhysicsBodyMetadata{};
        m.collisionClass = collider.collisionClass;
        m.collidesWithMover = collider.collidesWithMover;
        m.rayTypes = collider.rayTypes;
        m.removedRayTypes = collider.removedRayTypes;
        m.sweep = collider.sweep;
        m.twoSided = collider.twoSided;
        m.collidesWithWheels = collider.collidesWithWheels;
        m.getStandingWeight = collider.getStandingWeight;
        m.minorBody = collider.minorBody;
        m.findable = collider.findable;
        m.editable = collider.editable;
        m.collidesWithCloth = collider.collidesWithCloth;
        m.hardware = collider.hardware;
        m.synchronized = collider.synchronized;
        m.collisionGroup = collider.collisionGroup;
        m.collidesWithMask = collider.collidesWithMask;
        m.collisionScriptFilter = collider.collisionScriptFilter;
        m.collisionScriptFilterSpeed = collider.collisionScriptFilterSpeed;
        m.windCoefficient = collider.windCoefficient;
        m.waterDensity = collider.waterDensity;
        m.collisionScriptQuietTime = collider.collisionScriptQuietTime;
        return m;
    }

    DieselPhysicsBodyMetadata& DieselPhysicsMetadata::ensureBody(const GameObject& unit,
                                                                 uint32_t bodyId) {
        return m_bodies[{&unit, bodyId}];
    }

    DieselPhysicsBodyMetadata* DieselPhysicsMetadata::findBody(const GameObject& unit,
                                                               uint32_t bodyId) {
        const auto it = m_bodies.find({&unit, bodyId});
        return it == m_bodies.end() ? nullptr : &it->second;
    }

    const DieselPhysicsBodyMetadata* DieselPhysicsMetadata::findBody(const GameObject& unit,
                                                                     uint32_t bodyId) const {
        const auto it = m_bodies.find({&unit, bodyId});
        return it == m_bodies.end() ? nullptr : &it->second;
    }

    bool DieselPhysicsMetadata::collidesWithMover(const GameObject& unit,
                                                  uint32_t bodyId) const {
        const auto* meta = findBody(unit, bodyId);
        return meta ? meta->collidesWithMover : true;
    }

    bool DieselPhysicsMetadata::answersRayType(const GameObject& unit, uint32_t bodyId,
                                               uint64_t rayType) const {
        const auto* meta = findBody(unit, bodyId);
        if (meta) return world::bodyAnswersRayType(meta->rayTypes, meta->removedRayTypes, rayType);
        static const uint64_t kBody = core::math::Hash64::hashString("body", 0);
        return rayType == kBody;
    }

    bool DieselPhysicsMetadata::drivesAttachNode(const GameObject& unit,
                                                 uint32_t bodyId) const {
        const auto* meta = findBody(unit, bodyId);
        return meta && meta->collisionClass == "ragdoll";
    }

    void DieselPhysicsMetadata::addConstraint(const GameObject& unit,
                                              const core::SceneAssetConstraint& desc) {
        DieselPhysicsConstraintMetadata m;
        m.name = desc.name.s();
        m.type = desc.type;
        if (!desc.bodyA.empty())
            m.bodyA = unit.bodyIdByName(core::Idstring(desc.bodyA).raw_hash());
        if (!desc.bodyB.empty())
            m.bodyB = unit.bodyIdByName(core::Idstring(desc.bodyB).raw_hash());
        m.pivotNodeHash = desc.pivotNode.raw_hash();
        m.twistAxisNodeHash = desc.twistAxisNode.raw_hash();
        m.twistAxisKind = desc.twistAxisKind;
        m.planeAxisNodeHash = desc.planeAxisNode.raw_hash();
        m.planeAxisKind = desc.planeAxisKind;
        m.twistMin = desc.twistMin;
        m.twistMax = desc.twistMax;
        m.coneY = desc.coneY;
        m.coneZ = desc.coneZ;
        m.minAngle = desc.minAngle;
        m.maxAngle = desc.maxAngle;
        m.minRestitution = desc.minRestitution;
        m.maxRestitution = desc.maxRestitution;
        m.damping = desc.damping;
        m.springConstant = desc.springConstant;
        m.twistFreedom = desc.twistFreedom;
        m.coneFreedom = desc.coneFreedom;
        m.projection = desc.projection;
        m.enabled = desc.enabled;
        m_constraints[{&unit, desc.name.raw_hash()}] = std::move(m);
    }

    DieselPhysicsConstraintMetadata* DieselPhysicsMetadata::findConstraint(
            const GameObject& unit, uint64_t nameHash) {
        const auto it = m_constraints.find({&unit, nameHash});
        return it == m_constraints.end() ? nullptr : &it->second;
    }

    const DieselPhysicsConstraintMetadata* DieselPhysicsMetadata::findConstraint(
            const GameObject& unit, uint64_t nameHash) const {
        const auto it = m_constraints.find({&unit, nameHash});
        return it == m_constraints.end() ? nullptr : &it->second;
    }

    void DieselPhysicsMetadata::forgetConstraint(const GameObject& unit, uint64_t nameHash) {
        m_constraints.erase({&unit, nameHash});
    }

    void DieselPhysicsMetadata::clearUnit(const GameObject& unit) {
        for (auto it = m_bodies.begin(); it != m_bodies.end();) {
            if (it->first.first == &unit) it = m_bodies.erase(it);
            else ++it;
        }
        for (auto it = m_constraints.begin(); it != m_constraints.end();) {
            if (it->first.first == &unit) it = m_constraints.erase(it);
            else ++it;
        }
    }
}
