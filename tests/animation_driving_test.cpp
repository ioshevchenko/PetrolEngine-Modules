#include "test_main.hpp"
#include "world/AnimationDriving.hpp"
#include "world/AnimationMotion.hpp"
#include "world/Animation/AnimationController.hpp"
#include "core/Math/Hash64.hpp"

#include <cmath>

namespace {
// Yaw-only quaternion, the only rotation a walking character's root track produces.
core::math::Quaternion yaw(float degrees) {
    const float half = degrees * 3.14159265358979f / 360.f;
    return {0.f, 0.f, std::sin(half), std::cos(half)};
}
} // namespace

TEST_CASE(animation_driving_carries_the_unit_along_the_root_track) {
    // The failure this reproduces: an AI told to run to a marker plays the run act on the spot,
    // because set_driving("animation") never moved anything.
    const auto out = world::applyAnimationDriving(world::DrivingMode::Animation,
                                                  {100.f, 200.f, 0.f},
                                                  core::math::Quaternion::identity(),
                                                  {0.f, 12.f, 0.f},
                                                  core::math::Quaternion::identity());
    CHECK(std::fabs(out.position.x - 100.f) < 0.001f);
    CHECK(std::fabs(out.position.y - 212.f) < 0.001f);
    CHECK(std::fabs(out.position.z - 0.f) < 0.001f);
}

TEST_CASE(animation_driving_applies_the_world_delta_without_a_second_rotation) {
    // Pass 8b: the controller already hands over a WORLD delta (unit rotation applied once; the
    // consumer adds cached position + d). Driving must not rotate it again; the old version of
    // this test fed a local delta and expected the rotation here, which was the double-rotation bug.
    const auto out = world::applyAnimationDriving(world::DrivingMode::Animation,
                                                  {0.f, 0.f, 0.f},
                                                  yaw(90.f),
                                                  {-10.f, 0.f, 0.f},
                                                  core::math::Quaternion::identity());
    CHECK(std::fabs(out.position.x + 10.f) < 0.001f);
    CHECK(std::fabs(out.position.y) < 0.001f);
}

TEST_CASE(animation_driving_composes_the_root_rotation_onto_the_unit) {
    const auto out = world::applyAnimationDriving(world::DrivingMode::Animation,
                                                  {0.f, 0.f, 0.f},
                                                  yaw(90.f),
                                                  {0.f, 0.f, 0.f},
                                                  yaw(90.f));
    const core::math::Vector3 forward = out.rotation.rotate({0.f, 1.f, 0.f});
    CHECK(std::fabs(forward.x) < 0.001f);
    CHECK(std::fabs(forward.y + 1.f) < 0.001f);   // 180 degrees total
}

TEST_CASE(animation_driving_leaves_script_driven_units_alone) {
    // Lua owns the transform in "script" mode (every walking cop and civilian); folding root motion
    // in on top of movement():set_position would double every step.
    const auto out = world::applyAnimationDriving(world::DrivingMode::Script,
                                                  {5.f, 6.f, 7.f},
                                                  core::math::Quaternion::identity(),
                                                  {0.f, 12.f, 0.f},
                                                  yaw(45.f));
    CHECK(out.position.x == 5.f);
    CHECK(out.position.y == 6.f);
    CHECK(out.position.z == 7.f);
    CHECK(out.rotation.w == 1.f);
}

TEST_CASE(animation_driving_mode_names_match_the_native_setter) {
    CHECK(world::parseDrivingMode("animation", world::DrivingMode::Script) == world::DrivingMode::Animation);
    CHECK(world::parseDrivingMode("script", world::DrivingMode::Animation) == world::DrivingMode::Script);
    CHECK(world::parseDrivingMode("orientation_object", world::DrivingMode::Script)
          == world::DrivingMode::OrientationObject);
    // Unrecognized names fall through without changing the stored driving mode.
    CHECK(world::parseDrivingMode("mover", world::DrivingMode::Animation) == world::DrivingMode::Animation);
    // Unit:driving() getter reports the stored mode back as a string.
    CHECK(world::drivingModeName(world::DrivingMode::Animation) == "animation");
    CHECK(world::drivingModeName(world::DrivingMode::Script) == "script");
    CHECK(world::drivingModeName(world::DrivingMode::OrientationObject) == "orientation_object");
}

