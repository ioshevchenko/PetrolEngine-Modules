#include "test_main.hpp"
#include "world/Animation/AnimationController.hpp"
#include "render/AnimationStateMachine.hpp"
#include "core/Math/Hash64.hpp"

#include <cmath>
#include <optional>
#include <string>
#include <vector>

// Pass-13 composite completion (spec S2.1): root_blending default, group flags from
// the animatable set, per-controller rotation sign alignment, governing-segment blend, BoneMask rows.

namespace {
using core::math::Hash64;
using render::AnimationStateMachine;

uint64_t H(const char* s) { return Hash64::hashString(s, 0); }

// Exactly linear position x0 -> x1 over the 1 s clip: the sampler is Catmull-Rom with flat end
// tangents, so the keys are padded one step outside [0, 1] (collinear, uniformly spaced).
render::AnimationTrack linearTrack(const char* bone, float x1, float x0 = 0.f) {
    render::AnimationTrack t;
    t.boneNameHash = H(bone);
    for (int k = -1; k <= 11; ++k) {
        const float time = static_cast<float>(k) * 0.1f;
        t.positionKeys.push_back({time, x0 + (x1 - x0) * time, 0.f, 0.f});
    }
    t.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}};   // constant identity
    return t;
}

void loadXml(world::animation::AnimationController& c, const std::string& xml) {
    c.machine().loadStatesAssetBytes(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
}

std::vector<uint8_t> bytesOf(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

// Walk (100 cm/s) -> run (300 cm/s) crossfade of 1 s (30 authored frames at 30 fps) after 0.3 s of walk;
// returns the root speed (cm/s) measured over the next `dt`.
float crossfadeSpeed(bool rootBlending, float dt) {
    world::animation::AnimationController c;
    c.machine().setRootBlending(rootBlending);
    c.machine().registerTestClip("walk", 0xC0F101, 1.f, {linearTrack("root_point", 100.f)});
    c.machine().registerTestClip("run", 0xC0F102, 1.f, {linearTrack("root_point", 300.f)});
    loadXml(c, R"(<states>
        <state name="x/walk" type="loop"><anim name="walk"/></state>
        <state name="x/run" type="loop"><anim name="run"/><from name="x/walk" blend="30"/></state>
    </states>)");
    c.machine().playState(H("x/walk"));
    c.update(0.3f);
    c.machine().playState(H("x/run"));
    c.update(dt);
    return c.lastTickDeltaPosition().x / dt;
}

const render::BlendedBonePose* findBone(const render::PoseFrame& pose, const char* name) {
    for (const auto& p : pose.bones) if (p.boneNameHash == H(name)) return &p;
    return nullptr;
}

// Registers `defXml` as the .animation_def of `defPath` (and optionally a machine + states file)
// for the lifetime of the object.
struct DefReader {
    explicit DefReader(uint64_t defPath, std::string defXml, std::string machineXml = {},
                       uint64_t machinePath = 0, std::string statesXml = {}, uint64_t statesPath = 0) {
        AnimationStateMachine::setResourceReaderForTest(
            [=](uint64_t path, animation::AnimationAssetKind kind) -> std::optional<std::vector<uint8_t>> {
                if (path == defPath && kind == animation::AnimationAssetKind::Definition)
                    return bytesOf(defXml);
                if (machinePath && path == machinePath && kind == animation::AnimationAssetKind::StateMachine)
                    return bytesOf(machineXml);
                if (statesPath && path == statesPath && kind == animation::AnimationAssetKind::States)
                    return bytesOf(statesXml);
                if (kind == animation::AnimationAssetKind::Subset
                    && ((statesPath && path == statesPath) || (machinePath && path == machinePath)))
                    return bytesOf("<xml/>");
                return std::nullopt;
            });
    }
    ~DefReader() { AnimationStateMachine::setResourceReaderForTest({}); }
};
} // namespace

TEST_CASE(root_blending_defaults_to_true) {
    AnimationStateMachine sm;
    CHECK(sm.rootBlending());
    sm.setRootBlending(false);
    CHECK(!sm.rootBlending());
}

TEST_CASE(root_blending_on_crossfade_root_speed_is_the_fade_weighted_average) {
    // t = 0.25 of a 1 s crossfade: fade-ins 0.84375 (old) / 0.15625 (new) -> 84.375 + 46.875.
    CHECK(std::fabs(crossfadeSpeed(true, 0.25f) - 131.25f) < 0.05f);
    // t = 0.5: 0.5 / 0.5 -> 200.
    CHECK(std::fabs(crossfadeSpeed(true, 0.5f) - 200.f) < 0.05f);
}

TEST_CASE(root_blending_off_delta_path_sums_both_crossfade_deltas) {
    CHECK(std::fabs(crossfadeSpeed(false, 0.25f) - 400.f) < 0.05f);
    CHECK(std::fabs(crossfadeSpeed(false, 0.5f) - 400.f) < 0.05f);
}

TEST_CASE(root_blending_mix_with_raw_weights_one_and_one) {
    for (const bool on : {true, false}) {
        world::animation::AnimationController c;
        c.machine().setRootBlending(on);
        c.machine().registerTestClip("m1", 0xC0F111, 1.f, {linearTrack("root_point", 100.f)});
        c.machine().registerTestClip("m2", 0xC0F112, 1.f, {linearTrack("root_point", 300.f)});
        loadXml(c, R"(<states><state name="x/mix" type="mixloop"><anim name="m1"/><anim name="m2"/></state></states>)");
        c.machine().playState(H("x/mix"));
        c.update(0.1f);
        c.update(0.1f);
        const float speed = c.lastTickDeltaPosition().x / 0.1f;
        CHECK(std::fabs(speed - (on ? 200.f : 400.f)) < 0.05f);   // inner clamped to 1; DELTA sums
    }
}

TEST_CASE(root_blending_single_settled_controller_is_the_same_in_both_modes) {
    float speeds[2];
    int i = 0;
    for (const bool on : {true, false}) {
        world::animation::AnimationController c;
        c.machine().setRootBlending(on);
        c.machine().registerTestClip("s1", 0xC0F121, 1.f, {linearTrack("root_point", 120.f)});
        loadXml(c, R"(<states><state name="x/s" type="loop"><anim name="s1"/></state></states>)");
        c.machine().playState(H("x/s"));
        c.update(0.1f);
        c.update(0.2f);
        speeds[i++] = c.lastTickDeltaPosition().x / 0.2f;
    }
    CHECK(std::fabs(speeds[0] - 120.f) < 0.05f);
    CHECK(std::fabs(speeds[0] - speeds[1]) < 1e-3f);
}

TEST_CASE(root_blending_normal_path_normalises_a_partial_mask_weight) {
    // NORMAL: a root group masked to 0.5 still moves the full distance (normalised by used weight).
    world::animation::AnimationController c;
    c.machine().registerTestClip("half", 0xC0F131, 1.f, {linearTrack("root_point", 100.f)});
    auto mask = std::make_shared<render::BoneMask>();
    mask->weights[H("root_point")] = 0.5f;
    c.machine().registerTestBlendSet("half", mask);
    loadXml(c, R"(<states><state name="x/h" type="loop"><anim name="half" blend_set="half"/></state></states>)");
    c.machine().playState(H("x/h"));
    c.update(0.2f);
    c.update(0.2f);
    CHECK(std::fabs(c.lastTickDeltaPosition().x - 20.f) < 0.01f);
}

TEST_CASE(group_flag_rp_root_with_alignment_gets_root_motion) {
    const uint64_t defPath = H("tests/composite/rp_car_def");
    DefReader reader(defPath, R"(<xml><animatable_set name="car">
        <bone name="rp_anim_car" root="true" alignment="true" alias="root all"/>
        <bone name="wheel" alias="all"/>
    </animatable_set></xml>)");
    world::animation::AnimationController c;
    c.machine().setAnimationDefScope(defPath);
    c.machine().registerTestClip("car", 0xC0F201, 1.f, {linearTrack("rp_anim_car", 100.f)});
    loadXml(c, R"(<states><state name="x/car" type="loop"><anim name="car"/></state></states>)");
    c.machine().playState(H("x/car"));
    CHECK(c.machine().rootBoneHash() == H("rp_anim_car"));
    c.update(0.1f);
    c.update(0.2f);
    CHECK(std::fabs(c.lastTickDeltaPosition().x - 20.f) < 0.01f);
    CHECK(c.pose().root.hasPosition);
    CHECK(findBone(c.pose(), "rp_anim_car") == nullptr);   // split out as the root
}

TEST_CASE(group_flag_without_definition_keeps_root_point) {
    world::animation::AnimationController c;
    c.machine().registerTestClip("car", 0xC0F202, 1.f, {linearTrack("rp_anim_car", 100.f)});
    loadXml(c, R"(<states><state name="x/car" type="loop"><anim name="car"/></state></states>)");
    c.machine().playState(H("x/car"));
    c.update(0.1f);
    c.update(0.2f);
    CHECK(c.machine().rootBoneHash() == H("root_point"));
    CHECK(c.lastTickDeltaPosition().length() == 0.f);   // an rp_* track is a plain bone without a def
}

TEST_CASE(group_flag_every_root_bone_is_flagged_and_last_alignment_wins) {
    const uint64_t defPath = H("tests/composite/two_roots_def");
    DefReader reader(defPath, R"(<xml><animatable_set name="s">
        <bone name="root_point" root="true" alignment="true"/>
        <bone name="rp_b" root="true"/>
        <bone name="rp_c" alignment="true"/>
        <bone name="Hips"/>
    </animatable_set></xml>)");
    AnimationStateMachine sm;
    sm.setAnimationDefScope(defPath);
    const auto g = sm.rootGroup(true);
    CHECK(g != nullptr);
    CHECK(g && g->flagged.size() == 2);
    CHECK(g && g->flagged.contains(H("root_point")) && g->flagged.contains(H("rp_b")));
    CHECK(g && !g->flagged.contains(H("rp_c")));
    CHECK(sm.rootBoneHash() == H("rp_c"));   // the later alignment bone drives the root
}

TEST_CASE(group_flag_every_flagged_bone_gets_the_offset_transform) {
    // Root track starts at x = 50, so the first-step offset is translate(-50). A flagged non-root
    // bone with a constant (5,0,0) sample reads (-45,0,0); an unflagged one stays (5,0,0).
    for (const bool flagged : {true, false}) {
        const uint64_t defPath = flagged ? H("tests/composite/flagged_def") : H("tests/composite/unflagged_def");
        DefReader reader(defPath, std::string(R"(<xml><animatable_set name="s">
            <bone name="root_point" root="true" alignment="true"/>
            <bone name="rp_b")") + (flagged ? " root=\"true\"" : "") + R"(/>
        </animatable_set></xml>)");
        world::animation::AnimationController c;
        c.machine().setAnimationDefScope(defPath);
        const render::AnimationTrack root = linearTrack("root_point", 60.f, 50.f);
        render::AnimationTrack b;
        b.boneNameHash = H("rp_b");
        b.positionKeys = {{0.f, 5.f, 0.f, 0.f}};
        b.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}};
        c.machine().registerTestClip("off", flagged ? 0xC0F301 : 0xC0F302, 1.f, {root, b});
        loadXml(c, R"(<states><state name="x/off" type="loop"><anim name="off"/></state></states>)");
        c.machine().playState(H("x/off"));
        c.update(0.1f);
        const render::BlendedBonePose* pb = findBone(c.pose(), "rp_b");
        CHECK(pb != nullptr);
        if (pb) CHECK(std::fabs(pb->px - (flagged ? -45.f : 5.f)) < 1e-3f);
    }
}

