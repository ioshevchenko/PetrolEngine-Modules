#include "diesel/world/DieselCharacterMover.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_set>

using core::math::Vector3;

DieselCharacterMover::DieselCharacterMover() {
    m_controller.setMaxFloorAngleDegrees(effectiveFloorAngleDegrees());
    m_controller.setIgnoredBodies({});
    m_controller.setUphillCost(m_uphillCost);
    m_controller.setHighQuality(m_highQuality);
    m_controller.setStiff(m_stiff);
}

Vector3 DieselCharacterMover::upVector() const {
    auto& phys = physics::PhysicsWorld::instance();
    if (!phys.ready()) return {0.f, 0.f, 1.f};
    switch (phys.upAxis()) {
        case physics::UpAxis::X: return {1.f, 0.f, 0.f};
        case physics::UpAxis::Y: return {0.f, 1.f, 0.f};
        case physics::UpAxis::Z:
        default: return {0.f, 0.f, 1.f};
    }
}

void DieselCharacterMover::setPosition(const Vector3& p) {
    m_pos = p;
    m_controller.setPosition(p);
}

void DieselCharacterMover::setVelocity(const Vector3& v) {
    m_velocity = v;
    m_controller.setVelocity(v);
}

void DieselCharacterMover::setDamping(float d) { m_damping = d > 0.f ? d : 0.f; }
void DieselCharacterMover::setDampStanding(float d) { m_dampStanding = d > 0.f ? d : 0.f; }

void DieselCharacterMover::setUphillCost(float cost) {
    m_uphillCost = cost >= 0.f ? cost : 0.f;
    m_controller.setUphillCost(m_uphillCost);
}

void DieselCharacterMover::setHighQuality(bool highQuality) {
    if (m_highQuality == highQuality) return;
    m_highQuality = highQuality;
    m_controller.setHighQuality(highQuality);
}

void DieselCharacterMover::setStiff(bool stiff) {
    m_stiff = stiff;
    m_controller.setStiff(stiff);
}

void DieselCharacterMover::setDisablePenetrationCheck(bool disabled) {
    m_controller.setDepenetrationEnabled(!disabled);
}

bool DieselCharacterMover::penetrationCheckDisabled() const {
    return !m_controller.depenetrationEnabled();
}

void DieselCharacterMover::jump() {
    m_grounded = false;
    if (m_velocity.z < 0.f) m_velocity.z = 0.f;
    m_controller.setVelocity(m_velocity);
}

void DieselCharacterMover::resetSampling() {
    m_prevSample = m_pos;
    m_sampledVel = {0.f, 0.f, 0.f};
}

bool DieselCharacterMover::setSize(float radius, float height) {
    if (!(radius > 0.f) || !(height > 0.f)) return false;
    if (std::fabs(radius - m_radius) < 1e-4f && std::fabs(height - m_height) < 1e-4f)
        return true;
    const bool ok = m_controller.setSize(radius, height);
    if (ok) {
        m_radius = radius;
        m_height = height;
    }
    return ok;
}

void DieselCharacterMover::setMaxFloorAngle(float degrees) {
    m_maxFloorAngle = degrees;
    m_controller.setMaxFloorAngleDegrees(m_maxFloorAngle);
}

void DieselCharacterMover::setMaxHardFloorAngle(float degrees) {
    if (degrees < 0.f) {
        m_hasHardFloorAngle = false;
    } else {
        m_hasHardFloorAngle = true;
        m_maxHardFloorAngle = degrees;
    }
    m_controller.setMaxHardFloorAngleDegrees(
        m_hasHardFloorAngle ? m_maxHardFloorAngle : -1.f);
}

float DieselCharacterMover::effectiveFloorAngleDegrees() const {
    if (!m_hasHardFloorAngle) return m_maxFloorAngle;
    return std::min(m_maxFloorAngle, m_maxHardFloorAngle);
}

float DieselCharacterMover::walkableNormalZ() const {
    return std::cos(effectiveFloorAngleDegrees() * kDegToRad);
}

void DieselCharacterMover::setRestitution(float r) {
    m_restitutionSqrt = r > 0.f ? std::sqrt(r) : 0.f;
    m_controller.setRestitution(r > 0.f ? r : 0.f);
}

void DieselCharacterMover::setPushForce(float f) { m_pushForce = f > 0.f ? f : 0.f; }
void DieselCharacterMover::setMass(float m) { m_mass = m > 0.f ? m : 0.f; }