TEST_CASE(animation_driving_orientation_object_follows_the_orientation_node_not_root_track) {
    // Port equivalence for native mode 2: public GameObject position/rotation already read and write
    // through orientation_object, so the animation root track must NOT also move the unit. The
    // transform stays exactly where Lua put it; the native snap-to-orientation-object is already
    // represented by the orientation-object-backed public transform.
    const auto out = world::applyAnimationDriving(world::DrivingMode::OrientationObject,
                                                  {12.f, -4.f, 30.f}, yaw(20.f),
                                                  {15.f, 7.f, 0.f}, yaw(35.f));
    CHECK(out.position.x == 12.f);
    CHECK(out.position.y == -4.f);
    CHECK(out.position.z == 30.f);
    CHECK(std::fabs(out.rotation.w - yaw(20.f).w) < 1e-6f);
}

// Spec S3: get_animation_delta_position returns the delta stored by the LAST evaluated frame and is
// NOT drained by reading; a zero-dt tick keeps it (stored only when dt > 0). Previously
// PetrolEngine drained an accumulated total.
TEST_CASE(animation_controller_root_delta_is_last_frame_and_non_draining) {
    using core::math::Hash64;
    world::animation::AnimationController controller;
    render::AnimationTrack root;
    root.boneNameHash = Hash64::hashString("root_point", 0);
    root.positionKeys = {{0.f, 0.f, 0.f, 0.f}, {1.f, 12.f, 0.f, 0.f}};
    root.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}, {1.f, 0.f, 0.f, 0.f, 1.f}};   // DELTA needs a rotation sample (X10)
    controller.machine().registerTestClip("rootmove", 0x5EED, 1.f, {root});
    const std::string xml =
        R"(<states><state name="p/rm" type="loop"><anim name="rootmove"/></state></states>)";
    controller.machine().loadStatesAssetBytes(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
    controller.machine().playState(Hash64::hashString("p/rm", 0));

    controller.update(0.3f);
    controller.update(0.2f);
    controller.update(0.2f);
    const auto last = controller.lastTickDeltaPosition();
    CHECK(last.x > 1.8f && last.x < 3.0f);                       // one 0.2 s frame of a 12/s clip
    const auto again = controller.lastTickDeltaPosition();
    CHECK((again - last).length() < 1e-6f);                       // reading does not drain
    controller.update(0.0f);
    CHECK((controller.lastTickDeltaPosition() - last).length() < 1e-6f);  // dt 0 keeps it
}

// Animation LOD: skipped frames still tick the states but leave the
// pose and the stored delta alone; the next evaluated frame stores the whole motion since the last
// evaluation together with the frame count (skipped + 1), and the Lua getters divide by it
// (position and rotation component-wise, not renormalised).
TEST_CASE(animation_controller_lod_skipped_frames_average_the_root_delta) {
    using core::math::Hash64;
    world::animation::AnimationController controller;
    render::AnimationTrack root;
    root.boneNameHash = Hash64::hashString("root_point", 0);
    root.positionKeys = {{0.f, 0.f, 0.f, 0.f}, {1.f, 100.f, 0.f, 0.f}};
    root.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}, {1.f, 0.f, 0.f, 0.f, 1.f}};   // DELTA needs a rotation sample (X10)
    controller.machine().registerTestClip("lodmove", 0x10D1, 1.f, {root});
    const std::string xml =
        R"(<states><state name="p/lod" type="loop"><anim name="lodmove"/></state></states>)";
    controller.machine().loadStatesAssetBytes(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
    controller.machine().playState(Hash64::hashString("p/lod", 0));

    controller.update(0.1f);
    const float x1 = controller.pose().root.px;
    controller.update(0.1f);                       // evaluated: one frame of motion
    const float x2 = controller.pose().root.px;
    const float oneFrame = controller.lastTickDeltaPosition().x;
    CHECK(controller.deltaFrameCount() == 1);
    CHECK(std::fabs(oneFrame - (x2 - x1)) < 1e-4f);
    CHECK(oneFrame > 0.f);
    controller.update(0.1f, false);
    controller.update(0.1f, false);
    CHECK(controller.pose().root.px == x2);                                   // pose held while skipped
    CHECK(controller.lastTickDeltaPosition().x == oneFrame);                  // delta held while skipped
    controller.update(0.1f, true);                 // three frames of motion since the last evaluation
    const float x5 = controller.pose().root.px;    // the state clock kept ticking: t = 0.5
    CHECK(controller.deltaFrameCount() == 3);
    CHECK(std::fabs(controller.lastTickDeltaPosition().x - (x5 - x2)) < 1e-4f);
    CHECK(std::fabs(controller.averagedDeltaPosition().x - (x5 - x2) / 3.f) < 1e-4f);
    CHECK(x5 - x2 > 2.f * oneFrame);
    const auto r = controller.averagedDeltaRotation();
    CHECK(std::fabs(r.w - 1.f / 3.f) < 1e-6f);     // identity / 3: not renormalised, like native
}

