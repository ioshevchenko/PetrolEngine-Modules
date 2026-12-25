// Animator modifiers + IK (spec S10/S11): machine records and fades, the
// definition parse, the persistent script rotator and the rotation-only solve on a bone tree.
#include "test_main.hpp"
#include "render/AnimationStateMachine.hpp"
#include "render/Modifier.hpp"
#include "world/IkSolve.hpp"
#include "world/SceneNode.hpp"
#include "core/Math/Hash64.hpp"

#include <cmath>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using core::math::Hash64;
using core::math::Quaternion;
using core::math::Vector3;
using render::AnimationStateMachine;
using render::IkModifier;
using render::ModifierInstance;

namespace {

constexpr float kPi = 3.14159265358979323846f;
uint64_t H(const char* s) { return Hash64::hashString(s, 0); }
bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
bool nearV(const Vector3& a, const Vector3& b, float eps = 1e-4f) {
    return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}
Quaternion rotZ(float deg) { return Quaternion(Vector3(0, 0, 1), deg * kPi / 180.f); }
Quaternion rotY(float deg) { return Quaternion(Vector3(0, 1, 0), deg * kPi / 180.f); }
Quaternion rotX(float deg) { return Quaternion(Vector3(1, 0, 0), deg * kPi / 180.f); }
// Angle (degrees, about +Z) of the bone's world X axis.
float yawOf(const SceneNode* n) {
    const Vector3 x = n->getRotation().xAxis();
    return std::atan2(x.y, x.x) * 180.f / kPi;
}
float angleBetween(const Vector3& a, const Vector3& b) {
    return std::acos(std::fmax(-1.f, std::fmin(1.f, a.normalize().dot(b.normalize())))) * 180.f / kPi;
}

// Installs a fake .animation_def for `path` for the lifetime of the object.
struct FakeDef {
    explicit FakeDef(const char* pathName, std::string xml) : path(H(pathName)), body(std::move(xml)) {
        AnimationStateMachine::setResourceReaderForTest(
            [this](uint64_t p, animation::AnimationAssetKind kind) -> std::optional<std::vector<uint8_t>> {
                if (p != path || kind != animation::AnimationAssetKind::Definition) return std::nullopt;
                return std::vector<uint8_t>(body.begin(), body.end());
            });
    }
    ~FakeDef() { AnimationStateMachine::setResourceReaderForTest({}); }
    uint64_t path;
    std::string body;
};

const char* kTwoDefs = R"(<animation_def>
    <modifier name="first" type="ik" iterations="1" blend_in="0.5" blend_out="0.3">
        <rotation type="script"/><target name="Head"/><bone name="Head" rotate="1"/>
    </modifier>
    <modifier name="second" type="ik" iterations="1" blend_in="0.5" blend_out="0.3">
        <rotation type="script"/><target name="Head"/><bone name="Head" rotate="1"/>
    </modifier>
</animation_def>)";

// A bone tree: unit -> chain of named children, each identity rotation, 10 units along +Z.
struct Rig {
    SceneNode root{core::Idstring(H("unit")), Vector3(0, 0, 0), Quaternion()};
    std::vector<SceneNode*> bones;
    explicit Rig(std::initializer_list<const char*> names) {
        SceneNode* parent = &root;
        for (const char* n : names) {
            auto node = std::make_unique<SceneNode>(core::Idstring(H(n)), Vector3(0, 0, 10), Quaternion());
            SceneNode* raw = node.get();
            parent->addChild(std::move(node));
            bones.push_back(raw);
            parent = raw;
        }
    }
    world::ik::Resolver resolver() {
        return [this](uint64_t h) -> SceneNode* {
            for (SceneNode* b : bones) if (b->getName().raw_hash() == h) return b;
            return nullptr;
        };
    }
};

// One modifier from `xml`, its instance from a fresh machine.
struct Loaded {
    AnimationStateMachine sm;
    std::shared_ptr<ModifierInstance> inst;
    const IkModifier* def = nullptr;
};
std::unique_ptr<Loaded> load(const char* pathName, const std::string& xml, const char* modName) {
    FakeDef fake(pathName, xml);
    auto l = std::make_unique<Loaded>();
    l->sm.setAnimationDefScope(H(pathName));
    l->inst = l->sm.getModifier(H(modName));
    l->def = l->inst->def();
    return l;
}

std::string oneModifier(const std::string& attrs, const std::string& body) {
    return "<animation_def><modifier name=\"m\" type=\"ik\" " + attrs + "><rotation type=\"script\"/>"
           + body + "</modifier></animation_def>";
}

} // namespace

// ---------------------------------------------------------------------------------------------
// S10: records, modes, one-shot blend

