#ifndef PETROLENGINE_DIESEL_PHYSICSMETADATA_HPP
#define PETROLENGINE_DIESEL_PHYSICSMETADATA_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/AutoCreatedSingleton.hpp"
#include "core/Idstring.hpp"

class GameObject;

namespace core {
    struct SceneAssetCollider;
    struct SceneAssetConstraint;
}

namespace diesel {

// Per-body metadata parsed from Diesel body/template declarations. Core GameObject keeps
// only the neutral runtime body record (id/name/attach node/offsets/motion state); these
// format-side properties live here, keyed by owning unit + body id, and are exposed to
// core through world::PhysicsMetadataRegistry hooks.
struct DieselPhysicsBodyMetadata {
    std::string collisionClass;
    bool collidesWithMover = true;
    std::vector<uint64_t> rayTypes;
    std::vector<uint64_t> removedRayTypes;
    bool sweep = false;
    bool twoSided = false;
    bool collidesWithWheels = true;
    bool getStandingWeight = false;
    bool minorBody = false;
    bool findable = false;
    bool editable = false;
    bool collidesWithCloth = false;
    bool hardware = false;
    bool synchronized = true;
    int32_t collisionGroup = -1;
    uint32_t collidesWithMask = 0xFFFFFFFFu;
    int collisionScriptFilter = -1;
    float collisionScriptFilterSpeed = -1.f;
    float windCoefficient = 0.f;
    float waterDensity = 0.f;
    uint64_t collisionScriptTag = 0;
    float collisionScriptQuietTime = 0.f;
    float lastCollisionCallback = -1.e9f;
};

// Per-constraint metadata parsed from Diesel constraint declarations (type names, body
// references, pivot/axis node refs and limit/spring/damping/freedom/projection params).
struct DieselPhysicsConstraintMetadata {
    std::string name;
    std::string type;
    uint32_t bodyA = 0xFFFFFFFFu;
    uint32_t bodyB = 0xFFFFFFFFu;
    uint64_t pivotNodeHash = 0;
    uint64_t twistAxisNodeHash = 0;
    uint8_t twistAxisKind = 1;
    uint64_t planeAxisNodeHash = 0;
    uint8_t planeAxisKind = 0;
    float twistMin = -180.f, twistMax = 180.f;
    float coneY = 0.f, coneZ = 0.f;
    float minAngle = -180.f, maxAngle = 180.f;
    float minRestitution = 0.f, maxRestitution = 0.f;
    float damping = 0.f, springConstant = 0.f;
    float twistFreedom = 0.f, coneFreedom = 0.f;
    float projection = 0.f;
    bool enabled = false;
};

class DieselPhysicsMetadata : public core::AutoCreatedSingleton<DieselPhysicsMetadata> {
public:
    DieselPhysicsMetadata() = default;

    // Install the neutral core hooks (idempotent). Called by registerDieselEngineProviders
    // and by test fixtures that construct body metadata directly.
    void installHooks();
    void uninstallHooks();

    // --- Body metadata ----------------------------------------------------------------
    DieselPhysicsBodyMetadata& applyCollider(const GameObject& unit, uint32_t bodyId,
                                             const core::SceneAssetCollider& collider);
    DieselPhysicsBodyMetadata& ensureBody(const GameObject& unit, uint32_t bodyId);
    DieselPhysicsBodyMetadata* findBody(const GameObject& unit, uint32_t bodyId);
    const DieselPhysicsBodyMetadata* findBody(const GameObject& unit,
                                              uint32_t bodyId) const;
    bool collidesWithMover(const GameObject& unit, uint32_t bodyId) const;
    bool answersRayType(const GameObject& unit, uint32_t bodyId, uint64_t rayType) const;
    bool drivesAttachNode(const GameObject& unit, uint32_t bodyId) const;

    // --- Constraint metadata ----------------------------------------------------------
    void addConstraint(const GameObject& unit, const core::SceneAssetConstraint& desc);
    DieselPhysicsConstraintMetadata* findConstraint(const GameObject& unit, uint64_t nameHash);
    const DieselPhysicsConstraintMetadata* findConstraint(const GameObject& unit,
                                                          uint64_t nameHash) const;
    void forgetConstraint(const GameObject& unit, uint64_t nameHash);

    // Release all metadata keyed by `unit` (deletion/destruction).
    void clearUnit(const GameObject& unit);

private:
    struct UnitHash {
        std::size_t operator()(const GameObject* unit) const noexcept {
            return std::hash<const void*>{}(unit);
        }
    };
    using BodyKey = std::pair<const GameObject*, uint32_t>;
    struct BodyKeyHash {
        std::size_t operator()(const BodyKey& key) const noexcept {
            return UnitHash{}(key.first) ^ (static_cast<std::size_t>(key.second) << 1);
        }
    };
    using ConstraintKey = std::pair<const GameObject*, uint64_t>;
    struct ConstraintKeyHash {
        std::size_t operator()(const ConstraintKey& key) const noexcept {
            return UnitHash{}(key.first) ^ static_cast<std::size_t>(key.second);
        }
    };

    std::unordered_map<BodyKey, DieselPhysicsBodyMetadata, BodyKeyHash> m_bodies;
    std::unordered_map<ConstraintKey, DieselPhysicsConstraintMetadata, ConstraintKeyHash>
        m_constraints;
};

inline DieselPhysicsMetadata& physicsMetadata() {
    return *DieselPhysicsMetadata::instance();
}

} // namespace diesel

#endif
