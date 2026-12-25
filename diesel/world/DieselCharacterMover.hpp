#ifndef PETROLENGINE_DIESELCHARACTERMOVER_HPP
#define PETROLENGINE_DIESELCHARACTERMOVER_HPP

#include <cmath>
#include <vector>

#include "core/Math/Quaternion.hpp"
#include "core/Math/Vector3.hpp"
#include "physics/CharacterController.hpp"
#include "physics/PhysicsOptions.hpp"
#include "physics/PhysicsWorld.hpp"

// Diesel/PD2 character mover adapter. Keeps the observable unit:mover() contract (verbatim
// set_velocity, jump, damping, sampled velocity, rise bookkeeping, restitution, push force and
// hard floor angle) on top of the neutral physics::CharacterController.
class DieselCharacterMover {
public:
    DieselCharacterMover();

    void setPosition(const core::math::Vector3& p);
    [[nodiscard]] float height() const { return m_height; }
    [[nodiscard]] const core::math::Vector3& position() const { return m_pos; }

    // Verbatim copy of all three components, matching unit:mover():set_velocity.
    void setVelocity(const core::math::Vector3& v);
    [[nodiscard]] const core::math::Vector3& velocity() const { return m_velocity; }

    void setDamping(float d);
    void setDampStanding(float d);
    [[nodiscard]] float damping() const { return m_damping; }
    [[nodiscard]] float dampStanding() const { return m_dampStanding; }

    void setGravity(const core::math::Vector3& g) { m_gravity = g; }
    [[nodiscard]] const core::math::Vector3& gravity() const { return m_gravity; }

    // Clears grounded and cancels downward velocity; no upward impulse.
    void jump();

    // Frame delta hint used by collideMove() when the engine already knows this frame's dt.
    void setFrameDelta(float dt) { if (dt > 0.f) m_lastDt = dt; }

    [[nodiscard]] const core::math::Vector3& sampledVelocity() const { return m_sampledVel; }
    void resetSampling();

    [[nodiscard]] bool standing() const { return m_grounded; }
    [[nodiscard]] physics::BodyId standingBody() const { return m_groundBody; }
    [[nodiscard]] const core::math::Vector3& standingNormal() const { return m_groundNormal; }
    [[nodiscard]] const core::math::Vector3& surfaceVelocity() const { return m_surfaceVel; }
    [[nodiscard]] const core::math::Vector3& surfaceAngularVelocity() const {
        return m_surfaceAngVel;
    }

    [[nodiscard]] const core::math::Vector3& riseOrigin() const { return m_riseOrigin; }
    [[nodiscard]] float riseTime() const { return m_riseTime; }

    bool setSize(float radius, float height);
    [[nodiscard]] float radius() const { return m_radius; }

    void setMaxFloorAngle(float degrees);
    void setMaxHardFloorAngle(float degrees);
    [[nodiscard]] float walkableNormalZ() const;
    [[nodiscard]] float maxFloorNormalZ() const { return std::cos(m_maxFloorAngle * kDegToRad); }
    [[nodiscard]] float effectiveFloorAngleDegrees() const;

    void setUphillCost(float cost);
    [[nodiscard]] float uphillCost() const { return m_uphillCost; }
    void setHighQuality(bool highQuality);
    [[nodiscard]] bool highQuality() const { return m_highQuality; }

    // Stiff movers keep their caller-supplied velocity: gravity/damping integration and
    // fallback z integration are skipped while collision/target movement stays active.
    void setStiff(bool stiff);
    [[nodiscard]] bool stiff() const { return m_stiff; }

    void setOrientation(const core::math::Quaternion& orientation) {
        m_controller.setOrientation(orientation);
    }
    [[nodiscard]] const core::math::Quaternion& orientation() const {
        return m_controller.orientation();
    }

    // Disables the controller's overlap depenetration pass; maps to
    // CharacterController::setDepenetrationEnabled(!disabled). Defaults to false, i.e. the
    // penetration check is enabled by default.
    void setDisablePenetrationCheck(bool disabled);
    [[nodiscard]] bool penetrationCheckDisabled() const;

    void setRestitution(float r);
    [[nodiscard]] float restitution() const { return m_restitutionSqrt * m_restitutionSqrt; }

    void setPushForce(float f);
    [[nodiscard]] float pushForce() const { return m_pushForce; }
    void setMass(float m);
    [[nodiscard]] float mass() const { return m_mass; }

    void setIgnoredBodies(std::vector<physics::BodyId> ids);
    [[nodiscard]] const std::vector<physics::BodyId>& ignoredBodies() const { return m_ignoredBodies; }

    // Owning-unit identifier attached to recorded mover contact events.
    void setOwnerToken(uint64_t token) { m_ownerToken = token; }
    [[nodiscard]] uint64_t ownerToken() const { return m_ownerToken; }
    // Contacts recorded by the most recent push pass (cleared when a new frame starts).
    [[nodiscard]] const std::vector<physics::MoverContactEvent>& pushContacts() const {
        return m_pushContacts;
    }