TEST_CASE(sign_alignment_is_per_controller_across_layers) {
    // Outgoing layer: identity. Current layer: two controllers Y1 = (0,0,.9539,-.3) and
    // Y2 = (0,0,.3,.9539) (orthogonal). Per-controller alignment flips Y1 against the running
    // sum and keeps Y2; per-layer alignment would keep both (the layer sum has dot > 0).
    world::animation::AnimationController c;
    const auto rotClip = [](float z, float w) {
        render::AnimationTrack t;
        t.boneNameHash = H("Spine");
        t.positionKeys = {{0.f, 0.f, 0.f, 0.f}};
        t.rotationKeys = {{0.f, 0.f, 0.f, z, w}};
        return t;
    };
    const float a = 0.9539392f, b = 0.3f;
    c.machine().registerTestClip("rx", 0xC0F401, 1.f, {rotClip(0.f, 1.f)});
    c.machine().registerTestClip("ry1", 0xC0F402, 1.f, {rotClip(a, -b)});
    c.machine().registerTestClip("ry2", 0xC0F403, 1.f, {rotClip(b, a)});
    loadXml(c, R"(<states>
        <state name="x/a" type="loop"><anim name="rx"/></state>
        <state name="x/b" type="mixloop"><anim name="ry1"/><anim name="ry2"/><from name="x/a" blend="30"/></state>
    </states>)");
    c.machine().playState(H("x/a"));
    c.update(0.1f);
    c.machine().playState(H("x/b"));
    c.update(0.3f);
    const auto layers = c.machine().segmentLayersForTest(H("base"));
    CHECK(layers.size() == 2);
    if (layers.size() != 2) return;
    const double fo = layers[0].second, fn = layers[1].second;
    double acc[4] = {0, 0, 0, fo};
    const auto add = [&](double w, double z, double qw) {
        const double dot = acc[2] * z + acc[3] * qw;
        const double s = dot < 0.0 ? -1.0 : 1.0;
        acc[2] += s * w * z; acc[3] += s * w * qw;
    };
    add(fn, a, -b);
    add(fn, b, a);
    const double len = std::sqrt(acc[2] * acc[2] + acc[3] * acc[3]);
    const render::BlendedBonePose* spine = findBone(c.pose(), "Spine");
    CHECK(spine != nullptr);
    if (!spine) return;
    CHECK(std::fabs(spine->qz - acc[2] / len) < 1e-3);
    CHECK(std::fabs(spine->qw - acc[3] / len) < 1e-3);
}

