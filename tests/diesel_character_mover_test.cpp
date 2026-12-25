// DieselCharacterMover contract tests: fallback (no PhysicsWorld) velocity/damping/jump/sampling,
// and world-backed movement (landing, stairs, crouch, moving platform, wall restitution, push).
#include "test_main.hpp"
#include "diesel/world/DieselCharacterMover.hpp"
#include "diesel/formats/DieselPhysicsSettings.hpp"
#include "physics/PhysicsWorld.hpp"
#include "core/Math/Quaternion.hpp"
#include "core/Manager/PackageManager.hpp"
#include "core/Package/IPackageSource.hpp"

#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

using core::math::Vector3;

namespace {
    constexpr float kDt = 1.f / 60.f;
    // Diesel's mover stops 1.1 cm short of the surface it sweeps against.
    constexpr float kRestGap = 1.1f;
    bool near(float a, float b, float eps = 0.01f) { return std::fabs(a - b) <= eps; }

    physics::PhysicsWorld& phys() {
        auto& p = physics::PhysicsWorld::instance();
        if (!p.ready()) p.init();
        return p;
    }
}

TEST_CASE(diesel_mover_set_velocity_is_verbatim) {
    DieselCharacterMover m;
    m.setVelocity({10.f, 20.f, 470.f});
    CHECK(near(m.velocity().z, 470.f));
    m.setVelocity(Vector3());
    CHECK(near(m.velocity().z, 0.f));
    m.setVelocity({0.f, 0.f, 0.5f});
    CHECK(near(m.velocity().z, 0.5f));
}

TEST_CASE(diesel_mover_jump_applies_no_impulse_and_gains_height_in_fallback) {
    if (physics::PhysicsWorld::instance().ready()) return; // fallback-only test
    DieselCharacterMover m;
    m.setVelocity({0.f, 0.f, -300.f});
    m.jump();
    CHECK(near(m.velocity().z, 0.f));
    CHECK(!m.standing());

    m.setPosition({0.f, 0.f, 0.f});
    m.resetSampling();
    m.jump();
    m.setVelocity({0.f, 0.f, 470.f});
    m.update(kDt);
    CHECK(m.position().z > 0.f);
    float peak = m.position().z;
    for (int i = 0; i < 60; ++i) {
        m.update(kDt);
        peak = std::max(peak, m.position().z);
    }
    CHECK(peak > 80.f);
    CHECK(peak < 150.f);
    CHECK(m.velocity().z < 0.f);
}

TEST_CASE(diesel_mover_samples_walk_and_teleport_reset) {
    if (physics::PhysicsWorld::instance().ready()) return;
    DieselCharacterMover m;
    m.setPosition({0.f, 0.f, 0.f});
    m.resetSampling();
    m.setGravity(Vector3());
    m.setPosition({350.f * kDt, 0.f, 0.f});
    m.update(kDt);
    CHECK(near(m.sampledVelocity().x, 350.f, 1.f));

    m.setPosition({50000.f, 0.f, 0.f});
    m.resetSampling();
    m.update(kDt);
    CHECK(near(m.sampledVelocity().x, 0.f, 1.f));
}

TEST_CASE(diesel_mover_defaults_and_effective_floor_angle) {
    DieselCharacterMover m;
    CHECK(near(m.height(), 165.f));
    CHECK(near(m.radius(), 30.f));
    CHECK(near(m.walkableNormalZ(), 0.342f, 0.002f));
    m.setMaxFloorAngle(70.f);
    m.setMaxHardFloorAngle(45.f);
    CHECK(near(m.walkableNormalZ(), 0.7071f, 0.002f));
    CHECK(near(m.maxFloorNormalZ(), 0.342f, 0.002f));
    m.setRestitution(1.f);
    CHECK(near(m.restitution(), 1.f, 1e-4f));
    CHECK(!m.highQuality());
    m.setHighQuality(true);
    CHECK(m.highQuality());
    m.setHighQuality(false);
    CHECK(!m.highQuality());
    CHECK(near(m.uphillCost(), 0.2f, 1e-4f));
    m.setUphillCost(0.f);
    CHECK(near(m.uphillCost(), 0.f, 1e-4f));
    std::vector<physics::BodyId> ids{7u, 42u};
    m.setIgnoredBodies(ids);
    CHECK_EQ(m.ignoredBodies().size(), size_t(2));
    CHECK_EQ(m.ignoredBodies()[1], physics::BodyId(42u));
}

TEST_CASE(diesel_mover_penetration_check_toggle_maps_to_controller) {
    DieselCharacterMover m;
    CHECK(!m.penetrationCheckDisabled());
    CHECK(m.controller().depenetrationEnabled());
    m.setDisablePenetrationCheck(true);
    CHECK(m.penetrationCheckDisabled());
    CHECK(!m.controller().depenetrationEnabled());
    m.setDisablePenetrationCheck(false);
    CHECK(!m.penetrationCheckDisabled());
    CHECK(m.controller().depenetrationEnabled());
}

TEST_CASE(diesel_mover_orientation_proxy_clamps_to_yaw) {
    DieselCharacterMover m;
    CHECK(near(m.orientation().yaw(), 0.f, 1e-4f));
    m.setOrientation(core::math::Quaternion::fromEuler(25.f, 15.f, 10.f));
    CHECK(near(m.orientation().yaw(), 25.f, 0.1f));
    // Orientation is shared with the controller.
    CHECK(near(m.controller().orientation().yaw(), 25.f, 0.1f));
}

TEST_CASE(diesel_mover_fallback_damping_exponentials) {
    if (physics::PhysicsWorld::instance().ready()) return;
    DieselCharacterMover plain;
    DieselCharacterMover damped;
    plain.setGravity(Vector3());
    damped.setGravity(Vector3());
    damped.setDamping(3.f);
    plain.setVelocity({400.f, 0.f, 0.f});
    damped.setVelocity({400.f, 0.f, 0.f});
    for (int i = 0; i < 30; ++i) { plain.update(kDt); damped.update(kDt); }
    CHECK(near(plain.velocity().x, 400.f, 1e-4f));
    CHECK(damped.velocity().x < 200.f);
    CHECK(damped.velocity().x > 0.f);
}

TEST_CASE(diesel_mover_stiff_freezes_fallback_integration) {
    if (physics::PhysicsWorld::instance().ready()) return; // fallback-only test
    DieselCharacterMover m;
    CHECK(!m.stiff());
    CHECK(!m.controller().stiff());
    m.setStiff(true);
    CHECK(m.stiff());
    CHECK(m.controller().stiff());
    m.setDamping(3.f);
    m.setDampStanding(3.f);
    m.setGravity({0.f, 0.f, -981.f});
    m.setPosition({0.f, 0.f, 100.f});
    m.setVelocity({30.f, 0.f, 200.f});
    m.update(kDt);
    CHECK(near(m.velocity().x, 30.f, 1e-4f));
    CHECK(near(m.velocity().z, 200.f, 1e-4f));
    CHECK(near(m.position().z, 100.f, 1e-4f));
    m.setStiff(false);
    CHECK(!m.stiff());
    m.update(kDt);
    CHECK(m.velocity().z < 200.f);
    CHECK(m.position().z > 100.f);
}