TEST_CASE(modifier_force_activates_and_allow_alone_does_not) {
    FakeDef fake("tests/mod/modes", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/modes"));
    sm.allowModifier(H("first"));        // mode 1, refcount 0 -> inactive
    sm.update(0.1f);
    CHECK(sm.animatorModifiers().empty());
    sm.forceModifier(H("second"));       // mode 2 -> active
    sm.update(0.1f);
    CHECK(sm.animatorModifiers().size() == 1);
    CHECK(sm.animatorModifiers()[0]->def()->name == H("second"));
    CHECK(sm.modifierRecordForTest(H("second"))->active);
}

TEST_CASE(modifier_allow_with_reference_count_activates_and_forbid_overrides) {
    FakeDef fake("tests/mod/refcount", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/refcount"));
    sm.allowModifier(H("first"));
    sm.addModifierAllowCount(H("first"), 1);
    sm.update(0.1f);
    CHECK(sm.animatorModifiers().size() == 1);          // mode 1 with count > 0
    sm.forbidModifier(H("first"));                      // mode 0 wins over the count
    sm.update(0.1f);
    CHECK(!sm.modifierRecordForTest(H("first"))->active);
    CHECK(sm.animatorModifiers()[0]->fade().target == 0.f);   // fading out
}

TEST_CASE(modifier_enable_uses_one_shot_blend_else_definition_default) {
    FakeDef fake("tests/mod/blend", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/blend"));
    sm.setModifierBlend(H("first"), 0.2f);
    sm.forceModifier(H("first"));
    sm.forceModifier(H("second"));
    sm.update(0.1f);
    CHECK(sm.animatorModifiers().size() == 2);
    for (const auto& m : sm.animatorModifiers()) {
        const bool first = m->def()->name == H("first");
        CHECK(near(m->fade().dur, first ? 0.2f : 0.5f));    // one-shot vs (1-0)*blend_in
    }
}

TEST_CASE(modifier_one_shot_blend_only_applies_to_a_change_in_the_same_tick) {
    FakeDef fake("tests/mod/oneshot", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/oneshot"));
    sm.forceModifier(H("first"));
    sm.update(0.f);
    sm.runModifierPass(nullptr);
    sm.setModifierBlend(H("first"), 0.9f);   // no state change in this tick ...
    sm.update(0.f);                          // ... the flag is cleared on every record every tick
    CHECK(!sm.modifierRecordForTest(H("first"))->hasBlend);
    sm.forbidModifier(H("first"));           // a later change falls back to the default
    sm.update(0.f);
    const auto& inst = sm.animatorModifiers().at(0);
    // current is still 0 (no pass advanced the fade), so the default fade-out is 0 * blend_out.
    CHECK(near(inst->fade().dur, 0.f));
    CHECK(inst->blend() == 0.f);
}

TEST_CASE(modifier_one_shot_blend_on_disable_is_used_in_the_same_tick) {
    FakeDef fake("tests/mod/oneshot_off", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/oneshot_off"));
    sm.setModifierBlend(H("first"), 0.01f);
    sm.forceModifier(H("first"));
    sm.update(0.5f);
    sm.runModifierPass(nullptr);             // fade 0.01 s < dt 0.5 -> fully in
    const auto inst = sm.animatorModifiers().at(0);
    CHECK(inst->blend() == 1.f);
    sm.setModifierBlend(H("first"), 2.0f);
    sm.forbidModifier(H("first"));
    sm.update(0.f);
    CHECK(near(inst->fade().dur, 2.0f));     // one-shot beats current*blend_out = 0.3
}

TEST_CASE(modifier_unknown_name_gets_an_inert_instance) {
    FakeDef fake("tests/mod/inert", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/inert"));
    const auto inst = sm.getModifier(H("not_in_def"));
    CHECK(inst && inst->def() == nullptr);
    sm.forceModifier(H("not_in_def"));
    sm.update(0.1f);
    CHECK(sm.animatorModifiers().empty());
    CHECK(inst->blend() == 0.f);
}

TEST_CASE(modifier_get_modifier_returns_the_same_persistent_instance) {
    FakeDef fake("tests/mod/persist", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/persist"));
    const auto a = sm.getModifier(H("first"));
    a->setTargetAxis(1, Vector3(0, 5, 0));
    CHECK(sm.getModifier(H("first")) == a);
    CHECK(sm.getModifier(H("first"))->rotatorMode() == ModifierInstance::RotatorMode::Axis);
}

// ---------------------------------------------------------------------------------------------
// S10: instance fades

TEST_CASE(modifier_fade_in_default_is_remaining_times_blend_in_and_always_restarts) {
    FakeDef fake("tests/mod/fadein", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/fadein"));
    sm.forceModifier(H("first"));
    sm.update(0.25f);
    sm.runModifierPass(nullptr);
    const auto inst = sm.getModifier(H("first"));
    CHECK(near(inst->blend(), 0.5f));        // smoothstep(0.25/0.5) = 0.5
    inst->fadeIn(ModifierInstance::kDefaultBlend);
    CHECK(near(inst->fade().dur, 0.25f));    // (1 - 0.5) * 0.5, restarted from the current weight
    CHECK(near(inst->fade().start, 0.5f));
    CHECK(inst->fade().elapsed == 0.f);
}

TEST_CASE(modifier_fade_out_default_is_current_times_blend_out_and_never_extends) {
    FakeDef fake("tests/mod/fadeout", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/fadeout"));
    sm.forceModifier(H("first"));
    sm.update(1.0f);
    sm.runModifierPass(nullptr);
    const auto inst = sm.getModifier(H("first"));
    CHECK(inst->blend() == 1.f);
    inst->fadeOut(ModifierInstance::kDefaultBlend);
    CHECK(near(inst->fade().dur, 0.3f));
    inst->advanceFade(0.1f);
    inst->fadeOut(5.f);                      // longer than the remaining time: ignored
    CHECK(near(inst->fade().dur, 0.3f));
    CHECK(near(inst->fade().elapsed, 0.1f));
    inst->fadeOut(0.05f);                    // shorter: accepted
    CHECK(near(inst->fade().dur, 0.05f));
    inst->fadeOut(0.f);                      // zero snaps
    CHECK(inst->blend() == 0.f);
    CHECK(inst->finished());
}

TEST_CASE(modifier_disable_fades_out_every_instance_of_the_definition_and_pass_removes_it) {
    FakeDef fake("tests/mod/remove", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/remove"));
    sm.forceModifier(H("first"));
    sm.update(1.0f);
    sm.runModifierPass(nullptr);
    sm.forbidModifier(H("first"));
    sm.update(0.1f);                          // fade-out 0.3 s starts, advanced by 0.1 in the pass
    sm.runModifierPass(nullptr);
    CHECK(sm.animatorModifiers().size() == 1);
    CHECK(sm.getModifier(H("first"))->blend() > 0.f);
    sm.update(0.5f);
    sm.runModifierPass(nullptr);              // finished (target 0, current 0)
    sm.update(0.1f);
    sm.runModifierPass(nullptr);              // removed at the start of this pass
    CHECK(sm.animatorModifiers().empty());
    CHECK(sm.getModifier(H("first"))->blend() == 0.f);
}

TEST_CASE(modifier_reenable_while_fading_out_fades_back_in_without_duplicating) {
    FakeDef fake("tests/mod/dedupe", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/dedupe"));
    sm.forceModifier(H("first"));
    sm.update(1.0f);
    sm.runModifierPass(nullptr);
    sm.forbidModifier(H("first"));
    sm.update(0.1f);
    sm.runModifierPass(nullptr);
    const float mid = sm.getModifier(H("first"))->blend();
    CHECK(mid > 0.f && mid < 1.f);
    sm.forceModifier(H("first"));
    sm.update(0.f);
    CHECK(sm.animatorModifiers().size() == 1);
    const auto inst = sm.getModifier(H("first"));
    CHECK(inst->fade().target == 1.f);
    CHECK(near(inst->fade().start, mid));
    CHECK(near(inst->fade().dur, (1.f - mid) * 0.5f));
}

TEST_CASE(modifier_blend_follows_the_smoothstep_curve_during_the_fade) {
    FakeDef fake("tests/mod/curve", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/curve"));
    sm.forceModifier(H("first"));
    const auto inst = sm.getModifier(H("first"));
    CHECK(inst->blend() == 0.f);
    sm.update(0.1f);
    sm.runModifierPass(nullptr);
    const float t1 = 0.1f / 0.5f;
    CHECK(near(inst->blend(), (3.f - 2.f * t1) * t1 * t1));
    sm.update(0.4f);
    sm.runModifierPass(nullptr);
    CHECK(inst->blend() == 1.f);
}

TEST_CASE(modifier_pass_runs_in_definition_parse_order_not_activation_order) {
    FakeDef fake("tests/mod/order", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/order"));
    sm.forceModifier(H("second"));            // activated first, parsed second
    sm.update(0.1f);
    sm.forceModifier(H("first"));
    sm.update(0.1f);
    std::vector<uint64_t> order;
    sm.runModifierPass([&](ModifierInstance& m) { order.push_back(m.def()->name); });
    CHECK(order.size() == 2);
    CHECK(order == (std::vector<uint64_t>{H("first"), H("second")}));
    CHECK(sm.animatorModifiers()[0]->def()->serial < sm.animatorModifiers()[1]->def()->serial);
}

TEST_CASE(modifier_pass_serials_increase_across_separately_parsed_definitions) {
    uint32_t a = 0, b = 0;
    {
        auto l = load("tests/mod/serial_a", oneModifier("name=\"m\"", "<target name=\"Head\"/><bone name=\"Head\" rotate=\"1\"/>"), "m");
        a = l->def->serial;
    }
    {
        auto l = load("tests/mod/serial_b", oneModifier("name=\"m\"", "<target name=\"Head\"/><bone name=\"Head\" rotate=\"1\"/>"), "m");
        b = l->def->serial;
    }
    CHECK(a != 0 && b > a);
}

TEST_CASE(modifier_pass_runs_only_after_an_evaluated_update) {
    FakeDef fake("tests/mod/due", kTwoDefs);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/mod/due"));
    sm.forceModifier(H("first"));
    int calls = 0;
    sm.runModifierPass([&](ModifierInstance&) { ++calls; });
    CHECK(calls == 0);                        // no update yet
    sm.update(0.1f, false);                   // LOD-skipped frame: ticks records, no animator step
    sm.runModifierPass([&](ModifierInstance&) { ++calls; });
    CHECK(calls == 0);
    sm.update(0.1f, true);
    sm.runModifierPass([&](ModifierInstance&) { ++calls; });
    CHECK(calls == 1);
    sm.runModifierPass([&](ModifierInstance&) { ++calls; });
    CHECK(calls == 1);                        // once per evaluated step
}

// ---------------------------------------------------------------------------------------------
// Definition parse

TEST_CASE(modifier_parse_reads_bone_attributes_iterations_and_ignores_animatable_set) {
    const std::string xml = oneModifier(
        "iterations=\"2\" blend_in=\"0.5\" blend_out=\"0.3\" animatable_set=\"cop\"",
        "<target name=\"aim\"/>"
        "<bone name=\"Spine2\" rotate=\"0.3\" axis=\"y\" max_rotate=\"20\"/>"
        "<bone name=\"Head\" rotate=\"0.85\" translate=\"1\"/>");
    auto l = load("tests/mod/parse", xml, "m");
    CHECK(l->def != nullptr);
    CHECK(l->def->iterations == 2);
    CHECK(l->def->targetName == H("aim"));
    CHECK(near(l->def->blendIn, 0.5f) && near(l->def->blendOut, 0.3f));
    CHECK(l->def->bones.size() == 2);
    const auto& s = l->def->bones[0];
    CHECK(s.hasAxis && s.axisY == 1.f && s.axisX == 0.f && s.axisZ == 0.f);
    CHECK(near(s.maxRotate, 20.f * kPi / 180.f));
    const auto& h = l->def->bones[1];
    CHECK(!h.hasAxis && near(h.rotate, 0.85f) && near(h.translate, 1.f) && h.maxRotate >= 10000.f);
}

TEST_CASE(modifier_parse_defaults_iterations_to_one) {
    auto l = load("tests/mod/parse_default", oneModifier("", "<target name=\"Head\"/><bone name=\"Head\" rotate=\"1\"/>"), "m");
    CHECK(l->def && l->def->iterations == 1);
}

#ifdef PETROL_SOURCE_DIR
TEST_CASE(modifier_parse_shipped_cop_def_has_the_enemy_modifiers) {
    std::ifstream f(std::string(PETROL_SOURCE_DIR) + "/from_diesel/anims/units/enemies/cop/cop_def.animation_def",
                    std::ios::binary);
    if (!f) return;   // shipped data not checked out
    const std::string xml((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    FakeDef fake("tests/mod/real_cop_def", xml);
    const auto defs = AnimationStateMachine::loadIkModifiers(H("tests/mod/real_cop_def"));
    const auto find = [&](const char* n) -> const IkModifier* {
        for (const auto& d : *defs) if (d.name == H(n)) return &d;
        return nullptr;
    };
    const IkModifier* head = find("look_head");
    const IkModifier* arm = find("aim_r_arm");
    const IkModifier* upper = find("look_upper_body");
    const IkModifier* action = find("action_upper_body");
    CHECK(head && arm && upper && action);
    if (!(head && arm && upper && action)) return;
    CHECK(head->targetName == H("Head") && head->bones.size() == 2);
    CHECK(arm->targetName == H("a_weapon_right_front") && arm->bones.size() == 1);
    CHECK(action->targetName == H("aim") && action->bones.size() == 3);
    CHECK(upper->bones.size() == 5 && upper->bones[2].hasAxis && upper->bones[2].axisY == 1.f);
    CHECK(near(upper->bones[0].maxRotate, 20.f * kPi / 180.f));
    CHECK(head->serial < arm->serial && arm->serial < upper->serial + 100);   // parse order
    CHECK(find("look_head")->serial > find("look_upper_body")->serial);       // file order
}
#endif

// ---------------------------------------------------------------------------------------------
// S11: script rotator

TEST_CASE(modifier_rotator_defaults_to_world_identity_not_forward) {
    ModifierInstance inst(nullptr, nullptr);
    const Quaternion t = inst.resolveTarget(Vector3(1, 2, 3), rotZ(37.f));
    CHECK(near(t.x, 0.f) && near(t.y, 0.f) && near(t.z, 0.f) && near(t.w, 1.f));
}

TEST_CASE(modifier_rotator_axis_target_is_the_shortest_arc_and_persists) {
    ModifierInstance inst(nullptr, nullptr);
    inst.setTargetAxis(1, Vector3(7, 0, 0));      // normalised at set time
    const Quaternion t = inst.resolveTarget(Vector3(), Quaternion());
    CHECK(nearV(t.yAxis(), Vector3(1, 0, 0)));
    // Persists: resolving again from the already-aligned rotation leaves it unchanged.
    const Quaternion t2 = inst.resolveTarget(Vector3(), t);
    CHECK(near(t2.x, t.x) && near(t2.y, t.y) && near(t2.z, t.z) && near(t2.w, t.w));
    // A later setter replaces it.
    inst.setTargetRotation(rotZ(90.f));
    CHECK(near(inst.resolveTarget(Vector3(), Quaternion()).z, rotZ(90.f).z));
}

TEST_CASE(modifier_rotator_axis_target_handles_the_opposite_direction) {
    ModifierInstance inst(nullptr, nullptr);
    inst.setTargetAxis(1, Vector3(0, -1, 0));     // a . d < 0, cross is zero: angle = pi, zero axis
    const Quaternion t = inst.resolveTarget(Vector3(), Quaternion());
    CHECK(std::isfinite(t.x) && std::isfinite(t.w));
    CHECK(near(t.w, std::cos(kPi * 0.5f), 1e-4f));
}

TEST_CASE(modifier_rotator_look_at_uses_the_end_position) {
    ModifierInstance inst(nullptr, nullptr);
    inst.setTargetLookAt(1, Vector3(10, 10, 0));
    const Quaternion t = inst.resolveTarget(Vector3(10, 0, 0), Quaternion());   // dir = +Y
    CHECK(nearV(t.yAxis(), Vector3(0, 1, 0)));
    inst.setTargetLookAt(1, Vector3(20, 0, 0));
    CHECK(nearV(inst.resolveTarget(Vector3(10, 0, 0), Quaternion()).yAxis(), Vector3(1, 0, 0)));
}

// ---------------------------------------------------------------------------------------------
// S11: chain build + rotation solve

TEST_CASE(ik_chain_is_root_first_ends_at_the_target_and_unlisted_bones_have_no_weight) {
    auto l = load("tests/ik/chain", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\"/><bone name=\"Head\" rotate=\"1\"/>"), "m");
    Rig rig({"Hips", "Spine", "Mid", "End"});     // Hips above the first listed bone, Mid unlisted
    const auto chain = world::ik::buildChain(*l->def, rig.resolver());
    CHECK(chain.nodes.size() == 3);               // Spine, Mid, End (Hips excluded)
    if (chain.nodes.size() != 3) return;
    CHECK(chain.nodes[0] == rig.bones[1] && chain.nodes[1] == rig.bones[2] && chain.nodes[2] == rig.bones[3]);
    CHECK(chain.bones[0] && chain.bones[0]->boneHash == H("Spine"));
    CHECK(chain.bones[1] == nullptr && chain.bones[2] == nullptr);   // weight 0
}

TEST_CASE(ik_chain_is_empty_when_the_target_or_every_listed_bone_is_missing) {
    auto l = load("tests/ik/chain_empty", oneModifier("",
        "<target name=\"End\"/><bone name=\"Nope\" rotate=\"1\"/>"), "m");
    Rig rig({"Spine", "End"});
    CHECK(world::ik::buildChain(*l->def, rig.resolver()).empty());
    auto l2 = load("tests/ik/chain_empty2", oneModifier("",
        "<target name=\"Gone\"/><bone name=\"Spine\" rotate=\"1\"/>"), "m");
    CHECK(world::ik::buildChain(*l2->def, rig.resolver()).empty());
}

TEST_CASE(ik_unlisted_bones_carry_their_children_but_are_not_rotated) {
    auto l = load("tests/ik/unlisted", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\"/>"), "m");
    Rig rig({"Spine", "Mid", "End"});
    l->inst->setTargetAxis(1, Vector3(1, 0, 0));
    const Quaternion midBefore = rig.bones[1]->getLocalRotation();
    world::ik::apply(*l->def, *l->inst, rig.resolver());   // blend() == 0: nothing happens
    CHECK(near(rig.bones[0]->getLocalRotation().w, 1.f));
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    const Quaternion midAfter = rig.bones[1]->getLocalRotation();
    CHECK(near(midBefore.w, midAfter.w) && near(midBefore.z, midAfter.z));
    CHECK(nearV(rig.bones[2]->getRotation().yAxis(), Vector3(1, 0, 0)));   // End followed Spine
}

TEST_CASE(ik_set_target_y_reaches_the_direction_with_rotate_one) {
    auto l = load("tests/ik/reach", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\"/><bone name=\"Mid\" rotate=\"0\"/>"), "m");
    Rig rig({"Spine", "Mid", "End"});
    l->inst->setTargetAxis(1, Vector3(1, 0, 0));
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    CHECK(nearV(rig.bones[2]->getRotation().yAxis(), Vector3(1, 0, 0), 1e-3f));
}

TEST_CASE(ik_reaches_the_target_across_two_bones_with_partial_weights) {
    auto l = load("tests/ik/two_bone", oneModifier("",
        "<target name=\"Head\"/><bone name=\"Head\" rotate=\"0.5\"/><bone name=\"Neck\" rotate=\"0.5\"/>"), "m");
    Rig rig({"Neck", "Head"});
    l->inst->setTargetRotation(rotZ(90.f));
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    CHECK(near(yawOf(rig.bones[0]), 45.f, 0.01f));      // Neck: half of 90
    CHECK(near(yawOf(rig.bones[1]), 67.5f, 0.01f));     // Head: half of the remaining 45 on top
}

TEST_CASE(ik_partial_rotate_leaves_the_remaining_error) {
    auto l = load("tests/ik/partial", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"0.5\"/>"), "m");
    Rig rig({"Spine", "End"});
    l->inst->setTargetAxis(1, Vector3(1, 0, 0));
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    CHECK(near(angleBetween(rig.bones[1]->getRotation().yAxis(), Vector3(1, 0, 0)), 45.f, 0.01f));
}

TEST_CASE(ik_modifier_weight_scales_the_correction_and_zero_does_nothing) {
    auto l = load("tests/ik/weight", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\"/>"), "m");
    Rig rig({"Spine", "End"});
    l->inst->setTargetRotation(rotZ(80.f));
    const auto chain = world::ik::buildChain(*l->def, rig.resolver());
    world::ik::solveRotation(chain, *l->def, *l->inst, 0.f);
    CHECK(near(yawOf(rig.bones[1]), 0.f));
    world::ik::solveRotation(chain, *l->def, *l->inst, 0.25f);
    CHECK(near(yawOf(rig.bones[1]), 20.f, 0.01f));
}

TEST_CASE(ik_full_weight_reaches_the_target_exactly_without_slerp) {
    auto l = load("tests/ik/exact", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\"/>"), "m");
    Rig rig({"Spine", "End"});
    const Quaternion goal = rotZ(170.f) * rotX(20.f);
    l->inst->setTargetRotation(goal);
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    const Quaternion got = rig.bones[1]->getRotation();
    CHECK(near(std::fabs(got.dot(goal)), 1.f, 1e-5f));
}

TEST_CASE(ik_max_rotate_clamps_the_angle_per_iteration) {
    auto l = load("tests/ik/clamp", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\" max_rotate=\"20\"/>"), "m");
    Rig rig({"Spine", "End"});
    l->inst->setTargetRotation(rotZ(90.f));
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    CHECK(near(yawOf(rig.bones[1]), 20.f, 0.01f));
}

TEST_CASE(ik_iterations_divide_rotate_and_max_rotate) {
    auto l = load("tests/ik/iterations", oneModifier("iterations=\"2\"",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\" max_rotate=\"20\"/>"), "m");
    Rig rig({"Spine", "End"});
    l->inst->setTargetRotation(rotZ(90.f));
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    // Per iteration: w = 0.5 and the clamp is 10 degrees: 10 then 10.
    CHECK(near(yawOf(rig.bones[1]), 20.f, 0.01f));
}

TEST_CASE(ik_iterations_converge_with_the_per_iteration_weight) {
    auto l = load("tests/ik/iter_weight", oneModifier("iterations=\"2\"",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\"/>"), "m");
    Rig rig({"Spine", "End"});
    l->inst->setTargetRotation(rotZ(80.f));
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    // w = 0.5 each iteration, target fixed at the start: 40 then half of the remaining 40 = 60.
    CHECK(near(yawOf(rig.bones[1]), 60.f, 0.01f));
}

TEST_CASE(ik_forced_without_a_setter_pulls_toward_world_identity) {
    auto l = load("tests/ik/identity", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\"/>"), "m");
    Rig rig({"Spine", "End"});
    rig.bones[0]->setRotation(rotZ(30.f));        // the clip left the chain yawed
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    CHECK(near(yawOf(rig.bones[1]), 0.f, 0.01f)); // not toward the unit forward: toward identity
}

TEST_CASE(ik_axis_keeps_only_the_twist_about_the_authored_bone_axis) {
    auto l = load("tests/ik/axis", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\" axis=\"y\"/>"), "m");
    Rig rig({"Spine", "End"});
    // Delta = twist 60 about Y applied after a 30 degree swing about X.
    l->inst->setTargetRotation(rotY(60.f) * rotX(30.f));
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    const Quaternion got = rig.bones[1]->getRotation();
    CHECK(nearV(got.yAxis(), Vector3(0, 1, 0), 1e-3f));                   // no swing
    CHECK(nearV(got.xAxis(), rotY(60.f).xAxis(), 1e-3f));                 // only the twist
}

TEST_CASE(ik_axis_with_a_pure_swing_does_nothing) {
    auto l = load("tests/ik/axis_swing", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\" axis=\"y\"/>"), "m");
    Rig rig({"Spine", "End"});
    l->inst->setTargetRotation(rotX(40.f));
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    const Quaternion got = rig.bones[1]->getRotation();
    CHECK(near(std::fabs(got.w), 1.f, 1e-4f));
}

TEST_CASE(ik_axis_uses_the_bone_axis_in_its_current_world_frame) {
    auto l = load("tests/ik/axis_world", oneModifier("",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\" axis=\"y\"/>"), "m");
    Rig rig({"Spine", "End"});
    rig.bones[0]->setRotation(rotX(90.f));        // bone Y now points along world Z
    // Scene delta: 50 degrees about world Z = a pure twist about the bone's (rotated) Y axis.
    l->inst->setTargetRotation(rotZ(50.f) * rig.bones[1]->getRotation());
    world::ik::solveRotation(world::ik::buildChain(*l->def, rig.resolver()), *l->def, *l->inst, 1.f);
    CHECK(near(angleBetween(rig.bones[1]->getRotation().xAxis(), rotZ(50.f) * Vector3(1, 0, 0)), 0.f, 0.05f));
}

// End to end through the machine: force_modifier + fade + the animator pass drive the solve.
TEST_CASE(ik_machine_pass_applies_the_solve_scaled_by_the_fade_weight) {
    const std::string xml = oneModifier("blend_in=\"1\" blend_out=\"1\"",
        "<target name=\"End\"/><bone name=\"Spine\" rotate=\"1\"/>");
    FakeDef fake("tests/ik/e2e", xml);
    AnimationStateMachine sm;
    sm.setAnimationDefScope(H("tests/ik/e2e"));
    Rig rig({"Spine", "End"});
    const auto inst = sm.getModifier(H("m"));
    inst->setTargetRotation(rotZ(90.f));
    const auto run = [&] {
        sm.runModifierPass([&](ModifierInstance& m) { world::ik::apply(*m.def(), m, rig.resolver()); });
    };
    // allow only: inactive, the pass does not touch the rig.
    sm.allowModifier(H("m"));
    sm.update(0.5f);
    run();
    CHECK(near(yawOf(rig.bones[1]), 0.f));
    sm.forceModifier(H("m"));
    sm.update(0.5f);                               // enable (dur 1.0), fade advanced by 0.5 in the pass
    run();
    const float w = inst->blend();
    CHECK(near(w, 0.5f));
    // weight w on a fresh error of 90: the pass applied slerp(0, 90, 0.5) = 45.
    CHECK(near(yawOf(rig.bones[1]), 45.f, 0.05f));
}

// ---------------------------------------------------------------------------------------------
// S11.2: position solve (P14-R1..R4) - B0 at the origin, E child at local (1,0,0), target (0,2,0)

namespace {

struct PosRig {
    SceneNode root{core::Idstring(H("unit")), Vector3(0, 0, 0), Quaternion()};
    SceneNode* b0 = nullptr;
    SceneNode* e = nullptr;
    PosRig() {
        auto n0 = std::make_unique<SceneNode>(core::Idstring(H("B0")), Vector3(0, 0, 0), Quaternion());
        b0 = n0.get();
        root.addChild(std::move(n0));
        auto n1 = std::make_unique<SceneNode>(core::Idstring(H("E")), Vector3(1, 0, 0), Quaternion());
        e = n1.get();
        b0->addChild(std::move(n1));
    }
    world::ik::Resolver resolver() {
        return [this](uint64_t h) -> SceneNode* {
            if (b0->getName().raw_hash() == h) return b0;
            if (e->getName().raw_hash() == h) return e;
            return nullptr;
        };
    }
};

std::string posDef(const std::string& attrs, const std::string& bone) {
    return "<animation_def><modifier name=\"m\" type=\"ik\" " + attrs + "><position type=\"script\"/>"
           "<rotation type=\"script\"/><target name=\"E\"/>" + bone + "</modifier></animation_def>";
}

void solvePos(const IkModifier& def, PosRig& rig, float weight, const Vector3& target = Vector3(0, 2, 0)) {
    world::ik::solvePosition(world::ik::buildPositionChain(def, rig.resolver()), def, target, weight);
}

} // namespace

TEST_CASE(ik_position_def_parses_positioner_and_rotator) {
    auto l = load("tests/ik/pos_parse", posDef("", "<bone name=\"B0\" translate=\"1\"/>"), "m");
    CHECK(l->def && l->def->hasPositioner && l->def->hasRotator);
    auto r = load("tests/ik/pos_parse2", oneModifier("", "<target name=\"E\"/><bone name=\"B0\" rotate=\"1\"/>"), "m");
    CHECK(r->def && !r->def->hasPositioner);
}

TEST_CASE(ik_position_translate_moves_the_end_to_the_target) {
    auto l = load("tests/ik/pos_t1", posDef("", "<bone name=\"B0\" translate=\"1\"/>"), "m");
    PosRig rig;
    solvePos(*l->def, rig, 1.f);
    CHECK(nearV(rig.b0->getPosition(), Vector3(-1, 2, 0)));
    CHECK(nearV(rig.e->getPosition(), Vector3(0, 2, 0)));
}

TEST_CASE(ik_position_translate_is_length_clamped_then_weighted) {
    auto l = load("tests/ik/pos_t2", posDef("", "<bone name=\"B0\" translate=\"1\" max_translate=\"1\"/>"), "m");
    PosRig rig;
    solvePos(*l->def, rig, 1.f);
    CHECK(nearV(rig.b0->getPosition(), Vector3(-0.4472f, 0.8944f, 0), 1e-3f));
    auto w = load("tests/ik/pos_t3", posDef("", "<bone name=\"B0\" translate=\"1\"/>"), "m");
    PosRig rig2;
    solvePos(*w->def, rig2, 0.5f);
    CHECK(nearV(rig2.b0->getPosition(), Vector3(-0.5f, 1, 0)));
}

TEST_CASE(ik_position_rotate_swings_the_end_with_clamp_and_weight) {
    auto l = load("tests/ik/pos_r1", posDef("", "<bone name=\"B0\" rotate=\"1\"/>"), "m");
    PosRig rig;
    solvePos(*l->def, rig, 1.f);
    CHECK(nearV(rig.e->getPosition(), Vector3(0, 1, 0)));
    CHECK(near(yawOf(rig.e), 90.f, 1e-2f));
    auto c = load("tests/ik/pos_r2", posDef("", "<bone name=\"B0\" rotate=\"1\" max_rotate=\"30\"/>"), "m");
    PosRig rig2;
    solvePos(*c->def, rig2, 1.f);
    CHECK(nearV(rig2.e->getPosition(), Vector3(0.8660f, 0.5f, 0), 1e-3f));
    PosRig rig3;
    solvePos(*l->def, rig3, 0.5f);
    CHECK(nearV(rig3.e->getPosition(), Vector3(0.7071f, 0.7071f, 0), 1e-3f));
}

TEST_CASE(ik_position_rotate_iterations_split_the_swing) {
    auto l = load("tests/ik/pos_r3", posDef("iterations=\"2\"", "<bone name=\"B0\" rotate=\"1\"/>"), "m");
    PosRig rig;
    solvePos(*l->def, rig, 1.f);
    CHECK(near(yawOf(rig.e), 67.5f, 1e-2f));
}

TEST_CASE(ik_position_translate_then_rotate_of_the_same_bone) {
    auto l = load("tests/ik/pos_tr", posDef("", "<bone name=\"B0\" rotate=\"1\" translate=\"0.5\"/>"), "m");
    PosRig rig;
    solvePos(*l->def, rig, 1.f);
    CHECK(nearV(rig.b0->getPosition(), Vector3(-0.5f, 1, 0)));
    CHECK(nearV(rig.e->getPosition(), Vector3(-0.0528f, 1.8944f, 0), 1e-3f));
}

TEST_CASE(ik_position_target_at_the_end_does_nothing) {
    auto l = load("tests/ik/pos_same", posDef("", "<bone name=\"B0\" rotate=\"1\" translate=\"1\"/>"), "m");
    PosRig rig;
    solvePos(*l->def, rig, 1.f, Vector3(1, 0, 0));
    CHECK(nearV(rig.b0->getPosition(), Vector3(0, 0, 0)));
    CHECK(nearV(rig.e->getPosition(), Vector3(1, 0, 0)));
}

TEST_CASE(ik_position_chain_drops_bones_outside_the_target_chain) {
    // Elsewhere is not an ancestor of E: its record is dropped; with no weighted chain bone the
    // chain is empty and nothing is written (the cop weapon_hold_l_arm case).
    auto only = load("tests/ik/pos_drop", posDef("", "<bone name=\"Elsewhere\" rotate=\"1\" translate=\"1\"/>"), "m");
    PosRig rig;
    CHECK(world::ik::buildPositionChain(*only->def, rig.resolver()).empty());
    auto both = load("tests/ik/pos_drop2", posDef("",
        "<bone name=\"Elsewhere\" translate=\"1\"/><bone name=\"B0\" translate=\"1\"/>"), "m");
    const auto chain = world::ik::buildPositionChain(*both->def, rig.resolver());
    CHECK(chain.nodes.size() == 2);   // B0, E (the unit root is not part of the model's objects)
    CHECK(chain.bones.size() == 2 && chain.bones[0] && chain.bones[0]->boneHash == H("B0") && !chain.bones[1]);
    solvePos(*both->def, rig, 1.f);
    CHECK(nearV(rig.e->getPosition(), Vector3(0, 2, 0)));
}

TEST_CASE(ik_position_apply_runs_position_then_positioned_rotation) {
    auto l = load("tests/ik/pos_apply", posDef("", "<bone name=\"B0\" translate=\"1\" rotate=\"1\"/>"), "m");
    PosRig rig;
    l->inst->setTargetPosition(Vector3(0, 2, 0));
    const Quaternion q = rotZ(40.f);
    l->inst->setTargetRotation(q);
    world::ik::apply(*l->def, *l->inst, rig.resolver());   // blend() == 0: nothing
    CHECK(nearV(rig.e->getPosition(), Vector3(1, 0, 0)));
    l->inst->fadeIn(0.f);                                   // weight 1
    world::ik::apply(*l->def, *l->inst, rig.resolver());
    // Position first (end reaches the target), then the end world rotation becomes exactly q,
    // regardless of the rotate values and without a max_rotate clamp.
    CHECK(nearV(rig.e->getPosition(), Vector3(0, 2, 0)));
    const Quaternion er = rig.e->getRotation();
    CHECK(near(std::fabs(er.x * q.x + er.y * q.y + er.z * q.z + er.w * q.w), 1.f, 1e-4f));
}

TEST_CASE(ik_position_positioned_rotation_weight_slerps_from_the_end_rotation) {
    auto l = load("tests/ik/pos_rotw", posDef("", "<bone name=\"B0\" translate=\"1\"/>"), "m");
    PosRig rig;
    const Quaternion q = rotZ(80.f);
    world::ik::solvePositionedRotation(world::ik::buildPositionChain(*l->def, rig.resolver()), q, 0.5f);
    CHECK(near(yawOf(rig.e), 40.f, 1e-2f));
}

TEST_CASE(ik_without_position_keeps_the_rotation_only_solve) {
    auto l = load("tests/ik/pos_none", oneModifier("", "<target name=\"E\"/><bone name=\"B0\" rotate=\"1\" translate=\"1\"/>"), "m");
    PosRig rig;
    l->inst->setTargetAxis(1, Vector3(1, 0, 0));
    l->inst->fadeIn(0.f);
    world::ik::apply(*l->def, *l->inst, rig.resolver());
    CHECK(nearV(rig.b0->getPosition(), Vector3(0, 0, 0)));   // translate is not solved without <position>
    CHECK(nearV(rig.e->getRotation().yAxis(), Vector3(1, 0, 0)));
}

// ---------------------------------------------------------------------------------------------
// S13.2: Mirror modifier (P14-R6/R7)

namespace {

struct MirrorRig {
    SceneNode root{core::Idstring(H("unit")), Vector3(0, 0, 0), Quaternion()};
    SceneNode* a = nullptr;
    SceneNode* b = nullptr;
    MirrorRig() {
        auto na = std::make_unique<SceneNode>(core::Idstring(H("A")), Vector3(0, 0, 0), Quaternion());
        a = na.get();
        root.addChild(std::move(na));
        auto nb = std::make_unique<SceneNode>(core::Idstring(H("B")), Vector3(1, 2, 3), Quaternion());
        b = nb.get();
        root.addChild(std::move(nb));
    }
    world::ik::Resolver resolver() {
        return [this](uint64_t h) -> SceneNode* {
            if (a->getName().raw_hash() == h) return a;
            if (b->getName().raw_hash() == h) return b;
            return nullptr;
        };
    }
};

std::string mirrorDef(const char* config, const char* transform) {
    std::string pair = "<mirror first=\"A\" second=\"B\"";
    if (*transform) pair += std::string(" transform=\"") + transform + "\"";
    pair += "/>";
    return std::string("<animation_def><modifier name=\"m\" type=\"mirror\" blend_in=\"0.4\"")
           + (*config ? std::string(" config=\"") + config + "\"" : std::string()) + ">" + pair
           + "</modifier></animation_def>";
}

bool nearQ(const Quaternion& q, float x, float y, float z, float w) {
    return near(q.x, x) && near(q.y, y) && near(q.z, z) && near(q.w, w);
}

} // namespace

TEST_CASE(mirror_parse_requires_the_biped_config) {
    auto ok = load("tests/mir/parse", mirrorDef("biped", "root"), "m");
    CHECK(ok->def && ok->def->kind == IkModifier::Kind::Mirror && ok->def->mirrorPairs.size() == 1);
    CHECK(ok->def->mirrorPairs[0].transform == render::MirrorPair::Transform::Root);
    CHECK(near(ok->def->blendIn, 0.4f));
    auto inv = load("tests/mir/parse2", mirrorDef("biped", "inverse"), "m");
    CHECK(inv->def->mirrorPairs[0].transform == render::MirrorPair::Transform::Inverse);
    auto plain = load("tests/mir/parse3", mirrorDef("biped", ""), "m");
    CHECK(plain->def->mirrorPairs[0].transform == render::MirrorPair::Transform::Plain);
    auto other = load("tests/mir/parse4", mirrorDef("quadruped", ""), "m");
    CHECK(other->def && other->def->mirrorPairs.empty());
    auto none = load("tests/mir/parse5", mirrorDef("", ""), "m");
    CHECK(none->def && none->def->mirrorPairs.empty());
}

TEST_CASE(mirror_plain_pair_negates_position_and_copies_rotation) {
    auto l = load("tests/mir/plain", mirrorDef("biped", ""), "m");
    MirrorRig rig;
    const Quaternion q = rotZ(30.f);
    rig.b->setRotation(q);
    world::ik::applyMirror(*l->def, 1.f, rig.resolver());
    CHECK(nearV(rig.a->getLocalPosition(), Vector3(-1, -2, -3)));
    CHECK(nearQ(rig.a->getLocalRotation(), q.x, q.y, q.z, q.w));
    // The swap uses the pre-modifier pose of both sides: B received A's (zero) mirrored pose.
    CHECK(nearV(rig.b->getLocalPosition(), Vector3(0, 0, 0)));
    CHECK(nearQ(rig.b->getLocalRotation(), 0, 0, 0, 1));
}

TEST_CASE(mirror_root_pair_uses_the_x_flip) {
    auto l = load("tests/mir/root", mirrorDef("biped", "root"), "m");
    MirrorRig rig;
    world::ik::applyMirror(*l->def, 1.f, rig.resolver());
    CHECK(nearV(rig.a->getLocalPosition(), Vector3(-1, 2, 3)));
    CHECK(nearQ(rig.a->getLocalRotation(), 1, 0, 0, 0));
    MirrorRig rig2;
    rig2.b->setRotation(Quaternion(0, 0, 0.70710678f, 0.70710678f));
    world::ik::applyMirror(*l->def, 1.f, rig2.resolver());
    CHECK(nearQ(rig2.a->getLocalRotation(), 0.70710678f, -0.70710678f, 0, 0));
}

TEST_CASE(mirror_inverse_pair_post_multiplies) {
    auto l = load("tests/mir/inverse", mirrorDef("biped", "inverse"), "m");
    MirrorRig rig;
    rig.b->setRotation(Quaternion(0, 0, 0.70710678f, 0.70710678f));
    world::ik::applyMirror(*l->def, 1.f, rig.resolver());
    CHECK(nearQ(rig.a->getLocalRotation(), 0.70710678f, 0.70710678f, 0, 0));
    CHECK(nearV(rig.a->getLocalPosition(), Vector3(-1, -2, -3)));
}

TEST_CASE(mirror_blends_by_the_fade_weight) {
    auto l = load("tests/mir/blend", mirrorDef("biped", ""), "m");
    MirrorRig rig;
    const Quaternion q = rotZ(60.f);
    rig.b->setRotation(q);
    world::ik::applyMirror(*l->def, 0.5f, rig.resolver());
    CHECK(nearV(rig.a->getLocalPosition(), Vector3(-0.5f, -1, -1.5f)));
    CHECK(near(yawOf(rig.a), 30.f, 1e-2f));
    MirrorRig untouched;
    world::ik::applyMirror(*l->def, 0.f, untouched.resolver());
    CHECK(nearV(untouched.b->getLocalPosition(), Vector3(1, 2, 3)));
}

TEST_CASE(mirror_apply_follows_the_instance_fade_and_ignores_non_biped_config) {
    auto l = load("tests/mir/apply", mirrorDef("biped", ""), "m");
    MirrorRig rig;
    world::ik::apply(*l->def, *l->inst, rig.resolver());   // blend() == 0
    CHECK(nearV(rig.a->getLocalPosition(), Vector3(0, 0, 0)));
    l->inst->fadeIn(0.f);
    world::ik::apply(*l->def, *l->inst, rig.resolver());
    CHECK(nearV(rig.a->getLocalPosition(), Vector3(-1, -2, -3)));
    auto n = load("tests/mir/apply2", mirrorDef("other", ""), "m");
    MirrorRig rig2;
    n->inst->fadeIn(0.f);
    world::ik::apply(*n->def, *n->inst, rig2.resolver());
    CHECK(nearV(rig2.a->getLocalPosition(), Vector3(0, 0, 0)));
    CHECK(nearV(rig2.b->getLocalPosition(), Vector3(1, 2, 3)));
}