TEST_CASE(sign_alignment_mix_members_with_opposite_signs_give_the_midpoint) {
    // A = q, B = -q rotated by 10 degrees, equal weights, evaluated alone: the 5 degree midpoint.
    world::animation::AnimationController c;
    const float h = 5.f * 3.14159265f / 180.f;   // 10 degrees = half-angle 5
    const auto track = [](float z, float w) {
        render::AnimationTrack t;
        t.boneNameHash = H("Spine");
        t.positionKeys = {{0.f, 0.f, 0.f, 0.f}};
        t.rotationKeys = {{0.f, 0.f, 0.f, z, w}};
        return t;
    };
    c.machine().registerTestClip("qa", 0xC0F411, 1.f, {track(0.f, 1.f)});
    c.machine().registerTestClip("qb", 0xC0F412, 1.f, {track(-std::sin(h), -std::cos(h))});
    loadXml(c, R"(<states><state name="x/q" type="mixloop"><anim name="qa"/><anim name="qb"/></state></states>)");
    c.machine().playState(H("x/q"));
    c.update(0.1f);
    const render::BlendedBonePose* spine = findBone(c.pose(), "Spine");
    CHECK(spine != nullptr);
    if (!spine) return;
    const float angle = 2.f * std::acos(std::min(1.f, std::fabs(spine->qw))) * 180.f / 3.14159265f;
    CHECK(std::fabs(angle - 5.f) < 0.01f);
}