// ---- DELTA root path (spec S2/S3) --------------------------------------------------------------

namespace {
using core::math::Hash64;
constexpr float kPi = 3.14159265358979f;

render::AnimationTrack rootTrack(float x1, float yawEndDegrees, bool withRotation = true) {
    render::AnimationTrack t;
    t.boneNameHash = Hash64::hashString("root_point", 0);
    t.positionKeys = {{0.f, 0.f, 0.f, 0.f}, {1.f, x1, 0.f, 0.f}};
    if (withRotation) {
        const float h = yawEndDegrees * kPi / 360.f;
        t.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}, {1.f, 0.f, 0.f, std::sin(h), std::cos(h)}};
    }
    return t;
}

void loadXml(world::animation::AnimationController& c, const std::string& xml) {
    c.machine().loadStatesAssetBytes(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
}

float angleDegrees(const core::math::Quaternion& q) {
    return 2.f * std::acos(std::min(1.f, std::fabs(q.w))) * 180.f / kPi;
}
} // namespace

TEST_CASE(delta_root_loop_wraps_without_guards_and_loses_only_the_wrap_frame_tail) {
    world::animation::AnimationController c;
    const render::AnimationTrack tr = rootTrack(1000.f, 170.f);   // 1000 cm/cycle: far over 800 cm/s
    // Offsets rotate the delta by the accumulated cycle turn, so compare path LENGTHS.
    c.machine().registerTestClip("fast", 0xD101, 1.f, {tr});
    loadXml(c, R"(<states><state name="d/fast" type="loop"><anim name="fast"/></state></states>)");
    c.machine().playState(Hash64::hashString("d/fast", 0));

    // Expected per frame from the sampler: s(t) - s(t_prev); the wrap frame drops the previous
    // cycle's tail [t_old, length] and measures s(t_new) - s(0) (prevTime clamps to key 0).
    const float dt = 0.3f;
    double expectedTotal = 0.0, got = 0.0;
    float tPrev = 0.f;
    float maxTurn = 0.f;
    for (int frame = 1; frame <= 10; ++frame) {
        c.update(dt);
        const float traversal = dt * static_cast<float>(frame);
        const bool wrapped = std::floor(traversal + 1e-6f) > std::floor(traversal - dt + 1e-6f);
        const float tNew = traversal - std::floor(traversal + 1e-6f);
        const float tp = wrapped ? 0.f : tPrev;
        expectedTotal += render::sampleTrack(tr, tNew).px - render::sampleTrack(tr, tp).px;
        tPrev = tNew;
        got += c.lastTickDeltaPosition().length();
        maxTurn = std::max(maxTurn, angleDegrees(c.lastTickDeltaRotation()));
    }
    CHECK(std::fabs(got - expectedTotal) < 0.5);       // exact sampler arithmetic, no guard clamping
    CHECK(got > 2500.0);                               // three cycles of 1000 cm (minus three tails)
    CHECK(maxTurn < 80.f);                             // the 170 deg cycle turn never shows up as a jump
}

TEST_CASE(delta_root_wrap_frame_delta_is_sample_new_minus_sample_zero) {
    world::animation::AnimationController c;
    const render::AnimationTrack tr = rootTrack(10.f, 0.f);
    c.machine().registerTestClip("w", 0xD111, 1.f, {tr});
    loadXml(c, R"(<states><state name="d/w" type="loop"><anim name="w"/></state></states>)");
    c.machine().playState(Hash64::hashString("d/w", 0));
    c.update(0.4f); c.update(0.4f);                    // t = 0.8
    c.update(0.4f);                                    // wrap frame: 1.2 -> 0.2
    const float expected = render::sampleTrack(tr, 0.2f).px - render::sampleTrack(tr, 0.f).px;
    // The old provisional S3 formula (end - prev) + (cur - start) over-counts the dropped tail.
    const float provisional = (render::sampleTrack(tr, 1.f).px - render::sampleTrack(tr, 0.8f).px)
                              + (render::sampleTrack(tr, 0.2f).px - render::sampleTrack(tr, 0.f).px);
    CHECK(std::fabs(c.lastTickDeltaPosition().x - expected) < 1e-3f);
    CHECK(std::fabs(c.lastTickDeltaPosition().x - provisional) > 0.5f);
}