void DieselCharacterMover::setIgnoredBodies(std::vector<physics::BodyId> ids) {
    m_ignoredBodies = std::move(ids);
    m_controller.setIgnoredBodies(m_ignoredBodies);
}

void DieselCharacterMover::syncControllerConfiguration() {
    m_controller.setMaxFloorAngleDegrees(m_maxFloorAngle);
    m_controller.setMaxHardFloorAngleDegrees(
        m_hasHardFloorAngle ? m_maxHardFloorAngle : -1.f);
    m_controller.setIgnoredBodies(m_ignoredBodies);
    m_controller.setUphillCost(m_uphillCost);
    m_controller.setHighQuality(m_highQuality);
    m_controller.setStiff(m_stiff);
    m_controller.setRestitution(m_restitutionSqrt * m_restitutionSqrt);
}

void DieselCharacterMover::performMove(float dt, const Vector3* target) {
    auto& phys = physics::PhysicsWorld::instance();
    if (!phys.ready() || dt <= 0.f) return;

    const Vector3 up = upVector();

    // Velocity integration matches the previous CharacterMover contract:
    //   airborne: v = exp(-damping*dt) * v + gravity*dt
    //   grounded: v = (v - standingPull) * exp(-dampStanding*dt) + standingPull
    // Stiff movers keep their caller-supplied velocity (no damping/gravity integration).
    if (!m_stiff) {
        if (m_grounded && m_velocity.dot(up) < 0.f) {
            const float k = std::exp(-m_dampStanding * dt);
            m_velocity = (m_velocity - m_standingPull) * k + m_standingPull;
        } else {
            const float k = std::exp(-m_damping * dt);
            m_velocity = m_velocity * k + m_gravity * dt;
        }
    }

    // Horizontal movement is target-driven (Lua calls set_position each frame). The vertical
    // approach to the target follows only downward deltas: min(target.z - pos.z, 0). Upward target
    // motion contributes nothing; the grounded slope redistribution handles climbs and the
    // support/standing pull keeps contact. In the air the adapter owns the vertical ride
    // (jump/gravity/damping) and passes it through.
    Vector3 stepDesired{0.f, 0.f, 0.f};
    float targetDown = 0.f;
    if (target) {
        const float invDt = 1.f / dt;
        stepDesired.x = (target->x - m_pos.x) * invDt;
        stepDesired.y = (target->y - m_pos.y) * invDt;
        const float dz = target->z - m_pos.z;
        if (dz < 0.f) targetDown = dz * invDt;
    }
    stepDesired.z = m_velocity.z + targetDown;

    // CharacterController::step integrates horizontal/slope movement and keeps the requested
    // horizontal speed. The adapter already integrated gravity/damping above, so pass zero gravity
    // to avoid double-counting the vertical ride.
    const Vector3 oldPos = m_pos;
    m_controller.setPosition(m_pos);
    m_controller.setVelocity(stepDesired);
    m_controller.step(dt, stepDesired, {0.f, 0.f, 0.f});

    m_pos = m_controller.position();
    const Vector3 frameDelta = m_pos - oldPos;

    // Simple-solver wall response (restitution reflection / velocity projection). The
    // high-quality multi-plane sweep does not modify velocity or apply restitution; it only
    // reports the hit body.
    if (!m_highQuality) {
        const float walkableZ = walkableNormalZ();
        for (const auto& c : m_controller.contacts()) {
            const float upComponent = std::fabs(c.normal.dot(up));
            if (upComponent >= walkableZ) continue; // floor/ramp, not a wall
            if (m_lastBlocker == physics::INVALID_BODY && c.body != physics::INVALID_BODY)
                m_lastBlocker = c.body;
            if (!m_stiff) {
                const float vd = m_velocity.dot(c.normal);
                if (vd < 0.f) {
                    const float refl = -vd * m_restitutionSqrt;
                    m_velocity = m_velocity + c.normal * (refl - vd);
                }
            }
        }
    } else {
        const float walkableZ = walkableNormalZ();
        for (const auto& c : m_controller.contacts()) {
            if (std::fabs(c.normal.dot(up)) >= walkableZ) continue;
            if (m_lastBlocker == physics::INVALID_BODY && c.body != physics::INVALID_BODY) {
                m_lastBlocker = c.body;
                break;
            }
        }
    }

    m_grounded = m_controller.grounded();
    m_groundBody = m_grounded ? m_controller.groundBody() : physics::INVALID_BODY;
    if (m_grounded) {
        m_groundNormal = m_controller.groundNormal();
    } else {
        m_groundNormal = up;
    }
    m_surfaceVel = m_controller.surfaceVelocity();
    m_surfaceAngVel = m_controller.surfaceAngularVelocity();
    m_controller.setVelocity(m_velocity);

    // High-quality movers run a post-move push pass using the full frame displacement velocity.
    // Small frame displacements do not shove nearby bodies.
    m_pushContacts.clear();
    if (m_highQuality && dt > 0.f && frameDelta.dot(frameDelta) > 1.f) {
        pushBodies(oldPos, m_pos, dt, frameDelta * (1.f / dt));
    }
}