TEST_CASE(zero_weight_segment_leaves_the_budget_unchanged) {
    // The upper segment's mask weighs Spine 0 (<= 1e-4): it contributes nothing, so the base keeps
    // the whole budget and the result is exactly the base pose.
    world::animation::AnimationController c;
    render::AnimationTrack base;
    base.boneNameHash = H("Spine");
    base.positionKeys = {{0.f, 1.f, 0.f, 0.f}};
    base.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}};
    render::AnimationTrack up = base;
    up.positionKeys = {{0.f, 9.f, 0.f, 0.f}};
    c.machine().registerTestClip("zb", 0xC0F421, 1.f, {base});
    c.machine().registerTestClip("zu", 0xC0F422, 1.f, {up});
    auto mask = std::make_shared<render::BoneMask>();
    mask->weights[H("Spine")] = 0.f;
    c.machine().registerTestBlendSet("nospine", mask);
    loadXml(c, R"(<states>
        <state name="x/zb" type="loop" segment="base"><anim name="zb"/></state>
        <state name="x/zu" type="loop" segment="upper"><anim name="zu" blend_set="nospine"/></state>
    </states>)");
    c.machine().playState(H("x/zb"));
    c.machine().playState(H("x/zu"));
    c.update(0.1f);
    const render::BlendedBonePose* spine = findBone(c.pose(), "Spine");
    CHECK(spine != nullptr);
    if (spine) CHECK(std::fabs(spine->px - 1.f) < 1e-5f);
}