TEST_CASE(delta_root_ignores_fade_in_and_segment_fade_during_a_crossfade) {
    world::animation::AnimationController c;
    c.machine().setRootBlending(false);   // DELTA path: native only while set_root_blending(false)
    const render::AnimationTrack tr = rootTrack(10.f, 0.f);
    c.machine().registerTestClip("ca", 0xD121, 1.f, {tr});
    c.machine().registerTestClip("cb", 0xD122, 1.f, {tr});
    loadXml(c, R"(<states>
        <state name="d/a" type="loop"><anim name="ca"/></state>
        <state name="d/b" type="loop"><anim name="cb"/><from name="d/a" blend="120"/></state>
    </states>)");
    c.machine().playState(Hash64::hashString("d/a", 0));
    c.update(0.3f);
    c.machine().playState(Hash64::hashString("d/b", 0));   // 120 ticks (2 s): fade-in is ~0 at first
    c.update(0.1f);
    // Both controllers keep full DELTA weight (no fade-in): the segment sums dA + dB (not
    // normalised across controllers).
    const float dA = render::sampleTrack(tr, 0.4f).px - render::sampleTrack(tr, 0.3f).px;
    const float dB = render::sampleTrack(tr, 0.1f).px - render::sampleTrack(tr, 0.f).px;
    CHECK(std::fabs(c.lastTickDeltaPosition().x - (dA + dB)) < 1e-3f);
}

TEST_CASE(delta_root_normalises_partial_weight_by_one_minus_remaining) {
    world::animation::AnimationController c;
    c.machine().setRootBlending(false);   // DELTA path: native only while set_root_blending(false)
    const render::AnimationTrack tr = rootTrack(10.f, 0.f);
    c.machine().registerTestClip("half", 0xD131, 1.f, {tr});
    auto mask = std::make_shared<render::BoneMask>();
    mask->weights[Hash64::hashString("root_point", 0)] = 0.5f;
    c.machine().registerTestBlendSet("half", mask);
    loadXml(c, R"(<states><state name="d/h" type="loop"><anim name="half" blend_set="half"/></state></states>)");
    c.machine().playState(Hash64::hashString("d/h", 0));
    c.update(0.2f);
    c.update(0.2f);
    // cw = 0.5, inner = 0.5, w = 0.5: acc = w * cw * d = 0.25 d; remaining = 0.5; acc / (1 - 0.5)
    // = 0.5 d. The controller weight still scales the delta (not normalised per controller), but the
    // segment budget is divided out: w itself does not shrink the motion a second time.
    const float full = render::sampleTrack(tr, 0.4f).px - render::sampleTrack(tr, 0.2f).px;
    CHECK(std::fabs(c.lastTickDeltaPosition().x - 0.5f * full) < 1e-3f);
}

TEST_CASE(delta_root_remaining_only_drops_on_a_rotation_sample) {
    // Upper segment: position-only root (its rotation sample fails) -> `remaining` stays 1, so the
    // base segment still gets a full budget: result = dUpper + dBase (not just the upper delta).
    world::animation::AnimationController c;
    c.machine().setRootBlending(false);   // DELTA path: native only while set_root_blending(false)
    const render::AnimationTrack full = rootTrack(10.f, 0.f);
    const render::AnimationTrack posOnly = rootTrack(20.f, 0.f, false);
    c.machine().registerTestClip("base", 0xD141, 1.f, {full});
    c.machine().registerTestClip("up", 0xD142, 1.f, {posOnly});
    loadXml(c, R"(<states>
        <state name="d/base" type="loop" segment="base"><anim name="base"/></state>
        <state name="d/up" type="loop" segment="upper"><anim name="up"/></state>
    </states>)");
    c.machine().playState(Hash64::hashString("d/base", 0));
    c.machine().playState(Hash64::hashString("d/up", 0));
    c.update(0.2f);
    const float dBase = render::sampleTrack(full, 0.2f).px - render::sampleTrack(full, 0.f).px;
    const float dUp = render::sampleTrack(posOnly, 0.2f).px - render::sampleTrack(posOnly, 0.f).px;
    CHECK(std::fabs(c.lastTickDeltaPosition().x - (dBase + dUp)) < 1e-3f);
}