void DieselCharacterMover::fallbackUpdate(float dt) {
    if (!m_stiff) {
        if (m_grounded) {
            const float k = std::exp(-m_dampStanding * dt);
            m_velocity = (m_velocity - m_standingPull) * k + m_standingPull;
        } else {
            const float k = std::exp(-m_damping * dt);
            m_velocity = m_velocity * k + m_gravity * dt;
        }
        m_pos.z += m_velocity.z * dt;
    }
    m_controller.setPosition(m_pos);
    m_controller.setVelocity(m_velocity);

    if (m_pushForce > 0.f && m_mass > 0.f) { /* no physics world: nothing to push */ }

    m_sampledVel = (m_pos - m_prevSample) * (1.f / dt);
    m_prevSample = m_pos;

    if (m_grounded) {
        m_riseTime = 0.f;
    } else {
        if (m_wasGrounded) {
            m_riseOrigin = m_pos;
            m_riseTime = 0.f;
        }
        m_riseTime += dt;
    }
    m_wasGrounded = m_grounded;
}

void DieselCharacterMover::update(float dt) {
    if (dt <= 0.f) return;
    m_lastDt = dt;

    auto& phys = physics::PhysicsWorld::instance();
    if (!phys.ready()) {
        fallbackUpdate(dt);
        return;
    }

    if (!m_frameStepped) {
        if (m_hasTarget) {
            const Vector3 target = m_target;
            m_hasTarget = false;
            performMove(dt, &target);
        } else {
            performMove(dt, nullptr);
        }
    }
    m_frameStepped = false;

    m_sampledVel = (m_pos - m_prevSample) * (1.f / dt);
    m_prevSample = m_pos;

    if (m_grounded) {
        m_riseTime = 0.f;
    } else {
        if (m_wasGrounded) {
            m_riseOrigin = m_pos;
            m_riseTime = 0.f;
        }
        m_riseTime += dt;
    }
    m_wasGrounded = m_grounded;
}

Vector3 DieselCharacterMover::collideMove(const Vector3& target) {
    auto& phys = physics::PhysicsWorld::instance();
    if (!phys.ready()) {
        m_pos = target;
        m_controller.setPosition(target);
        return m_pos;
    }
    if (!(m_lastDt > 0.f)) m_lastDt = 1.f / 60.f;
    m_lastBlocker = physics::INVALID_BODY;
    performMove(m_lastDt, &target);
    m_frameStepped = true;
    m_hasTarget = false;
    return m_pos;
}

void DieselCharacterMover::moveTo(const Vector3& target, float dt) {
    if (dt <= 0.f) return;
    m_lastDt = dt;
    auto& phys = physics::PhysicsWorld::instance();
    if (!phys.ready()) {
        m_pos = target;
        m_controller.setPosition(target);
        return;
    }
    m_lastBlocker = physics::INVALID_BODY;
    performMove(dt, &target);
    m_frameStepped = true;
    m_hasTarget = false;
}

DieselCharacterMover::WarpPrediction DieselCharacterMover::findWarpPosition(
    int max_iter, float step_dt, float max_speed, float step_bias,
    const Vector3& target, float unitMoverZOffset) const {
    const float zOffset = unitMoverZOffset >= 0.f ? unitMoverZOffset : m_height * 0.5f;
    return runWarpPrediction(false, max_iter, step_dt, max_speed, step_bias, m_velocity,
                             target, zOffset);
}

DieselCharacterMover::WarpPrediction DieselCharacterMover::findWarpJumpPosition(
    int max_iter, float step_dt, float max_speed, const Vector3& jump_velocity,
    const Vector3& target, float unitMoverZOffset) const {
    const float zOffset = unitMoverZOffset >= 0.f ? unitMoverZOffset : m_height * 0.5f;
    return runWarpPrediction(true, max_iter, step_dt, max_speed, 0.f, jump_velocity, target,
                             zOffset);
}