TEST_CASE(governing_segment_supplies_the_blend_source_for_an_enter_on_an_empty_segment) {
    const uint64_t machinePath = H("tests/composite/seg_machine");
    const uint64_t statesPath = H("tests/composite/seg_states");
    const uint64_t defPath = H("tests/composite/seg_def");
    for (const bool withParent : {true, false}) {
        const std::string machineXml = std::string(R"(<state_machine name="gv"><segment name="base"/>)")
            + (withParent ? R"(<segment name="propellers" parent="base"/>)" : R"(<segment name="propellers"/>)")
            + R"(<states file="tests/composite/seg_states"/></state_machine>)";
        const std::string statesXml = R"(<states>
            <state name="gv/x" type="loop" segment="base"><anim name="gx"/></state>
            <state name="gv/prop" type="loop" segment="propellers"><anim name="gp"/><from name="gv/x" blend="15"/></state>
        </states>)";
        DefReader reader(defPath, "<xml/>", machineXml, machinePath, statesXml, statesPath);
        AnimationStateMachine sm;
        sm.registerTestClip("gx", 0xC0F501, 1.f, {linearTrack("Spine", 1.f)});
        sm.registerTestClip("gp", 0xC0F502, 1.f, {linearTrack("Spine", 1.f)});
        sm.setAnimationDefScope(defPath);
        sm.setFileScope(machinePath);
        sm.playState(H("gv/x"));
        sm.playState(H("gv/prop"));
        // 15 authored frames = 0.5 s from <from name="gv/x">; without a parent chain the empty
        // segment has no governing state and uses <default blend> (0).
        CHECK(std::fabs(sm.segmentBlendDurationForTest(H("propellers")) - (withParent ? 0.5f : 0.f)) < 1e-5f);
    }
}

TEST_CASE(blend_set_rows_alias_split_name_applies_and_unlisted_groups_are_zero) {
    const uint64_t defPath = H("tests/composite/blendset_def");
    DefReader reader(defPath, R"(<xml>
        <animatable_set name="s">
            <bone name="root_point" root="true" alignment="true" alias="root all"/>
            <bone name="Hips" alias="legs all"/>
            <bone name="Spine" alias="upper all"/>
            <bone name="LeftArm" alias="upper arm all"/>
        </animatable_set>
        <blend_set name="split"><blend alias="legs root" weight="0.5"/></blend_set>
        <blend_set name="both"><blend alias="legs" name="Spine" weight="0.3"/></blend_set>
        <blend_set name="bad"><blend alias="all" weight="abc"/><blend name="Hips"/></blend_set>
        <blend_set name="later"><blend alias="all" weight="1"/><blend name="Spine" weight="0.25"/></blend_set>
    </xml>)");
    const auto split = AnimationStateMachine::blendSetMask(defPath, H("split"));
    CHECK(split != nullptr);
    if (split) {
        CHECK(std::fabs(split->weightFor(H("Hips")) - 0.5f) < 1e-6f);        // alias split on spaces
        CHECK(std::fabs(split->weightFor(H("root_point")) - 0.5f) < 1e-6f);
        CHECK(split->weightFor(H("Spine")) == 0.f);                          // unlisted group -> 0
        CHECK(split->weightFor(H("not_in_the_set")) == 0.f);
    }
    const auto both = AnimationStateMachine::blendSetMask(defPath, H("both"));
    CHECK(both != nullptr);
    if (both) {
        CHECK(std::fabs(both->weightFor(H("Hips")) - 0.3f) < 1e-6f);         // alias part of the row
        CHECK(std::fabs(both->weightFor(H("Spine")) - 0.3f) < 1e-6f);        // name part of the SAME row
        CHECK(both->weightFor(H("LeftArm")) == 0.f);
    }
    const auto bad = AnimationStateMachine::blendSetMask(defPath, H("bad"));
    CHECK(bad != nullptr);
    if (bad) {
        CHECK(bad->weightFor(H("Spine")) == 0.f);                            // atof("abc") = 0
        CHECK(bad->weightFor(H("Hips")) == 1.f);                             // absent weight = 1
    }
    const auto later = AnimationStateMachine::blendSetMask(defPath, H("later"));
    CHECK(later != nullptr);
    if (later) {
        CHECK(std::fabs(later->weightFor(H("Spine")) - 0.25f) < 1e-6f);      // document order, last wins
        CHECK(later->weightFor(H("LeftArm")) == 1.f);
    }
    // A clip without blend_set carries no mask: weight 1.0 for every group, root included.
    CHECK(AnimationStateMachine::blendSetMask(defPath, 0) == nullptr);
}