TEST_CASE(delta_root_without_any_rotation_sample_produces_no_result) {
    world::animation::AnimationController c;
    c.machine().setRootBlending(false);   // DELTA path: native only while set_root_blending(false)
    const render::AnimationTrack posOnly = rootTrack(20.f, 0.f, false);
    c.machine().registerTestClip("po", 0xD151, 1.f, {posOnly});
    loadXml(c, R"(<states><state name="d/po" type="loop"><anim name="po"/></state></states>)");
    c.machine().playState(Hash64::hashString("d/po", 0));
    c.update(0.2f);
    CHECK(c.lastTickDeltaPosition().length() == 0.f);      // X10: output only "if any rotation"
    CHECK(!c.pose().root.hasPosition);
}

TEST_CASE(delta_root_skips_a_segment_whose_weights_are_all_zero) {
    world::animation::AnimationController c;
    const render::AnimationTrack full = rootTrack(10.f, 0.f);
    const render::AnimationTrack up = rootTrack(50.f, 0.f);
    c.machine().registerTestClip("base", 0xD161, 1.f, {full});
    c.machine().registerTestClip("up", 0xD162, 1.f, {up});
    loadXml(c, R"(<states>
        <state name="d/base" type="loop" segment="base"><anim name="base"/></state>
        <state name="d/up" type="mixloop" segment="upper"><anim name="up" weight="unset_param"/></state>
    </states>)");
    c.machine().playState(Hash64::hashString("d/base", 0));
    c.machine().playState(Hash64::hashString("d/up", 0));
    c.update(0.2f);
    const float dBase = render::sampleTrack(full, 0.2f).px - render::sampleTrack(full, 0.f).px;
    CHECK(std::fabs(c.lastTickDeltaPosition().x - dBase) < 1e-3f);
}

// ---- Pass 8b: world-frame delta and per-step controller realignment ---------------------------

namespace {
core::math::Quaternion clipQuat(const render::AnimationTrack& tr, float t) {
    const auto s = render::sampleTrack(tr, t);
    return {static_cast<float>(s.qx), static_cast<float>(s.qy), static_cast<float>(s.qz), static_cast<float>(s.qw)};
}
core::math::Quaternion conjugate(const core::math::Quaternion& q) { return {-q.x, -q.y, -q.z, q.w}; }
}

// A 90 degree cycle turn plus forward motion, unit yawed arbitrarily: each step's body-frame delta is
// conj(R_clip(tPrev)) * dp (the root rotation cancels thanks to the per-step realign), the unit consumes
// R_unit * body once, and driving then carries it along its own facing. Wrap frames are skipped (the wrap
// offset A*Offset is covered by the stateinstance tests).
TEST_CASE(delta_root_driving_follows_the_unit_facing_without_double_yaw) {
    world::animation::AnimationController c;
    const render::AnimationTrack tr = rootTrack(100.f, 90.f);
    c.machine().registerTestClip("turn", 0xD201, 1.f, {tr});
    loadXml(c, R"(<states><state name="d/t" type="loop"><anim name="turn"/></state></states>)");
    c.machine().playState(Hash64::hashString("d/t", 0));

    core::math::Vector3 pos{5.f, -3.f, 0.f};
    core::math::Quaternion rot = yaw(37.f);
    const float dt = 0.3f;
    float tPrev = 0.f;
    int checked = 0;
    for (int frame = 1; frame <= 14; ++frame) {
        const core::math::Quaternion rotBefore = rot;
        c.update(dt, true, rotBefore);
        const float traversal = dt * static_cast<float>(frame);
        const bool wrapped = std::floor(traversal + 1e-6f) > std::floor(traversal - dt + 1e-6f);
        const float tNew = traversal - std::floor(traversal + 1e-6f);
        if (!wrapped) {
            const float dp = static_cast<float>(render::sampleTrack(tr, tNew).px - render::sampleTrack(tr, tPrev).px);
            const core::math::Vector3 expected = rotBefore.rotate(conjugate(clipQuat(tr, tPrev)).rotate({dp, 0.f, 0.f}));
            CHECK((c.lastTickDeltaPosition() - expected).length() < 0.02f);
            ++checked;
        }
        tPrev = tNew;
        const auto driven = world::applyAnimationDriving(world::DrivingMode::Animation, pos, rot,
                                                         c.lastTickDeltaPosition(), c.lastTickDeltaRotation());
        pos = driven.position;
        rot = driven.rotation;
    }
    CHECK(checked >= 9);
}