DieselCharacterMover::WarpPrediction DieselCharacterMover::runWarpPrediction(
    bool jump, int maxIter, float stepDt, float maxSpeed, float stepBias,
    const Vector3& seedVelocity, const Vector3& target, float zOffsetIn) const {
    WarpPrediction result;
    result.position = m_pos;
    if (maxIter <= 0 || !(stepDt > 0.f)) return result;

    const float zOffset = zOffsetIn > 0.f ? zOffsetIn : 0.f;
    const Vector3 up{0.f, 0.f, 1.f};
    const float maxSpeedSafe = maxSpeed > 0.f ? maxSpeed : 0.f;

    // Work on a private copy. Every controller query below is read-only with respect to the
    // physics world, and pushBodies is deliberately not called.
    DieselCharacterMover scratch(*this);
    scratch.m_controller.setPosition(scratch.m_pos);
    scratch.m_controller.setVelocity(scratch.m_velocity);

    // The prediction handles the mover's capsule-centre frame internally, matching the target
    // frame expected by the engine routine. The scratch controller takes feet-origin positions.
    const Vector3 startCentre = scratch.m_pos + up * zOffset;
    const Vector3 targetCentre = target + up * zOffset;
    Vector3 pos = startCentre;
    Vector3 velocity = jump ? seedVelocity : scratch.m_velocity;
    bool standing = !jump && scratch.m_grounded;
    if (jump) {
        // Seeding a jump velocity leaves the support state immediately.
        scratch.m_grounded = false;
        scratch.m_velocity = velocity;
        scratch.m_controller.setVelocity(velocity);
    }

    const auto horizontalDistance = [](const Vector3& a, const Vector3& b) {
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        return std::sqrt(dx * dx + dy * dy);
    };
    const auto driftedFromLine = [&](const Vector3& p) {
        // Lateral drift is measured in the horizontal plane from the initial start->target line.
        const float lx = targetCentre.x - startCentre.x;
        const float ly = targetCentre.y - startCentre.y;
        const float lenSq = lx * lx + ly * ly;
        const float rx = p.x - startCentre.x;
        const float ry = p.y - startCentre.y;
        float lateralSq = 0.f;
        if (lenSq > 1e-4f) {
            const float cross = lx * ry - ly * rx;
            lateralSq = (cross * cross) / lenSq;
        } else {
            lateralSq = rx * rx + ry * ry;
        }
        return lateralSq > 900.f;
    };

    const float initialDist = horizontalDistance(scratch.m_pos, target);
    float prevDist = initialDist;
    int strikes = 0;
    bool found = false;
    Vector3 safePos = startCentre;

    for (int i = 0; i < maxIter; ++i) {
        // Same velocity integration as performMove: airborne gravity/damping or standing pull.
        if (!scratch.m_stiff) {
            if (standing && velocity.z < 0.f) {
                const float k = std::exp(-scratch.m_dampStanding * stepDt);
                velocity = (velocity - scratch.m_standingPull) * k + scratch.m_standingPull;
            } else {
                const float k = std::exp(-scratch.m_damping * stepDt);
                velocity = velocity * k + scratch.m_gravity * stepDt;
            }
        }

        const Vector3 feet = pos - up * zOffset;
        const float dx = target.x - feet.x;
        const float dy = target.y - feet.y;
        const float hDist = std::sqrt(dx * dx + dy * dy);
        const float moveDist = std::min(stepDt * maxSpeedSafe, hDist);
        Vector3 desired{0.f, 0.f, 0.f};
        if (hDist > 1e-4f && moveDist > 0.f) {
            const float scale = (moveDist / hDist) / stepDt;
            desired.x = dx * scale;
            desired.y = dy * scale;
        }
        // The walking prediction follows only downward target deltas; upward steps are handled by
        // the controller's slope/stair sweep instead of teleporting vertically.
        const float targetDown = jump ? 0.f : std::min(target.z - feet.z, 0.f);
        desired.z = velocity.z + targetDown / stepDt;

        scratch.m_controller.setPosition(feet);
        scratch.m_controller.setVelocity(desired);
        scratch.m_controller.step(stepDt, desired, Vector3{0.f, 0.f, 0.f});

        const Vector3 newFeet = scratch.m_controller.position();
        const bool supported = scratch.m_controller.grounded();
        pos = newFeet + up * zOffset;
        standing = supported;
        scratch.m_velocity = velocity;
        scratch.m_grounded = supported;
        if (!jump && supported) pos.z += stepBias;
        scratch.m_pos = pos - up * zOffset;

        const float dist = horizontalDistance(scratch.m_pos, target);
        if (jump) {
            if (driftedFromLine(pos)) {
                pos = safePos;
                scratch.m_pos = pos - up * zOffset;
                break;
            }
            safePos = pos;
            if (standing && velocity.z < 0.f) {
                found = true;
                break;
            }
        } else {
            if (dist <= 5.f) {
                found = true;
                break;
            }
            const float improvement = prevDist - dist;
            if (improvement < 2.f) {
                if (++strikes >= 5) break;
            } else {
                strikes = 0;
            }
            prevDist = dist;
            if (driftedFromLine(pos)) {
                pos = safePos;
                scratch.m_pos = pos - up * zOffset;
                break;
            }
            safePos = pos;
        }
    }

    // Convert the capsule-centre prediction back to Unit/feet coordinates.
    Vector3 finalFeet = pos - up * zOffset;

    // Final support/collision validation sweep: settle the candidate against the support surface
    // using the same scratch controller. This also removes accumulated step_bias from the result.
    auto& phys = physics::PhysicsWorld::instance();
    bool supportedFinal = true;
    if (phys.ready()) {
        scratch.m_controller.setPosition(finalFeet);
        scratch.m_controller.setVelocity(Vector3{0.f, 0.f, 0.f});
        supportedFinal = scratch.m_controller.stickToFloor();
        finalFeet = scratch.m_controller.position();
    }

    result.found = found && supportedFinal && (finalFeet.z - target.z >= -30.f);
    result.position = finalFeet;
    return result;
}