    [[nodiscard]] physics::BodyId lastBlocker() const { return m_lastBlocker; }

    // Advance one frame. With no active PhysicsWorld this falls back to the pure kinematic
    // integration used by unit tests (gravity/damping/sampling only).
    void update(float dt);

    // Set a desired absolute position for this frame and resolve it immediately through the
    // CharacterController (keeps Lua position reads consistent between set_position and end of
    // frame). Returns the resolved position.
    core::math::Vector3 collideMove(const core::math::Vector3& target);

    // Move toward an absolute target over dt, resolving horizontal and vertical motion through
    // one controller step so stairs and slopes do not tear between axes.
    void moveTo(const core::math::Vector3& target, float dt);

    // Result of a read-only warp prediction: the candidate is in Unit/feet coordinates, the same
    // frame as position() and the caller's target.
    struct WarpPrediction {
        bool found = false;
        core::math::Vector3 position{};
    };

    // Read-only ballistic/collision simulations used by the unit warp UI. Both copy this mover and
    // its controller, so the live mover, unit and physics bodies are never modified. `target` is
    // in Unit/feet coordinates; `unitMoverZOffset` is the active mover offset above the feet
    // (negative selects height * 0.5). Predictions convert into that capsule-centre frame for the
    // simulation and subtract it from the final placement, returning feet coordinates again.
    [[nodiscard]] WarpPrediction findWarpPosition(
        int max_iter, float step_dt, float max_speed, float step_bias,
        const core::math::Vector3& target, float unitMoverZOffset = -1.f) const;
    [[nodiscard]] WarpPrediction findWarpJumpPosition(
        int max_iter, float step_dt, float max_speed, const core::math::Vector3& jump_velocity,
        const core::math::Vector3& target, float unitMoverZOffset = -1.f) const;

    [[nodiscard]] physics::CharacterController& controller() { return m_controller; }
    [[nodiscard]] const physics::CharacterController& controller() const { return m_controller; }

private:
    static constexpr float kDegToRad = 3.14159265358979323846f / 180.f;

    core::math::Vector3 upVector() const;
    WarpPrediction runWarpPrediction(bool jump, int maxIter, float stepDt, float maxSpeed,
                                     float stepBias,
                                     const core::math::Vector3& seedVelocity,
                                     const core::math::Vector3& target, float zOffset) const;
    void performMove(float dt, const core::math::Vector3* target);
    void fallbackUpdate(float dt);
    void pushBodies(const core::math::Vector3& oldPos, const core::math::Vector3& newPos,
                    float dt, const core::math::Vector3& pushVelocity);
    void syncControllerConfiguration();

    physics::CharacterController m_controller;

    core::math::Vector3 m_pos{0.f, 0.f, 0.f};
    core::math::Vector3 m_velocity{0.f, 0.f, 0.f};
    core::math::Vector3 m_prevSample{0.f, 0.f, 0.f};
    core::math::Vector3 m_sampledVel{0.f, 0.f, 0.f};
    core::math::Vector3 m_gravity{0.f, 0.f, -982.f};
    core::math::Vector3 m_standingPull{0.f, 0.f, -100.f};
    core::math::Vector3 m_groundNormal{0.f, 0.f, 1.f};
    core::math::Vector3 m_surfaceVel{0.f, 0.f, 0.f};
    core::math::Vector3 m_surfaceAngVel{0.f, 0.f, 0.f};
    core::math::Vector3 m_riseOrigin{0.f, 0.f, 0.f};
    core::math::Vector3 m_target{0.f, 0.f, 0.f};

    float m_radius = 30.f;
    float m_height = 165.f;
    float m_maxFloorAngle = 70.f;
    float m_maxHardFloorAngle = -1.f;
    bool  m_hasHardFloorAngle = false;
    float m_restitutionSqrt = 0.f;
    float m_pushForce = 0.f;
    float m_mass = 0.f;
    float m_damping = 0.f;
    float m_dampStanding = 15.f;
    float m_uphillCost = 0.2f;
    bool  m_highQuality = false;
    bool  m_stiff = false;
    float m_riseTime = 0.f;
    float m_lastDt = 1.f / 60.f;
    bool  m_grounded = false;
    bool  m_wasGrounded = false;
    bool  m_hasTarget = false;
    bool  m_frameStepped = false;
    physics::BodyId m_groundBody = physics::INVALID_BODY;
    physics::BodyId m_lastBlocker = physics::INVALID_BODY;
    uint64_t m_ownerToken = 0;
    std::vector<physics::BodyId> m_ignoredBodies;
    std::vector<physics::MoverContactEvent> m_pushContacts;
};

#endif