TEST_CASE(delta_root_getter_returns_the_world_delta_for_a_rotated_unit) {
    world::animation::AnimationController c;
    const render::AnimationTrack tr = rootTrack(10.f, 0.f);
    c.machine().registerTestClip("g", 0xD211, 1.f, {tr});
    loadXml(c, R"(<states><state name="d/g" type="loop"><anim name="g"/></state></states>)");
    c.machine().playState(Hash64::hashString("d/g", 0));
    c.update(0.2f, true, yaw(90.f));
    const float d = render::sampleTrack(tr, 0.2f).px - render::sampleTrack(tr, 0.f).px;
    const auto g = c.averagedDeltaPosition();
    CHECK(std::fabs(g.x) < 1e-3f);
    CHECK(std::fabs(g.y - d) < 1e-3f);         // local +X of a unit yawed 90 degrees is world +Y
    CHECK((c.lastTickDeltaPosition() - g).length() < 1e-6f);
}

TEST_CASE(delta_root_unblended_single_controller_matches_the_sampler_for_an_unrotated_unit) {
    world::animation::AnimationController c;
    const render::AnimationTrack tr = rootTrack(10.f, 0.f);
    c.machine().registerTestClip("u", 0xD221, 1.f, {tr});
    loadXml(c, R"(<states><state name="d/u" type="loop"><anim name="u"/></state></states>)");
    c.machine().playState(Hash64::hashString("d/u", 0));
    c.update(0.2f);
    c.update(0.3f);
    const float d = render::sampleTrack(tr, 0.5f).px - render::sampleTrack(tr, 0.2f).px;
    CHECK(std::fabs(c.lastTickDeltaPosition().x - d) < 1e-3f);
    CHECK(std::fabs(c.lastTickDeltaPosition().y) < 1e-5f);
}

// Per-step realign across a crossfade: controllers with different root rotations contribute
// conj(R_clip_i(tPrev_i)) * dp_i each (the root frame R_root cancels in the body frame).
TEST_CASE(delta_root_crossfade_realigns_each_controller_every_step) {
    world::animation::AnimationController c;
    c.machine().setRootBlending(false);   // DELTA path: native only while set_root_blending(false)
    const render::AnimationTrack ta = rootTrack(10.f, 90.f);
    const render::AnimationTrack tb = rootTrack(20.f, -60.f);
    c.machine().registerTestClip("xa", 0xD231, 1.f, {ta});
    c.machine().registerTestClip("xb", 0xD232, 1.f, {tb});
    loadXml(c, R"(<states>
        <state name="d/a" type="loop"><anim name="xa"/></state>
        <state name="d/b" type="loop"><anim name="xb"/><from name="d/a" blend="120"/></state>
    </states>)");
    c.machine().playState(Hash64::hashString("d/a", 0));
    c.update(0.3f);
    c.machine().playState(Hash64::hashString("d/b", 0));
    float tA = 0.3f, tB = 0.f;
    for (int k = 0; k < 4; ++k) {
        c.update(0.1f);
        const float dpA = static_cast<float>(render::sampleTrack(ta, tA + 0.1f).px - render::sampleTrack(ta, tA).px);
        const float dpB = static_cast<float>(render::sampleTrack(tb, tB + 0.1f).px - render::sampleTrack(tb, tB).px);
        const core::math::Vector3 expected = conjugate(clipQuat(ta, tA)).rotate({dpA, 0.f, 0.f})
                                           + conjugate(clipQuat(tb, tB)).rotate({dpB, 0.f, 0.f});
        CHECK((c.lastTickDeltaPosition() - expected).length() < 0.02f);
        tA += 0.1f; tB += 0.1f;
    }
}

// ---- animation LOD decision ------------------------------------------------------------------------