TEST_CASE(diesel_mover_lands_on_floor_and_records_rise_in_world) {
    auto& p = phys();
    const float base = 500000.f;
    const auto floor = p.createBox({800.f, 400.f, 10.f}, {base, 0.f, -10.f},
                                   core::math::Quaternion(), physics::MotionType::Static,
                                   physics::Layer::NonMoving);
    CHECK(floor != physics::INVALID_BODY);

    DieselCharacterMover m;
    m.setPosition({base, 0.f, 60.f});
    m.resetSampling();
    for (int i = 0; i < 120; ++i) m.update(kDt);
    CHECK(m.standing());
    CHECK(m.standingBody() == floor);
    CHECK(near(m.riseTime(), 0.f, 1e-4f));
    CHECK(std::fabs(m.position().z) < 4.f);

    const float launch = m.position().z;
    m.jump();
    m.setVelocity({0.f, 0.f, 470.f});
    for (int i = 0; i < 10; ++i) m.update(kDt);
    CHECK(!m.standing());
    CHECK(m.position().z > launch);
    CHECK(m.riseOrigin().z > launch - 1.f);
    CHECK(m.riseOrigin().z < launch + 15.f);
    CHECK(near(m.riseTime(), 10.f * kDt, 2e-3f));
    for (int i = 0; i < 180; ++i) m.update(kDt);
    CHECK(m.standing());
    CHECK(near(m.riseTime(), 0.f, 1e-4f));
}