void DieselCharacterMover::pushBodies(const Vector3& oldPos, const Vector3& newPos,
                                      float dt, const Vector3& pushVelocity) {
    (void)dt;
    m_pushContacts.clear();
    auto& phys = physics::PhysicsWorld::instance();
    if (!phys.ready()) return;
    if (!(m_pushForce > 0.f) || !(m_mass > 0.f)) return;

    constexpr uint32_t kMovingMask = 1u << 1;
    const Vector3 up = upVector();
    const float halfH = m_height * 0.5f;
    const Vector3 centre = m_pos + up * halfH;
    const float a = m_mass * m_pushForce;
    if (!(a > 0.f)) return;

    std::unordered_set<physics::BodyId> pushed;
    for (const auto& c : phys.overlapCapsule(centre, m_radius, halfH, kMovingMask,
                                             &m_ignoredBodies)) {
        if (c.body == physics::INVALID_BODY) continue;
        // A body can report multiple overlap contacts in one pass; push it only once.
        if (!pushed.insert(c.body).second) continue;
        if (!phys.bodyTakesMoverForce(c.body)) continue;

        Vector3 bodyPos;
        core::math::Quaternion bodyRot;
        phys.getBodyTransform(c.body, bodyPos, bodyRot);
        const Vector3 contactPoint = (bodyPos + newPos) * 0.5f;
        const Vector3 d = contactPoint - oldPos;
        const float horizontalLen = std::sqrt(d.x * d.x + d.y * d.y);
        const Vector3 dir = horizontalLen >= 1e-4f
                                ? Vector3(d.x / horizontalLen, d.y / horizontalLen, 0.f)
                                : Vector3(0.f, 0.f, 0.f);

        const bool dynamic = phys.getBodyMotionType(c.body) == physics::MotionType::Dynamic;
        const float mb = phys.getBodyMass(c.body);
        if (dynamic && mb > 0.f) {
            const float reduced = (2.f * a * mb) / (mb + a);
            phys.addBodyImpulse(c.body, pushVelocity * reduced);
            const float kickVelocity = phys.bodyMoverKickVelocity(c.body);
            if (kickVelocity > 0.f)
                phys.addBodyImpulse(c.body, dir * (kickVelocity * reduced));
        }

        physics::MoverContactEvent event;
        event.body = c.body;
        event.ownerToken = m_ownerToken;
        event.position = contactPoint;
        event.normal = dir;
        event.bodyVelocity = phys.getBodyLinearVelocity(c.body);
        event.moverVelocity = pushVelocity;
        event.collisionVelocity = dir * event.bodyVelocity.length();
        m_pushContacts.push_back(event);
        phys.recordMoverContact(event);
    }
}