#include "world/Animation/AnimationLod.hpp"

TEST_CASE(animation_lod_defaults_match_the_x86_unit_constructor) {
    const world::animation::AnimationLod lod;
    CHECK(lod.counter == 0 && lod.period == 3);
    CHECK(lod.nearDistance == 500.f && lod.radius == 500.f && lod.farDistance == 10000.f);
}

TEST_CASE(animation_lod_far_unit_evaluates_every_period_th_frame) {
    world::animation::AnimationLod lod;   // period 3
    const auto invisible = [] { return false; };
    const auto notCulled = [] { return false; };
    bool seq[6];
    for (bool& s : seq) s = world::animation::animationLodShouldEvaluate(lod, 20000.f, invisible, notCulled);
    CHECK(!seq[0] && !seq[1] && seq[2] && !seq[3] && !seq[4] && seq[5]);
    CHECK(lod.counter == 0);
}

TEST_CASE(animation_lod_near_unit_always_evaluates_and_leaves_the_counter_alone) {
    world::animation::AnimationLod lod;
    lod.counter = 1;
    bool visibleAsked = false;
    for (int i = 0; i < 5; ++i)
        CHECK(world::animation::animationLodShouldEvaluate(
            lod, 100.f, [&] { visibleAsked = true; return false; }, [] { return false; }));
    CHECK(lod.counter == 1);
    CHECK(!visibleAsked);                 // d < near short-circuits the visibility test
}

TEST_CASE(animation_lod_mid_range_needs_visibility_and_a_non_culled_unit) {
    world::animation::AnimationLod lod;   // near 500, far 10000, period 3
    CHECK(world::animation::animationLodShouldEvaluate(lod, 2000.f, [] { return true; }, [] { return false; }));
    CHECK(lod.counter == 0);
    // Visible but culled -> falls through to the counter.
    CHECK(!world::animation::animationLodShouldEvaluate(lod, 2000.f, [] { return true; }, [] { return true; }));
    CHECK(lod.counter == 1);
    // Culled even when near.
    CHECK(!world::animation::animationLodShouldEvaluate(lod, 10.f, [] { return true; }, [] { return true; }));
    CHECK(lod.counter == 2);
}

TEST_CASE(animation_lod_non_positive_period_is_guarded_as_one) {
    world::animation::AnimationLod lod;
    lod.period = 0;                       // native would divide by zero; treated as 1
    for (int i = 0; i < 3; ++i)
        CHECK(world::animation::animationLodShouldEvaluate(lod, 99999.f, [] { return false; }, [] { return false; }));
    CHECK(lod.counter == 0);
    lod.period = -4;
    CHECK(world::animation::animationLodShouldEvaluate(lod, 99999.f, [] { return false; }, [] { return false; }));
}

// ---- animation->ragdoll transition velocity seeding (AnimationMotion.hpp) ---------------------

TEST_CASE(ragdoll_transition_linear_velocity_is_the_world_displacement_over_dt) {
    world::AnimationBodyVelocity v;
    const bool ok = world::computeAnimationBodyVelocity(
        {100.f, 0.f, 0.f}, core::math::Quaternion::identity(),
        {160.f, 0.f, 0.f}, core::math::Quaternion::identity(), 0.2f, v);
    CHECK(ok);
    CHECK(std::fabs(v.linear.x - 300.f) < 1e-3f);       // 60 cm / 0.2 s = 300 cm/s
    CHECK(std::fabs(v.linear.y) < 1e-4f);
    CHECK(std::fabs(v.linear.z) < 1e-4f);
    CHECK(std::fabs(v.angular.x) < 1e-4f);
    CHECK(std::fabs(v.angular.y) < 1e-4f);
    CHECK(std::fabs(v.angular.z) < 1e-4f);
}