TEST_CASE(diesel_mover_walks_stairs_via_collide_and_move_to) {
    auto& p = phys();
    const float base = 510000.f;
    p.createBox({400.f, 300.f, 10.f}, {base - 200.f, 0.f, -10.f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({40.f, 200.f, 8.5f}, {base + 120.f, 0.f, 8.5f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({40.f, 200.f, 17.f}, {base + 200.f, 0.f, 17.f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({40.f, 200.f, 25.5f}, {base + 280.f, 0.f, 25.5f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({300.f, 300.f, 10.f}, {base + 480.f, 0.f, 41.f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);

    DieselCharacterMover m;
    m.setPosition({base, 0.f, 0.f});
    m.resetSampling();
    for (int i = 0; i < 20; ++i) m.update(kDt);
    CHECK(m.standing());

    float maxDrop = 0.f;
    float prevZ = m.position().z;
    for (int i = 0; i < 120; ++i) {
        const Vector3 pos = m.position();
        m.moveTo({pos.x + 7.f, 0.f, pos.z}, kDt);
        m.update(kDt);
        maxDrop = std::max(maxDrop, prevZ - m.position().z);
        prevZ = m.position().z;
        if (m.position().x > base + 350.f) break;
    }
    CHECK(m.position().x > base + 320.f);
    CHECK(m.position().z > 45.f);
    CHECK(maxDrop < 4.f);
}

TEST_CASE(diesel_mover_wall_velocity_and_restitution) {
    auto& p = phys();
    const float base = 520000.f;
    p.createBox({400.f, 400.f, 10.f}, {base, 0.f, -10.f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({20.f, 400.f, 200.f}, {base + 120.f, 0.f, 200.f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);

    DieselCharacterMover m;
    m.setPosition({base, 0.f, 20.f});
    m.resetSampling();
    for (int i = 0; i < 60; ++i) m.update(kDt);
    if (!m.standing()) return;

    for (int i = 0; i < 20; ++i) {
        const auto pos = m.position();
        m.setVelocity({300.f, 0.f, m.velocity().z});
        m.collideMove({pos.x + 20.f, pos.y, pos.z});
        m.update(kDt);
    }
    CHECK(m.position().x < base + 105.f);
    CHECK(m.position().x > base + 20.f);
    CHECK(m.velocity().x < 1.f);

    m.setRestitution(1.f);
    CHECK(near(m.restitution(), 1.f, 1e-4f));
    float mostNegative = 0.f;
    for (int i = 0; i < 20; ++i) {
        const auto pos = m.position();
        m.setVelocity({300.f, 0.f, m.velocity().z});
        m.collideMove({pos.x + 20.f, pos.y, pos.z});
        mostNegative = std::min(mostNegative, m.velocity().x);
        m.update(kDt);
    }
    CHECK(mostNegative < -100.f);
}

TEST_CASE(diesel_mover_moving_platform_rides_when_flagged) {
    auto& p = phys();
    const float base = 530000.f;
    const auto platform = p.createBox({300.f, 300.f, 10.f}, {base, 0.f, -10.f},
                                      core::math::Quaternion(), physics::MotionType::Kinematic,
                                      physics::Layer::NonMoving);
    p.setBodyGivesStandingVelocity(platform, true);
    DieselCharacterMover m;
    m.setPosition({base, 0.f, 30.f});
    m.resetSampling();
    for (int i = 0; i < 90; ++i) m.update(kDt);
    if (!m.standing()) return;
    CHECK(m.standingBody() == platform);

    const float startX = m.position().x;
    for (int i = 1; i <= 60; ++i) {
        Vector3 pos;
        core::math::Quaternion rot;
        p.getBodyTransform(platform, pos, rot);
        p.setBodyTransform(platform, {base + i * 4.f, 0.f, -10.f}, rot);
        m.update(kDt);
    }
    CHECK(m.position().x - startX > 200.f);
    CHECK(m.surfaceVelocity().x > 150.f);
}

TEST_CASE(diesel_mover_pushes_dynamic_prop) {
    auto& p = phys();
    const float base = 540000.f;
    p.createBox({400.f, 400.f, 10.f}, {base, 0.f, -10.f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    const auto prop = p.createBox({10.f, 10.f, 10.f}, {base + 80.f, 0.f, 10.f},
                                  core::math::Quaternion(), physics::MotionType::Dynamic,
                                  physics::Layer::Moving);
    if (prop == physics::INVALID_BODY) return;
    p.setBodyTakesMoverForce(prop, true);

    DieselCharacterMover m;
    m.setHighQuality(true);
    m.setPushForce(0.0005f);
    m.setMass(80.f);
    m.setPosition({base, 0.f, 20.f});
    m.resetSampling();
    for (int i = 0; i < 60; ++i) m.update(kDt);
    if (!m.standing()) return;
    Vector3 p0;
    core::math::Quaternion r0;
    p.getBodyTransform(prop, p0, r0);

    for (int i = 0; i < 40; ++i) {
        const Vector3 pos = m.position();
        m.collideMove({pos.x + 6.f, pos.y, pos.z});
        m.update(kDt);
        p.step(kDt);
    }
    Vector3 p1;
    core::math::Quaternion r1;
    p.getBodyTransform(prop, p1, r1);
    CHECK(m.position().x > base + 150.f);
    CHECK(p1.x - p0.x > 0.05f);
}

TEST_CASE(diesel_mover_low_quality_does_not_run_post_move_push) {
    auto& p = phys();
    const float base = 900000.f;
    const auto prop = p.createBox({10.f, 10.f, 10.f}, {base + 6.f, 0.f, 100.f},
                                  core::math::Quaternion(), physics::MotionType::Dynamic,
                                  physics::Layer::Moving);
    if (prop == physics::INVALID_BODY) return;
    p.setBodyTakesMoverForce(prop, true);
    p.setBodyMass(prop, 10.f);
    p.setBodyLinearVelocity(prop, Vector3());

    DieselCharacterMover m;
    m.setHighQuality(false);
    m.setPushForce(0.0005f);
    m.setMass(80.f);
    m.setGravity(Vector3());
    m.setPosition({base, 0.f, 20.f});
    m.resetSampling();
    m.collideMove({base + 6.f, 0.f, 20.f});
    m.update(kDt);
    const Vector3 delta = m.position() - Vector3{base, 0.f, 20.f};
    CHECK(delta.dot(delta) > 1.f);

    const Vector3 v = p.getBodyLinearVelocity(prop);
    CHECK(near(v.x, 0.f, 1e-4f));
    CHECK(near(v.y, 0.f, 1e-4f));
    CHECK(near(v.z, 0.f, 1e-4f));
}

TEST_CASE(diesel_mover_small_displacement_does_not_push) {
    auto& p = phys();
    const float base = 902000.f;
    const auto prop = p.createBox({10.f, 10.f, 10.f}, {base + 0.75f, 0.f, 100.f},
                                  core::math::Quaternion(), physics::MotionType::Dynamic,
                                  physics::Layer::Moving);
    if (prop == physics::INVALID_BODY) return;
    p.setBodyTakesMoverForce(prop, true);
    p.setBodyMass(prop, 10.f);
    p.setBodyLinearVelocity(prop, Vector3());

    DieselCharacterMover m;
    m.setHighQuality(true);
    m.setPushForce(0.0005f);
    m.setMass(80.f);
    m.setGravity(Vector3());
    m.setPosition({base, 0.f, 20.f});
    m.resetSampling();
    m.collideMove({base + 0.75f, 0.f, 20.f});
    m.update(kDt);
    const Vector3 delta = m.position() - Vector3{base, 0.f, 20.f};
    CHECK(delta.x > 0.5f);
    CHECK(delta.dot(delta) <= 1.f);

    const Vector3 v = p.getBodyLinearVelocity(prop);
    CHECK(near(v.x, 0.f, 1e-4f));
    CHECK(near(v.y, 0.f, 1e-4f));
    CHECK(near(v.z, 0.f, 1e-4f));
}

TEST_CASE(diesel_mover_high_quality_pushes_same_body_once_per_pass) {
    auto& p = phys();
    const float base = 904000.f;
    // A body spanning the capsule produces overlapping contacts; the pass must still apply one
    // reduced-mass impulse to it.
    const auto prop = p.createBox({25.f, 25.f, 25.f}, {base + 6.f, 0.f, 100.f},
                                  core::math::Quaternion(), physics::MotionType::Dynamic,
                                  physics::Layer::Moving);
    if (prop == physics::INVALID_BODY) return;
    p.setBodyTakesMoverForce(prop, true);
    p.setBodyMass(prop, 10.f);
    p.setBodyLinearVelocity(prop, Vector3());

    const float pushForce = 0.0005f;
    const float moverMass = 80.f;
    DieselCharacterMover m;
    m.setHighQuality(true);
    m.setPushForce(pushForce);
    m.setMass(moverMass);
    m.setGravity(Vector3());
    m.setPosition({base, 0.f, 20.f});
    m.resetSampling();
    m.collideMove({base + 6.f, 0.f, 20.f});
    m.update(kDt);
    const Vector3 delta = m.position() - Vector3{base, 0.f, 20.f};
    CHECK(delta.dot(delta) > 1.f);

    const float mb = p.getBodyMass(prop);
    const float a = moverMass * pushForce;
    const float f = (2.f * a * mb) / (mb + a);
    const Vector3 expected = delta * (1.f / kDt) * (f / mb);
    const Vector3 v = p.getBodyLinearVelocity(prop);
    CHECK(near(v.x, expected.x, 0.05f));
    CHECK(near(v.y, expected.y, 0.05f));
    CHECK(near(v.z, expected.z, 0.05f));
}

TEST_CASE(diesel_mover_high_quality_move_pushes_once_with_full_frame_velocity) {
    auto& p = phys();
    const float base = 906000.f;
    const auto prop = p.createBox({10.f, 10.f, 10.f}, {base + 6.f, 0.f, 100.f},
                                  core::math::Quaternion(), physics::MotionType::Dynamic,
                                  physics::Layer::Moving);
    if (prop == physics::INVALID_BODY) return;
    p.setBodyTakesMoverForce(prop, true);
    p.setBodyMass(prop, 10.f);
    p.setBodyLinearVelocity(prop, Vector3());

    const float pushForce = 0.0005f;
    const float moverMass = 80.f;
    DieselCharacterMover m;
    m.setHighQuality(true);
    m.setPushForce(pushForce);
    m.setMass(moverMass);
    m.setGravity(Vector3());
    m.setPosition({base, 0.f, 20.f});
    m.resetSampling();
    m.collideMove({base + 6.f, 0.f, 18.f});
    m.update(kDt);
    const Vector3 delta = m.position() - Vector3{base, 0.f, 20.f};
    CHECK(delta.dot(delta) > 1.f);
    CHECK(delta.z < -1.f);

    const float mb = p.getBodyMass(prop);
    const float a = moverMass * pushForce;
    const float f = (2.f * a * mb) / (mb + a);
    const Vector3 expected = delta * (1.f / kDt) * (f / mb);
    const Vector3 v = p.getBodyLinearVelocity(prop);
    CHECK(expected.z < -0.1f);
    CHECK(near(v.x, expected.x, 0.05f));
    CHECK(near(v.y, expected.y, 0.05f));
    CHECK(near(v.z, expected.z, 0.05f));
}

TEST_CASE(diesel_mover_reports_surface_angular_velocity_and_standing_normal) {
    auto& p = phys();
    const float base = 908000.f;
    const auto platform = p.createBox({300.f, 300.f, 10.f}, {base, 0.f, -10.f},
                                      core::math::Quaternion(), physics::MotionType::Kinematic,
                                      physics::Layer::NonMoving);
    if (platform == physics::INVALID_BODY) return;
    p.setBodyGivesStandingVelocity(platform, true);
    p.setBodyLinearVelocity(platform, Vector3());
    const Vector3 spin{0.f, 0.f, 1.25f};
    p.setBodyAngularVelocity(platform, spin);

    DieselCharacterMover m;
    m.setPosition({base, 0.f, 30.f});
    m.resetSampling();
    for (int i = 0; i < 90; ++i) m.update(kDt);
    CHECK(m.standing());
    CHECK(m.standingBody() == platform);
    CHECK(near(m.standingNormal().z, 1.f, 1e-3f));
    CHECK(near(m.surfaceAngularVelocity().x, spin.x, 1e-4f));
    CHECK(near(m.surfaceAngularVelocity().y, spin.y, 1e-4f));
    CHECK(near(m.surfaceAngularVelocity().z, spin.z, 1e-4f));
    CHECK(near(m.surfaceAngularVelocity().z, m.controller().surfaceAngularVelocity().z, 1e-4f));
}

TEST_CASE(diesel_mover_ramp_keeps_horizontal_speed_and_smooth_z) {
    auto& p = phys();
    const float base = 700000.f;
    const float deg = 3.14159265f / 180.f;
    const float angle = 35.f * deg;
    const core::math::Quaternion rot({0.f, 1.f, 0.f}, -angle);
    const Vector3 centre{base, 0.f, 80.f};
    p.createBox({400.f, 200.f, 10.f}, centre, rot, physics::MotionType::Static,
                physics::Layer::NonMoving);
    p.createBox({800.f, 400.f, 10.f}, {base, 0.f, -120.f}, core::math::Quaternion(),
                physics::MotionType::Static, physics::Layer::NonMoving);
    const Vector3 topPoint = centre + rot.rotate({0.f, 0.f, 10.f});
    const auto surfaceZ = [&](float x) { return topPoint.z + std::tan(angle) * (x - topPoint.x); };

    DieselCharacterMover m;
    m.setPosition({base - 100.f, 0.f, surfaceZ(base - 100.f) + 15.f});
    m.resetSampling();
    for (int i = 0; i < 60; ++i) m.update(kDt);
    CHECK(m.standing());

    const float speed = 400.f;
    float sum = 0.f, maxDz = 0.f, minDz = 1e9f;
    int n = 0;
    for (int i = 0; i < 60; ++i) {
        const Vector3 before = m.position();
        const Vector3 target{before.x + speed * kDt, 0.f, before.z};
        m.collideMove(target);
        m.update(kDt);
        const Vector3 after = m.position();
        const float dz = after.z - before.z;
        if (i >= 5) {
            sum += (after.x - before.x) / kDt;
            maxDz = std::max(maxDz, dz);
            minDz = std::min(minDz, dz);
            ++n;
        }
    }
    const float avg = sum / n;
    const float expectedDz = std::tan(angle) * speed * kDt;
    std::printf("  [diesel-ramp] avgHorizontal=%.1f expected=%.1f dz[min=%.2f max=%.2f exp=%.2f]\n",
                avg, speed, minDz, maxDz, expectedDz);
    CHECK(avg > speed * 0.90f);
    CHECK(avg < speed * 1.10f);
    CHECK(maxDz < expectedDz * 1.6f + 0.5f);
    CHECK(minDz > expectedDz * 0.4f - 0.5f);

    // Walk back down: horizontal speed is preserved and the descent stays smooth.
    float downSum = 0.f;
    float downMaxUp = -1e9f;
    float downMinDz = 1e9f;
    int downN = 0;
    for (int i = 0; i < 45; ++i) {
        const Vector3 before = m.position();
        m.collideMove({before.x - speed * kDt, 0.f, before.z});
        m.update(kDt);
        const Vector3 after = m.position();
        const float dz = after.z - before.z;
        if (i >= 5) {
            downSum += (before.x - after.x) / kDt;
            downMaxUp = std::max(downMaxUp, dz);
            downMinDz = std::min(downMinDz, dz);
            ++downN;
        }
    }
    const float downAvg = downSum / downN;
    std::printf("  [diesel-ramp-down] avgHorizontal=%.1f expected=%.1f dz[min=%.2f max=%.2f] standing=%d\n",
                downAvg, speed, downMinDz, downMaxUp, (int)m.standing());
    CHECK(downAvg > speed * 0.85f);
    CHECK(downAvg < speed * 1.15f);
    CHECK(downMaxUp < 0.5f);
    CHECK(downMinDz > -expectedDz * 1.6f - 0.5f);
    CHECK(m.standing());
}

TEST_CASE(diesel_mover_stairs_keep_speed_without_z_spikes) {
    auto& p = phys();
    const float base = 720000.f;
    p.createBox({300.f, 300.f, 10.f}, {base - 200.f, 0.f, -10.f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    const int steps = 6;
    for (int i = 0; i < steps; ++i) {
        const float top = 4.f * (i + 1);
        p.createBox({20.f, 150.f, top * 0.5f}, {base + i * 40.f, 0.f, top * 0.5f},
                    core::math::Quaternion(), physics::MotionType::Static,
                    physics::Layer::NonMoving);
    }
    p.createBox({200.f, 300.f, 10.f}, {base + steps * 40.f + 160.f, 0.f, 20.f},
                core::math::Quaternion(), physics::MotionType::Static,
                physics::Layer::NonMoving);

    DieselCharacterMover m;
    m.setPosition({base - 40.f, 0.f, 0.f});
    m.resetSampling();
    for (int i = 0; i < 30; ++i) m.update(kDt);
    CHECK(m.standing());

    const float speed = 300.f;
    float maxUp = 0.f, totalX = 0.f;
    int frames = 0;
    for (int i = 0; i < 120; ++i) {
        const Vector3 before = m.position();
        m.collideMove({before.x + speed * kDt, 0.f, before.z});
        m.update(kDt);
        const Vector3 after = m.position();
        maxUp = std::max(maxUp, after.z - before.z);
        totalX += after.x - before.x;
        ++frames;
        if (after.x > base + steps * 40.f + 10.f) break;
    }
    const float avg = totalX / (frames * kDt);
    std::printf("  [diesel-stairs] frames=%d avgSpeed=%.1f endZ=%.2f maxUpPerFrame=%.2f\n",
                frames, avg, m.position().z, maxUp);
    CHECK(m.position().z > 20.f);
    CHECK(avg > speed * 0.85f);
    CHECK(maxUp < 6.f);
}

TEST_CASE(diesel_mover_large_stairs_climb_without_snapping) {
    auto& p = phys();
    const float base = 740000.f;
    const float rise = 18.f;
    const float topZ = 3.f * rise;
    p.createBox({300.f, 300.f, 10.f}, {base - 120.f, 0.f, -10.f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({40.f, 200.f, rise * 0.5f}, {base + 120.f, 0.f, rise * 0.5f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({40.f, 200.f, rise}, {base + 200.f, 0.f, rise},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({40.f, 200.f, rise * 1.5f}, {base + 280.f, 0.f, rise * 1.5f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({300.f, 300.f, 10.f}, {base + 500.f, 0.f, topZ - 10.f},
                core::math::Quaternion(), physics::MotionType::Static, physics::Layer::NonMoving);

    DieselCharacterMover m;
    m.setHighQuality(true);
    m.setPosition({base, 0.f, 0.f});
    m.resetSampling();
    for (int i = 0; i < 30; ++i) m.update(kDt);
    CHECK(m.standing());
    const float speed = 450.f;
    float maxUp = 0.f, totalX = 0.f;
    int frames = 0;
    for (int i = 0; i < 90; ++i) {
        const Vector3 before = m.position();
        m.collideMove({before.x + speed * kDt, 0.f, before.z});
        m.update(kDt);
        const Vector3 after = m.position();
        maxUp = std::max(maxUp, after.z - before.z);
        totalX += after.x - before.x;
        ++frames;
        if (after.x > base + 350.f) break;
    }
    const float avg = totalX / (frames * kDt);
    std::printf("  [diesel-large-stairs] frames=%d avgSpeed=%.1f expected=%.1f endZ=%.2f maxUp=%.2f\n",
                frames, avg, speed, m.position().z, maxUp);
    CHECK(m.position().x > base + 320.f);
    CHECK(m.position().z > 50.f); // top = 54
    CHECK(avg > speed * 0.80f);
    CHECK(maxUp < 6.f); // geometric corner arc only, no step-assist jump
}

TEST_CASE(diesel_mover_small_slope_descent_stays_on_ramp) {
    auto& p = phys();
    const float base = 770000.f;
    const float deg = 3.14159265f / 180.f;
    const float angle = 8.f * deg;
    const core::math::Quaternion rot({0.f, 1.f, 0.f}, -angle);
    const Vector3 centre{base, 0.f, 80.f};
    p.createBox({400.f, 200.f, 10.f}, centre, rot, physics::MotionType::Static,
                physics::Layer::NonMoving);
    p.createBox({800.f, 400.f, 10.f}, {base, 0.f, -120.f}, core::math::Quaternion(),
                physics::MotionType::Static, physics::Layer::NonMoving);
    const Vector3 topPoint = centre + rot.rotate({0.f, 0.f, 10.f});
    const auto surfaceZ = [&](float x) { return topPoint.z + std::tan(angle) * (x - topPoint.x); };

    DieselCharacterMover m;
    m.setPosition({base + 200.f, 0.f, surfaceZ(base + 200.f) + 10.f});
    m.resetSampling();
    for (int i = 0; i < 60; ++i) m.update(kDt);
    CHECK(m.standing());

    const float speed = 350.f;
    float maxUp = 0.f;
    for (int i = 0; i < 45; ++i) {
        const Vector3 before = m.position();
        m.collideMove({before.x - speed * kDt, 0.f, before.z});
        m.update(kDt);
        const Vector3 after = m.position();
        maxUp = std::max(maxUp, after.z - before.z);
        CHECK(m.standing());
        CHECK(near(after.z, surfaceZ(after.x), 2.5f));
    }
    CHECK(maxUp < 0.05f);
}

TEST_CASE(diesel_mover_descends_standard_stairs_without_air_walk) {
    auto& p = phys();
    const float base = 790000.f;
    const float rise = 17.f;
    const float tread = 30.f;
    const int steps = 5;
    const float topZ = rise * steps;
    p.createBox({400.f, 300.f, 10.f}, {base - 200.f, 0.f, -10.f},
                core::math::Quaternion(), physics::MotionType::Static,
                physics::Layer::NonMoving);
    for (int i = 0; i < steps; ++i) {
        const float top = rise * (i + 1);
        p.createBox({tread * 0.5f, 150.f, top * 0.5f},
                    {base + i * tread, 0.f, top * 0.5f},
                    core::math::Quaternion(), physics::MotionType::Static,
                    physics::Layer::NonMoving);
    }
    const float landingLeft = base + (steps - 0.5f) * tread;
    p.createBox({200.f, 300.f, 10.f}, {landingLeft + 200.f, 0.f, topZ - 10.f},
                core::math::Quaternion(), physics::MotionType::Static,
                physics::Layer::NonMoving);

    DieselCharacterMover m;
    m.setPosition({landingLeft + 150.f, 0.f, topZ + 10.f});
    m.resetSampling();
    for (int i = 0; i < 60; ++i) m.update(kDt);
    CHECK(m.standing());
    CHECK(near(m.position().z, topZ + kRestGap, 0.5f));

    const float speed = 350.f;
    float prevZ = m.position().z;
    float maxRise = 0.f;
    int framesWithoutDescent = 0;
    int maxFramesWithoutDescent = 0;
    bool standingWithoutBody = false;
    for (int i = 0; i < 140; ++i) {
        const Vector3 pos = m.position();
        m.collideMove({pos.x - speed * kDt, 0.f, pos.z});
        m.update(kDt);
        const float z = m.position().z;
        maxRise = std::max(maxRise, z - prevZ);
        if (m.standing() && m.standingBody() == physics::INVALID_BODY)
            standingWithoutBody = true;
        if (m.position().x < landingLeft - 5.f) {
            if (z < prevZ - 0.05f) framesWithoutDescent = 0;
            else maxFramesWithoutDescent = std::max(maxFramesWithoutDescent, ++framesWithoutDescent);
        }
        prevZ = z;
        if (m.position().x < base - 80.f) break;
    }
    CHECK(m.position().x < base + 20.f);
    CHECK(m.position().z < 2.f);
    CHECK(maxRise < 0.5f);
    CHECK(!standingWithoutBody);
    CHECK(maxFramesWithoutDescent < 12);
}

TEST_CASE(diesel_mover_crosses_flat_floor_seams_without_bouncing) {
    auto& p = phys();
    const float base = 810000.f;
    for (int i = 0; i < 4; ++i) {
        p.createBox({100.2f, 200.f, 10.f}, {base + i * 200.f + 100.f, 0.f, -10.f},
                    core::math::Quaternion(), physics::MotionType::Static,
                    physics::Layer::NonMoving);
    }

    DieselCharacterMover m;
    m.setHighQuality(true);
    m.setPosition({base + 20.f, 0.f, 30.f});
    m.resetSampling();
    for (int i = 0; i < 90; ++i) m.update(kDt);
    CHECK(m.standing());

    const float speed = 300.f;
    float prevZ = m.position().z;
    float maxUp = 0.f, maxDown = 0.f;
    bool lostGround = false;
    for (int i = 0; i < 180; ++i) {
        const Vector3 pos = m.position();
        m.collideMove({pos.x + speed * kDt, 0.f, pos.z});
        m.update(kDt);
        const float z = m.position().z;
        maxUp = std::max(maxUp, z - prevZ);
        maxDown = std::min(maxDown, z - prevZ);
        if (!m.standing()) lostGround = true;
        prevZ = z;
        if (m.position().x > base + 760.f) break;
    }
    CHECK(m.position().x > base + 760.f);
    CHECK(!lostGround);
    CHECK(maxUp < 0.1f);
    CHECK(maxDown > -0.1f);
}

TEST_CASE(diesel_mover_does_not_walk_up_tall_obstacle) {
    auto& p = phys();
    const float base = 820000.f;
    p.createBox({400.f, 300.f, 10.f}, {base, 0.f, -10.f},
                core::math::Quaternion(), physics::MotionType::Static,
                physics::Layer::NonMoving);
    p.createBox({50.f, 100.f, 20.f}, {base + 150.f, 0.f, 20.f},
                core::math::Quaternion(), physics::MotionType::Static,
                physics::Layer::NonMoving);

    DieselCharacterMover m;
    m.setHighQuality(true);
    m.setPosition({base - 40.f, 0.f, 10.f});
    m.resetSampling();
    for (int i = 0; i < 60; ++i) m.update(kDt);
    CHECK(m.standing());

    float maxZ = 0.f;
    for (int i = 0; i < 160; ++i) {
        const Vector3 pos = m.position();
        m.collideMove({pos.x + 300.f * kDt, 0.f, pos.z});
        m.update(kDt);
        maxZ = std::max(maxZ, m.position().z);
    }
    CHECK(m.position().x < base + 90.f);
    CHECK(maxZ < 5.f);
    CHECK(m.standing());
}


TEST_CASE(diesel_mover_steps_off_pouf_without_snapping_back) {
    auto& p = phys();
    const float base = 850000.f;
    const float h = 35.f;
    p.createBox({400.f, 400.f, 10.f}, {base, 0.f, -10.f}, core::math::Quaternion(),
                physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({40.f, 40.f, h * 0.5f}, {base + 100.f, 0.f, h * 0.5f}, core::math::Quaternion(),
                physics::MotionType::Static, physics::Layer::NonMoving);
    // Narrow gap between the pouf and a wall: stepping down must not launch the capsule back
    // onto the pouf or through the wall when the sweep starts within skin/overlap.
    p.createBox({10.f, 120.f, 60.f}, {base + 20.f, 0.f, 60.f}, core::math::Quaternion(),
                physics::MotionType::Static, physics::Layer::NonMoving);
    p.createBox({10.f, 120.f, 60.f}, {base + 210.f, 0.f, 60.f}, core::math::Quaternion(),
                physics::MotionType::Static, physics::Layer::NonMoving);

    DieselCharacterMover m;
    m.setHighQuality(true);
    m.setPosition({base + 100.f, 0.f, h + 1.1f});
    m.resetSampling();
    for (int i = 0; i < 20; ++i) m.update(kDt);
    CHECK(m.standing());

    const float speed = 300.f;
    float maxRise = 0.f, maxX = 0.f;
    for (int i = 0; i < 45; ++i) {
        const Vector3 before = m.position();
        m.collideMove({before.x + speed * kDt, 0.f, before.z});
        m.update(kDt);
        const Vector3 after = m.position();
        maxRise = std::max(maxRise, after.z - before.z);
        maxX = std::max(maxX, after.x - base);
    }
    std::printf("  [diesel-pouf] x=%.2f z=%.2f maxRise=%.2f maxX=%.2f\n",
                m.position().x - base, m.position().z, maxRise, maxX);
    CHECK(maxRise < 0.5f);
    CHECK(maxX < 171.f);
    CHECK(m.position().x > base + 160.f);
    CHECK(m.position().z < 3.f);
}

TEST_CASE(diesel_mover_nightclub_stairs_ramp_keeps_speed_and_smooth_z) {
    auto& p = phys();
    const auto run = [&](const char* tag, float base, float shell) {
        // com_int_nightclub_stairs c_box_000 (short2/stage1): a tilted box ramp built from the
        // authored model bounds/transform. The global 2.5 cm collision shell must be present for
        // tilted boxes so the ramp meets floor and landing with no lip.
        const Vector3 localCenter((-157.7f + 16.0f) * 0.5f,
                                  (-0.6f + 200.0f) * 0.5f,
                                  (-7.4f + 9.0f) * 0.5f);
        const Vector3 half((16.0f - (-157.7f)) * 0.5f + shell,
                           (200.0f - (-0.6f)) * 0.5f + shell,
                           (9.0f - (-7.4f)) * 0.5f + shell);
        const core::math::Quaternion rot(
            Vector3(0.797f, 0.0f, -0.604f).normalize(),
            Vector3(0.0f, 1.0f, 0.0f).normalize(),
            Vector3(0.604f, 0.0f, 0.797f).normalize());
        const Vector3 nodePos(-0.097f, 0.f, -0.631f);
        const auto localTop = [&](float sx) {
            return rot.rotate(localCenter + Vector3(sx * half.x, 0.f, half.z)) + nodePos;
        };
        Vector3 a = localTop(+1.f), b = localTop(-1.f);
        const Vector3 lowBefore = a.z <= b.z ? a : b;
        const Vector3 highBefore = a.z <= b.z ? b : a;
        const float offsetZ = -lowBefore.z;
        const Vector3 shift(base, 0.f, offsetZ);
        const Vector3 lowW = lowBefore + shift;
        const Vector3 highW = highBefore + shift;
        Vector3 moveDir = highW - lowW;
        moveDir.z = 0.f;
        moveDir = moveDir.normalize();
        const Vector3 boxPos = shift + rot.rotate(localCenter) + nodePos;

        p.createBox(half, boxPos, rot, physics::MotionType::Static, physics::Layer::NonMoving);
        p.createBox({600.f, 400.f, 10.f}, {base, 0.f, -10.f}, core::math::Quaternion(),
                    physics::MotionType::Static, physics::Layer::NonMoving);
        p.createBox({200.f, 200.f, 10.f},
                    {highW.x + moveDir.x * 200.f, highW.y + moveDir.y * 200.f, highW.z - 10.f},
                    core::math::Quaternion(), physics::MotionType::Static,
                    physics::Layer::NonMoving);

        DieselCharacterMover m;
        m.setHighQuality(true);
        m.setUphillCost(0.2f);
        m.setPosition({lowW.x - moveDir.x * 60.f, lowW.y - moveDir.y * 60.f, 5.f});
        m.resetSampling();
        for (int i = 0; i < 30; ++i) m.update(kDt);
        CHECK(m.standing());

        const float speed = 350.f;
        float totalAlong = 0.f, maxUp = 0.f, maxDown = 0.f;
        int frames = 0;
        for (int i = 0; i < 90; ++i) {
            const Vector3 before = m.position();
            m.collideMove({before.x + moveDir.x * speed * kDt,
                           before.y + moveDir.y * speed * kDt, before.z});
            m.update(kDt);
            const Vector3 after = m.position();
            const float along = (after.x - before.x) * moveDir.x +
                                (after.y - before.y) * moveDir.y;
            const float dz = after.z - before.z;
            totalAlong += along;
            maxUp = std::max(maxUp, dz);
            maxDown = std::min(maxDown, dz);
            ++frames;
            if (((after.x - lowW.x) * moveDir.x + (after.y - lowW.y) * moveDir.y) > 200.f) break;
        }
        const float avg = totalAlong / (frames * kDt);
        std::printf("  [diesel-nightclub-stairs-%s] frames=%d avgSpeed=%.1f maxUp=%.2f maxDown=%.2f endZ=%.2f\n",
                    tag, frames, avg, maxUp, maxDown, m.position().z);
        CHECK(avg > speed * 0.95f);
        CHECK(maxUp < 5.5f);
        CHECK(maxDown > -1.5f);
        CHECK(m.position().z > 80.f);
    };
    run("unpadded", 50000.f, 0.f);
    run("shelled", 70000.f, 2.5f);
}

TEST_CASE(diesel_mover_stiff_freezes_world_velocity_and_keeps_target_movement) {
    auto& p = phys();
    const float base = 950000.f;
    p.createBox({400.f, 300.f, 10.f}, {base, 0.f, -10.f},
                core::math::Quaternion(), physics::MotionType::Static,
                physics::Layer::NonMoving);

    DieselCharacterMover m;
    m.setPosition({base, 0.f, 30.f});
    m.resetSampling();
    for (int i = 0; i < 90; ++i) m.update(kDt);
    CHECK(m.standing());

    m.setStiff(true);
    CHECK(m.stiff());
    CHECK(m.controller().stiff());
    m.setVelocity({40.f, 0.f, -20.f});
    for (int i = 0; i < 10; ++i) m.update(kDt);
    CHECK(near(m.velocity().x, 40.f, 1e-4f));
    CHECK(near(m.velocity().y, 0.f, 1e-4f));
    CHECK(near(m.velocity().z, -20.f, 1e-4f));
    CHECK(m.standing());

    const Vector3 before = m.position();
    m.collideMove({before.x + 30.f, before.y, before.z});
    m.update(kDt);
    CHECK(m.position().x - before.x > 20.f);
    CHECK(near(m.velocity().z, -20.f, 1e-4f));
}

TEST_CASE(diesel_mover_orientation_follows_rotating_support_yaw) {
    auto& p = phys();
    const float base = 952000.f;
    const auto platform = p.createBox({300.f, 300.f, 10.f}, {base, 0.f, -10.f},
                                      core::math::Quaternion(), physics::MotionType::Kinematic,
                                      physics::Layer::NonMoving);
    CHECK(platform != physics::INVALID_BODY);
    p.setBodyGivesStandingVelocity(platform, true);
    p.setBodyLinearVelocity(platform, Vector3());
    p.setBodyAngularVelocity(platform, Vector3());

    DieselCharacterMover m;
    m.setPosition({base, 0.f, 30.f});
    m.resetSampling();
    for (int i = 0; i < 90; ++i) m.update(kDt);
    CHECK(m.standing());
    CHECK(m.standingBody() == platform);
    m.setOrientation(core::math::Quaternion::fromEuler(10.f, 0.f, 0.f));
    CHECK(near(m.orientation().yaw(), 10.f, 0.1f));

    p.setBodyAngularVelocity(platform, {0.f, 0.f, 1.5f});
    const float expectedDeg = 1.5f * kDt * 180.f / 3.14159265f;
    m.update(kDt);
    CHECK(near(m.orientation().yaw(), 10.f + expectedDeg, 0.15f));
    CHECK(near(m.orientation().x, 0.f, 1e-4f));
    CHECK(near(m.orientation().y, 0.f, 1e-4f));
}

TEST_CASE(diesel_mover_kick_adds_horizontal_secondary_impulse_and_records_contact) {
    auto& p = phys();
    (void)p.drainMoverContactEvents();
    const float base = 960000.f;
    const auto prop = p.createBox({10.f, 10.f, 10.f}, {base + 6.f, 0.f, 100.f},
                                  core::math::Quaternion(), physics::MotionType::Dynamic,
                                  physics::Layer::Moving);
    if (prop == physics::INVALID_BODY) return;
    p.setBodyTakesMoverForce(prop, true);
    p.setBodyMass(prop, 10.f);
    p.setBodyLinearVelocity(prop, Vector3());
    const float kickVelocity = 200.f;
    p.setBodyMoverKickVelocity(prop, kickVelocity);

    const float pushForce = 0.0005f;
    const float moverMass = 80.f;
    DieselCharacterMover m;
    m.setOwnerToken(555ull);
    m.setHighQuality(true);
    m.setPushForce(pushForce);
    m.setMass(moverMass);
    m.setGravity(Vector3());
    m.setPosition({base, 0.f, 20.f});
    m.resetSampling();
    m.collideMove({base + 6.f, 0.f, 20.f});
    m.update(kDt);
    const Vector3 delta = m.position() - Vector3{base, 0.f, 20.f};
    CHECK(delta.dot(delta) > 1.f);

    const float mb = p.getBodyMass(prop);
    const float a = moverMass * pushForce;
    const float reduced = (2.f * a * mb) / (mb + a);
    const Vector3 pushVelocity = delta * (1.f / kDt);
    const Vector3 expected =
        (pushVelocity * reduced + Vector3(1.f, 0.f, 0.f) * (kickVelocity * reduced)) / mb;
    const Vector3 v = p.getBodyLinearVelocity(prop);
    CHECK(near(v.x, expected.x, 0.05f));
    CHECK(near(v.y, expected.y, 0.05f));
    CHECK(near(v.z, expected.z, 0.05f));
    CHECK(v.x > pushVelocity.x * reduced / mb + 0.5f);

    const auto& contacts = m.pushContacts();
    CHECK_EQ(contacts.size(), size_t(1));
    const physics::MoverContactEvent* ev = nullptr;
    for (const auto& c : contacts)
        if (c.body == prop) ev = &c;
    CHECK(ev != nullptr);
    if (ev) {
        CHECK_EQ(ev->ownerToken, 555ull);
        CHECK(near(ev->position.x, base + 6.f, 0.5f));
        CHECK(near(ev->position.z, 60.f, 0.5f));
        CHECK(near(ev->normal.x, 1.f, 0.01f));
        CHECK(near(ev->normal.y, 0.f, 0.01f));
        CHECK(near(ev->normal.z, 0.f, 1e-4f));
        CHECK(near(ev->moverVelocity.x, pushVelocity.x, 0.01f));
        CHECK(near(ev->bodyVelocity.x, v.x, 0.05f));
        CHECK(near(ev->collisionVelocity.length(), ev->bodyVelocity.length(), 0.05f));
        CHECK(near(ev->collisionVelocity.x, ev->bodyVelocity.length(), 0.05f));
    }
    const auto queued = p.drainMoverContactEvents();
    bool queuedProp = false;
    for (const auto& c : queued)
        if (c.body == prop && c.ownerToken == 555ull) queuedProp = true;
    CHECK(queuedProp);
}

TEST_CASE(diesel_mover_kick_requires_pushed_by_mover_flag) {
    auto& p = phys();
    (void)p.drainMoverContactEvents();
    const float base = 962000.f;
    const auto prop = p.createBox({10.f, 10.f, 10.f}, {base + 6.f, 0.f, 100.f},
                                  core::math::Quaternion(), physics::MotionType::Dynamic,
                                  physics::Layer::Moving);
    if (prop == physics::INVALID_BODY) return;
    p.setBodyMass(prop, 10.f);
    p.setBodyLinearVelocity(prop, Vector3());
    p.setBodyMoverKickVelocity(prop, 250.f);
    CHECK(!p.bodyTakesMoverForce(prop));

    DieselCharacterMover m;
    m.setHighQuality(true);
    m.setPushForce(0.0005f);
    m.setMass(80.f);
    m.setGravity(Vector3());
    m.setPosition({base, 0.f, 20.f});
    m.resetSampling();
    m.collideMove({base + 6.f, 0.f, 20.f});
    m.update(kDt);
    const Vector3 delta = m.position() - Vector3{base, 0.f, 20.f};
    CHECK(delta.dot(delta) > 1.f);
    const Vector3 v = p.getBodyLinearVelocity(prop);
    CHECK(near(v.x, 0.f, 1e-4f));
    CHECK(near(v.y, 0.f, 1e-4f));
    CHECK(near(v.z, 0.f, 1e-4f));
    CHECK(m.pushContacts().empty());
}

TEST_CASE(diesel_mover_kick_skipped_for_low_quality_and_small_displacement) {
    auto& p = phys();
    (void)p.drainMoverContactEvents();
    const Vector3 oldPos{964000.f, 0.f, 20.f};
    const auto propLow = p.createBox({10.f, 10.f, 10.f}, {oldPos.x + 6.f, 0.f, 100.f},
                                     core::math::Quaternion(), physics::MotionType::Dynamic,
                                     physics::Layer::Moving);
    if (propLow == physics::INVALID_BODY) return;
    p.setBodyTakesMoverForce(propLow, true);
    p.setBodyMass(propLow, 10.f);
    p.setBodyLinearVelocity(propLow, Vector3());
    p.setBodyMoverKickVelocity(propLow, 250.f);

    DieselCharacterMover low;
    low.setHighQuality(false);
    low.setPushForce(0.0005f);
    low.setMass(80.f);
    low.setGravity(Vector3());
    low.setPosition(oldPos);
    low.resetSampling();
    low.collideMove({oldPos.x + 6.f, 0.f, oldPos.z});
    low.update(kDt);
    const Vector3 dLow = low.position() - oldPos;
    CHECK(dLow.dot(dLow) > 1.f);
    const Vector3 vLow = p.getBodyLinearVelocity(propLow);
    CHECK(near(vLow.x, 0.f, 1e-4f));
    CHECK(near(vLow.y, 0.f, 1e-4f));
    CHECK(near(vLow.z, 0.f, 1e-4f));
    CHECK(low.pushContacts().empty());

    const Vector3 smallPos{966000.f, 0.f, 20.f};
    const auto propSmall = p.createBox({10.f, 10.f, 10.f}, {smallPos.x + 0.75f, 0.f, 100.f},
                                       core::math::Quaternion(), physics::MotionType::Dynamic,
                                       physics::Layer::Moving);
    if (propSmall == physics::INVALID_BODY) return;
    p.setBodyTakesMoverForce(propSmall, true);
    p.setBodyMass(propSmall, 10.f);
    p.setBodyLinearVelocity(propSmall, Vector3());
    p.setBodyMoverKickVelocity(propSmall, 250.f);

    DieselCharacterMover small;
    small.setHighQuality(true);
    small.setPushForce(0.0005f);
    small.setMass(80.f);
    small.setGravity(Vector3());
    small.setPosition(smallPos);
    small.resetSampling();
    small.collideMove({smallPos.x + 0.75f, 0.f, smallPos.z});
    small.update(kDt);
    const Vector3 dSmall = small.position() - smallPos;
    CHECK(dSmall.x > 0.5f);
    CHECK(dSmall.dot(dSmall) <= 1.f);
    const Vector3 vSmall = p.getBodyLinearVelocity(propSmall);
    CHECK(near(vSmall.x, 0.f, 1e-4f));
    CHECK(near(vSmall.y, 0.f, 1e-4f));
    CHECK(near(vSmall.z, 0.f, 1e-4f));
    CHECK(small.pushContacts().empty());
}

TEST_CASE(diesel_mover_push_records_flagged_static_body) {
    auto& p = phys();
    (void)p.drainMoverContactEvents();
    const float base = 968000.f;
    const auto blocker = p.createBox({10.f, 10.f, 10.f}, {base + 6.f, 0.f, 100.f},
                                     core::math::Quaternion(), physics::MotionType::Static,
                                     physics::Layer::Moving);
    if (blocker == physics::INVALID_BODY) return;
    p.setBodyTakesMoverForce(blocker, true);

    DieselCharacterMover m;
    m.setOwnerToken(777ull);
    m.setHighQuality(true);
    m.setPushForce(0.0005f);
    m.setMass(80.f);
    m.setGravity(Vector3());
    m.setPosition({base, 0.f, 20.f});
    m.resetSampling();
    m.collideMove({base + 6.f, 0.f, 20.f});
    m.update(kDt);
    const Vector3 delta = m.position() - Vector3{base, 0.f, 20.f};
    CHECK(delta.dot(delta) > 1.f);

    bool localRecord = false;
    for (const auto& c : m.pushContacts()) {
        if (c.body != blocker) continue;
        localRecord = true;
        CHECK_EQ(c.ownerToken, 777ull);
        CHECK(near(c.bodyVelocity.length(), 0.f, 1e-4f));
        CHECK(near(c.collisionVelocity.length(), 0.f, 1e-4f));
        CHECK(near(c.normal.x, 1.f, 0.01f));
        CHECK(near(c.normal.z, 0.f, 1e-4f));
    }
    CHECK(localRecord);

    bool globalRecord = false;
    for (const auto& c : p.drainMoverContactEvents()) {
        if (c.body == blocker && c.ownerToken == 777ull) globalRecord = true;
    }
    CHECK(globalRecord);
}

namespace {
    class PhysicsXmlSource final : public core::package::IPackageSource {
    public:
        explicit PhysicsXmlSource(std::string xml) : m_xml(std::move(xml)) {}
        core::package::PackageFormat format() const override {
            return core::package::PackageFormat::Directory;
        }
        bool exists(uint64_t, uint64_t) const override { return true; }
        bool has(uint64_t, uint64_t) const override { return true; }
        std::optional<core::package::AssetData> read(uint64_t, uint64_t) override {
            return core::package::AssetData(
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(m_xml.data()),
                                         m_xml.size()));
        }
        std::vector<core::package::AssetRef> findByExtension(uint64_t) const override {
            return {};
        }
        void load(uint64_t) override {}
        void unload(uint64_t) override {}
        bool loaded(uint64_t) const override { return true; }
        bool package_exists(uint64_t) const override { return true; }
    private:
        std::string m_xml;
    };
}

TEST_CASE(diesel_physics_settings_parse_mover_push_fields_with_inheritance) {
    const std::string xml = R"(<root>
      <body_templates>
        <template name="base_push">
          <properties pushed_by_mover="true" kick_velocity="25.5"
                      collision_script_filter="12.5" mover="callback"/>
        </template>
        <template name="child_push" template="base_push">
          <properties collision_force_from_mover="true"/>
        </template>
        <template name="plain_push">
          <properties pushed_by_mover="false" kick_velocity="0.5"/>
        </template>
        <template name="callback_off" template="base_push">
          <properties mover="rigidbody"/>
        </template>
      </body_templates>
    </root>)";
    core::manager::PackageManager packages(std::make_unique<PhysicsXmlSource>(xml));
    const auto& settings = diesel::dieselPhysicsSettings();

    const auto base = settings.templates.find("base_push");
    CHECK(base != settings.templates.end());
    if (base != settings.templates.end()) {
        CHECK_EQ(base->second.pushedByMover, 1);
        CHECK(base->second.kickVelocity == 25.5f);
        CHECK(base->second.collisionScriptFilterSpeed == 12.5f);
        CHECK(base->second.moverCallback);
    }
    const auto child = settings.templates.find("child_push");
    CHECK(child != settings.templates.end());
    if (child != settings.templates.end()) {
        CHECK_EQ(child->second.pushedByMover, 1);
        CHECK_EQ(child->second.collisionForceFromMover, 1);
        CHECK(child->second.kickVelocity == 25.5f);
        CHECK(child->second.collisionScriptFilterSpeed == 12.5f);
        CHECK(child->second.moverCallback);
    }
    const auto plain = settings.templates.find("plain_push");
    CHECK(plain != settings.templates.end());
    if (plain != settings.templates.end()) {
        CHECK_EQ(plain->second.pushedByMover, 0);
        CHECK(plain->second.kickVelocity == 0.5f);
        CHECK(!plain->second.moverCallback);
    }
    const auto off = settings.templates.find("callback_off");
    CHECK(off != settings.templates.end());
    if (off != settings.templates.end()) {
        CHECK(!off->second.moverCallback);
        CHECK_EQ(off->second.pushedByMover, 1);
    }
}

TEST_CASE(diesel_mover_warp_prediction_open_floor_and_guards) {
    auto& p = phys();
    const float base = 950000.f;
    const auto floor = p.createBox({800.f, 400.f, 10.f}, {base, 0.f, -10.f},
                                   core::math::Quaternion(), physics::MotionType::Static,
                                   physics::Layer::NonMoving);
    CHECK(floor != physics::INVALID_BODY);
    if (floor == physics::INVALID_BODY) return;

    DieselCharacterMover m;
    m.setPosition({base, 0.f, 0.f});
    m.resetSampling();
    for (int i = 0; i < 30; ++i) m.update(kDt);
    CHECK(m.standing());

    const Vector3 livePos = m.position();
    const Vector3 liveVel = m.velocity();
    const Vector3 liveControllerPos = m.controller().position();
    const bool liveStanding = m.standing();

    const auto warp = m.findWarpPosition(15, 0.2f, 350.f, 10.f,
                                         {base + 120.f, 0.f, 0.f});
    CHECK(warp.found);
    CHECK(near(warp.position.x, base + 120.f, 6.f));
    CHECK(std::fabs(warp.position.y) < 1.f);
    CHECK(warp.position.z > -2.f);
    CHECK(warp.position.z < 5.f);

    // Read-only guarantee: the live mover, controller and unit are untouched.
    CHECK(near(m.position().x, livePos.x, 1e-4f));
    CHECK(near(m.position().y, livePos.y, 1e-4f));
    CHECK(near(m.position().z, livePos.z, 1e-4f));
    CHECK(near(m.velocity().z, liveVel.z, 1e-4f));
    CHECK(near(m.controller().position().z, liveControllerPos.z, 1e-4f));
    CHECK_EQ(m.standing(), liveStanding);

    // A target more than 30 cm above the reachable floor must fail.
    const auto tooHigh = m.findWarpPosition(15, 0.2f, 350.f, 10.f,
                                            {base + 120.f, 0.f, 100.f});
    CHECK(!tooHigh.found);
    CHECK(tooHigh.position.z < 50.f);

    // max_iter/step_bias smoke.
    const auto single = m.findWarpPosition(1, 0.6f, 350.f, 10.f,
                                           {base + 100.f, 0.f, 0.f});
    CHECK(single.found);
    CHECK(near(single.position.x, base + 100.f, 6.f));
    CHECK(single.position.z > -2.f);
    CHECK(single.position.z < 5.f);

    const auto zeroIter = m.findWarpPosition(0, 0.2f, 350.f, 10.f,
                                             {base + 100.f, 0.f, 0.f});
    CHECK(!zeroIter.found);
}

TEST_CASE(diesel_mover_warp_jump_prediction_uses_jump_velocity_and_lands) {
    auto& p = phys();
    const float base = 960000.f;
    const auto floor = p.createBox({800.f, 400.f, 10.f}, {base, 0.f, -10.f},
                                   core::math::Quaternion(), physics::MotionType::Static,
                                   physics::Layer::NonMoving);
    CHECK(floor != physics::INVALID_BODY);
    if (floor == physics::INVALID_BODY) return;

    DieselCharacterMover m;
    m.setPosition({base, 0.f, 0.f});
    m.resetSampling();
    for (int i = 0; i < 30; ++i) m.update(kDt);
    CHECK(m.standing());
    const Vector3 livePos = m.position();

    // One upward step must carry the candidate above the floor (jump velocity was applied).
    const auto launch = m.findWarpJumpPosition(1, 0.2f, 350.f, {0.f, 0.f, 470.f},
                                               {base, 0.f, 0.f});
    CHECK(!launch.found);
    CHECK(launch.position.z > 20.f);

    // Enough iterations land on the floor near the target.
    const auto landed = m.findWarpJumpPosition(8, 0.2f, 350.f, {0.f, 0.f, 470.f},
                                               {base + 100.f, 0.f, 0.f});
    CHECK(landed.found);
    CHECK(near(landed.position.x, base + 100.f, 6.f));
    CHECK(landed.position.z > -2.f);
    CHECK(landed.position.z < 5.f);

    // Target above the flight ceiling >30 cm stays rejected by the z acceptance guard.
    const auto tooHigh = m.findWarpJumpPosition(8, 0.2f, 350.f, {0.f, 0.f, 470.f},
                                                {base + 100.f, 0.f, 100.f});
    CHECK(!tooHigh.found);

    CHECK(near(m.position().x, livePos.x, 1e-4f));
    CHECK(near(m.position().z, livePos.z, 1e-4f));
    CHECK(m.standing());
}