TEST_CASE(ragdoll_transition_angular_velocity_is_native_2sin_theta_half_over_dt) {
    // delta = normalize(curr * inv(prev)); omega = delta.xyz * (2 / dt)
    // when |w| < 0.9999. A 90-degree yaw has xyz.z = sin(45 deg) = sqrt(2)/2 -> sqrt(2)/dt.
    const float dt = 0.5f;
    const auto q = yaw(90.f);
    world::AnimationBodyVelocity v;
    const bool ok = world::computeAnimationBodyVelocity(
        {0.f, 0.f, 0.f}, core::math::Quaternion::identity(),
        {0.f, 0.f, 0.f}, q, dt, v);
    CHECK(ok);
    const float expected = std::sqrt(2.f) / dt;
    CHECK(v.hasAngular);
    CHECK(std::fabs(v.angular.x) < 1e-4f);
    CHECK(std::fabs(v.angular.y) < 1e-4f);
    CHECK(std::fabs(v.angular.z - expected) < 1e-3f);

    // q and -q are the same rotation; native normalizes delta but does not flip hemispheres, so
    // delta is -identity, |w| = 1 fails the 0.9999 threshold and angular stays unset.
    const core::math::Quaternion negQ{-q.x, -q.y, -q.z, -q.w};
    world::AnimationBodyVelocity vNeg;
    CHECK(world::computeAnimationBodyVelocity({0.f, 0.f, 0.f}, q,
                                              {0.f, 0.f, 0.f}, negQ, dt, vNeg));
    CHECK(!vNeg.hasAngular);
    CHECK(std::fabs(vNeg.angular.z) < 1e-3f);

    // Small rotation under the ~1.62 deg threshold also leaves angular unset.
    world::AnimationBodyVelocity vSmall;
    CHECK(world::computeAnimationBodyVelocity({0.f, 0.f, 0.f}, core::math::Quaternion::identity(),
                                              {0.f, 0.f, 0.f}, yaw(1.f), 1.f / 60.f, vSmall));
    CHECK(!vSmall.hasAngular);
}

TEST_CASE(ragdoll_transition_tracker_native_history_and_first_frame) {
    world::AnimationMotionTracker tracker;
    tracker.sample({10.f, 20.f, 30.f}, yaw(10.f), 0.1f);   // baseline
    CHECK(tracker.hasSample);
    world::AnimationBodyVelocity v;
    CHECK(tracker.computeVelocity(v));                     // dt valid; linear (0) and angular unset
    CHECK(std::fabs(v.linear.x) < 1e-5f);
    CHECK(!v.hasAngular);

    // A fresh dynamic prop never sampled has no history and cannot seed a velocity.
    world::AnimationMotionTracker fresh;
    CHECK(!fresh.computeVelocity(v));
    CHECK(!fresh.hasSample);

    // Non-positive dt stores the new pose but leaves savedDt 0 so transfer is suppressed.
    tracker.sample({20.f, 20.f, 30.f}, yaw(10.f), 0.f);
    CHECK(std::fabs(tracker.currentPos.x - 20.f) < 1e-5f);
    CHECK(std::fabs(tracker.previousPos.x - 10.f) < 1e-5f);
    CHECK(!tracker.computeVelocity(v));
}

TEST_CASE(ragdoll_transition_tracker_samples_current_previous_and_refreshes_current) {
    world::AnimationMotionTracker tracker;
    tracker.sample({0.f, 0.f, 0.f}, core::math::Quaternion::identity(), 0.1f);
    tracker.sample({10.f, 0.f, 0.f}, core::math::Quaternion::identity(), 0.1f);
    world::AnimationBodyVelocity v;
    CHECK(tracker.computeVelocity(v));
    CHECK(std::fabs(v.linear.x - 100.f) < 1e-3f);
    CHECK(std::fabs(tracker.sampleDt - 0.1f) < 1e-6f);

    // Next frame shifts old current into previous.
    tracker.sample({25.f, 0.f, 0.f}, core::math::Quaternion::identity(), 0.1f);
    CHECK(tracker.computeVelocity(v));
    CHECK(std::fabs(v.linear.x - 150.f) < 1e-3f);

    // Post-enable refresh replaces current only; previous and saved dt stay untouched.
    tracker.refreshCurrent({40.f, 0.f, 0.f}, core::math::Quaternion::identity());
    CHECK(std::fabs(tracker.currentPos.x - 40.f) < 1e-5f);
    CHECK(std::fabs(tracker.previousPos.x - 10.f) < 1e-5f);
    CHECK(std::fabs(tracker.sampleDt - 0.1f) < 1e-6f);
    tracker.sample({50.f, 0.f, 0.f}, core::math::Quaternion::identity(), 0.1f);
    CHECK(tracker.computeVelocity(v));
    CHECK(std::fabs(v.linear.x - 100.f) < 1e-3f);   // refresh current 40; next sample prev=40, curr=50
}

