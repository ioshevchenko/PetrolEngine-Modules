// StateInstance is the polymorphic per-segment playback object (Diesel: MixStateInstance /
// CrossfadeStateInstance). Phase 2 — MixStateInstance owns a normalized relTime, a weight-blended
// duration, and samples each member clip at relTime * its own length; these lock that contract.
#include "test_main.hpp"
#include "render/StateInstance.hpp"
#include "render/AnimationOptions.hpp"
#include "core/Math/Hash64.hpp"

#include <cmath>
#include <memory>
#include <optional>
#include <vector>

using render::AnimationBlender;
using render::AnimationClip;
using render::MixMember;
using render::MixStateInstance;
using render::PoseFrame;
using render::StateInstance;

namespace {
    std::shared_ptr<AnimationClip> makeClip(float duration) {
        auto c = std::make_shared<AnimationClip>();
        c->duration = duration;
        return c;
    }
}

TEST_CASE(mix_state_instance_plays_and_evaluates_a_clip) {
    constexpr uint64_t HIPS = 0xB0FE0001;
    auto clip = makeClip(1.0f);
    clip->tracks = { { HIPS, {{0.f, 0.f, 3.f, 0.f}}, {} } };

    MixStateInstance mix;
    CHECK(!mix.active());

    mix.configure({ {clip, 0xB0FE0002, "", 1.f, std::nullopt, true, nullptr, false} }, true);
    mix.advance(0.3f);
    CHECK(mix.active());
    CHECK(mix.isClipPlaying(0xB0FE0002));

    PoseFrame frame;
    mix.evaluate(frame);
    bool hasHips = false;
    for (const auto& b : frame.bones) if (b.boneNameHash == HIPS) hasHips = true;
    CHECK(hasHips);
}

TEST_CASE(mix_state_instance_forwards_time_and_speed_through_the_normalized_timebase) {
    auto clip = makeClip(2.0f);
    clip->tracks = { { 0xB0FE0010, {{0.f, 0.f, 1.f, 0.f}}, {} } };

    MixStateInstance mix;
    mix.configure({ {clip, 0xB0FE0011, "", 1.f, std::nullopt, true, nullptr, false} }, false);
    mix.setSpeed(2.0f);
    CHECK(mix.speed() == 2.0f);
    mix.advance(0.5f);                 // 0.5s * 2x / 2.0s dur = 0.5 phase -> 1.0s
    CHECK(std::fabs(mix.activeTimeSeconds() - 1.0f) < 1e-3f);
    mix.setTimeFraction(0.0f);
    CHECK(mix.activeTimeFraction() < 1e-4f);
}

TEST_CASE(mix_blended_duration_is_the_weighted_mean_of_member_lengths) {
    auto shortC = std::make_shared<AnimationClip>(); shortC->duration = 1.0f;
    auto longC  = std::make_shared<AnimationClip>(); longC->duration  = 2.0f;
    shortC->tracks = { {0xD1, {{0.f,0,0,0},{1.f,10,0,0}}, {}} };
    longC->tracks  = { {0xD2, {{0.f,0,0,0},{2.f,20,0,0}}, {}} };

    MixStateInstance m;
    m.configure({ {shortC, 0xD1, "", 1.f, std::nullopt, true, nullptr, false, 0xD101},
                  {longC,  0xD2, "", 1.f, std::nullopt, true, nullptr, false, 0xD102} }, true);
    m.advance(0.0f);
    CHECK(std::fabs(m.blendedDuration() - 1.5f) < 1e-4f);   // (1*1 + 2*1)/2
}

TEST_CASE(mix_members_sync_to_the_same_normalized_phase) {
    auto a = std::make_shared<AnimationClip>(); a->duration = 1.0f;
    auto b = std::make_shared<AnimationClip>(); b->duration = 3.0f;
    a->tracks = { {0xE1, {{0.f,0,0,0},{1.f, 0,10,0}}, {}} };
    b->tracks = { {0xE2, {{0.f,0,0,0},{3.f, 0,30,0}}, {}} };
    MixStateInstance m;
    m.configure({ {a,0xE1,"",1.f,std::nullopt,true,nullptr,false,0xE101},
                  {b,0xE2,"",1.f,std::nullopt,true,nullptr,false,0xE102} }, true);
    m.advance(0.0f);
    m.setTimeFraction(0.5f);      // half-phase
    PoseFrame f; m.evaluate(f);
    float ay = -1, by = -1;
    for (auto& p : f.bones) { if (p.boneNameHash==0xE1) ay=p.py; if (p.boneNameHash==0xE2) by=p.py; }
    CHECK(std::fabs(ay - 5.f)  < 0.5f);   // clip a at its own 0.5s -> ~5
    CHECK(std::fabs(by - 15.f) < 1.5f);   // clip b at its own 1.5s -> ~15
}

TEST_CASE(mix_speed_scales_the_normalized_advance) {
    auto c = std::make_shared<AnimationClip>(); c->duration = 2.0f;
    c->tracks = { {0xF1, {{0.f,0,0,0},{2.f, 0,0,0}}, {}} };
    MixStateInstance m;
    m.configure({ {c,0xF1,"",1.f,std::nullopt,true,nullptr,false} }, false);
    m.setSpeed(2.0f);
    m.advance(0.5f);             // 0.5s * 2x / 2.0s dur = 0.5 phase
    CHECK(std::fabs(m.activeTimeFraction() - 0.5f) < 1e-3f);
}

TEST_CASE(mix_reports_crossed_clip_trigger_names) {
    const uint64_t grab = core::math::Hash64::hashString("mag_grab", 0);
    const uint64_t insert = core::math::Hash64::hashString("mag_insert", 0);
    auto clip = makeClip(1.f);
    clip->triggers = {{0.2f, grab}, {0.4f, insert}};
    MixStateInstance mix;
    mix.configure({{clip, 0x7101, "", 1.f, std::nullopt, true, nullptr, false, 0x7102}}, true);

    mix.advance(0.5f);
    CHECK(mix.crossedTrigger(grab));
    CHECK(mix.crossedTrigger(insert));
}

TEST_CASE(mix_emits_wrapped_trigger_once_and_suppresses_zero_weight_members) {
    const uint64_t wrapped = core::math::Hash64::hashString("wrapped", 0);
    const uint64_t muted = core::math::Hash64::hashString("muted", 0);
    auto live = makeClip(1.f); live->triggers = {{0.1f, wrapped}};
    auto zero = makeClip(1.f); zero->triggers = {{0.05f, muted}};
    MixStateInstance mix;
    mix.configure({{live, 0x7201, "live", 1.f, std::nullopt, true, nullptr, false, 0x7203},
                   {zero, 0x7202, "zero", 1.f, std::nullopt, true, nullptr, false, 0x7204}}, true);
    mix.setParam(core::math::Hash64::hashString("live", 0), 1.f);
    mix.setParam(core::math::Hash64::hashString("zero", 0), 0.f);
    mix.setTimeFraction(0.8f);

    mix.advance(0.35f);
    CHECK(mix.crossedTrigger(wrapped));
    CHECK(!mix.crossedTrigger(muted));
}

TEST_CASE(timeblend_collects_triggers_only_from_children_with_nonzero_contribution) {
    const uint64_t outA = core::math::Hash64::hashString("out_a", 0);
    const uint64_t outB = core::math::Hash64::hashString("out_b", 0);
    const uint64_t outC = core::math::Hash64::hashString("out_c", 0);
    const uint64_t inA = core::math::Hash64::hashString("in_a", 0);
    const uint64_t inB = core::math::Hash64::hashString("in_b", 0);
    const uint64_t inC = core::math::Hash64::hashString("in_c", 0);
    auto outgoingClip = makeClip(1.f);
    outgoingClip->triggers = {{0.1f, outA}, {0.4f, outB}, {0.7f, outC}};
    auto incomingClip = makeClip(1.f);
    incomingClip->triggers = {{0.1f, inA}, {0.4f, inB}, {0.7f, inC}};
    auto outgoing = std::make_unique<MixStateInstance>();
    outgoing->configure({{outgoingClip, 0x7301, "", 1.f, std::nullopt, true,
                          nullptr, false, 0x7303}}, true);
    auto incoming = std::make_unique<MixStateInstance>();
    incoming->configure({{incomingClip, 0x7302, "", 1.f, std::nullopt, true,
                          nullptr, false, 0x7304}}, true);
    render::CrossfadeStateInstance blend(std::move(outgoing), std::move(incoming));

    blend.setFactor(0.f);
    blend.advance(0.2f);
    CHECK(blend.crossedTrigger(outA));
    CHECK(!blend.crossedTrigger(inA));

    blend.setFactor(0.5f);
    blend.advance(0.3f);
    CHECK(blend.crossedTrigger(outB));
    CHECK(blend.crossedTrigger(inB));

    blend.setFactor(1.f);
    blend.advance(0.3f);
    CHECK(!blend.crossedTrigger(outC));
    CHECK(blend.crossedTrigger(inC));
}

TEST_CASE(loop_trigger_at_phase_one_fires_at_the_next_cycle_boundary) {
    const uint64_t boundary = core::math::Hash64::hashString("boundary", 0);
    auto clip = makeClip(1.f);
    clip->triggers = {{1.f, boundary}};
    MixStateInstance mix;
    mix.configure({{clip, 0x7401, "", 1.f, std::nullopt, true,
                    nullptr, false, 0x7402}}, true);

    mix.advance(1.f);
    CHECK(!mix.crossedTrigger(boundary)); // [0,1) excludes the endpoint
    mix.advance(0.01f);
    CHECK(mix.crossedTrigger(boundary));  // [1,1.01) includes it exactly once
}

// Regression (fix wave #1): a playPath-equivalent (configure a single member) must survive the
// next advance() and keep advancing — a raw blender layer was rebuilt away by resample().
TEST_CASE(mix_single_member_survives_advance_and_keeps_advancing) {
    constexpr uint64_t BONE = 0x5150B001;
    constexpr uint64_t PATH = 0x5150B0DE;
    auto clip = makeClip(2.0f);
    clip->tracks = { { BONE, {{0.f, 0.f, 0.f, 0.f}, {2.f, 0.f, 20.f, 0.f}}, {} } };
    MixStateInstance m;
    m.configure({ {clip, PATH, "", 1.f, std::nullopt, true, nullptr, false} }, true);
    m.advance(0.5f);                       // 0.5s / 2.0s dur = 0.25 phase
    CHECK(m.isClipPlaying(PATH));          // still present after the rebuild
    CHECK(m.activeTimeFraction() > 0.f);   // time advanced
    PoseFrame f; m.evaluate(f);
    float y = -1.f;
    for (const auto& p : f.bones) if (p.boneNameHash == BONE) y = p.py;
    CHECK(y > 0.f);                        // sampled past t=0
}

// fix wave #4: <anim time> is a normalized phase, not seconds.
TEST_CASE(mix_fixed_phase_samples_at_phase_times_length) {
    constexpr uint64_t BONE = 0x5150C003;
    auto clip = makeClip(2.0f);
    clip->tracks = { { BONE, {{0.f, 0.f, 0.f, 0.f}, {2.f, 0.f, 40.f, 0.f}}, {} } };
    MixStateInstance m;
    m.configure({ {clip, 0x5150C0DE, "", 1.f, std::optional<float>(1.f), true, nullptr, false} }, true);
    m.setTimeFraction(0.1f);              // state phase nowhere near the end
    PoseFrame f; m.evaluate(f);
    float y = -1.f;
    for (const auto& p : f.bones) if (p.boneNameHash == BONE) y = p.py;
    CHECK(std::fabs(y - 40.f) < 1e-2f);   // phase 1.0 * 2.0s -> the clip's end
}

// fix wave #2: a member with weight but a non-positive duration must not produce inf/NaN.
TEST_CASE(mix_zero_duration_member_does_not_poison_the_timebase) {
    auto good = makeClip(1.0f);
    good->tracks = { { 0x5150D101, {{0.f, 0.f, 0.f, 0.f}, {1.f, 0.f, 10.f, 0.f}}, {} } };
    auto bad = makeClip(0.0f);
    bad->tracks = { { 0x5150D102, {{0.f, 0.f, 0.f, 0.f}}, {} } };
    MixStateInstance m;
    m.configure({ {bad,  0x5150D102, "", 1.f, std::nullopt, true, nullptr, false, 0xD201},
                  {good, 0x5150D101, "", 1.f, std::nullopt, true, nullptr, false, 0xD202} }, true);
    m.advance(0.25f);
    CHECK(std::isfinite(m.blendedDuration()));
    CHECK(std::fabs(m.blendedDuration() - 1.0f) < 1e-4f);
    CHECK(std::isfinite(m.activeTimeFraction()));
    CHECK(m.activeTimeFraction() > 0.f);
}

TEST_CASE(mix_with_all_zero_weights_emits_no_pose) {
    constexpr uint64_t BONE = 0xA100;
    auto clip = makeClip(1.f);
    clip->tracks = {{BONE, {{0.f, 4.f, 0.f, 0.f}}, {}}};
    render::MixStateInstance mix;
    mix.configure({{clip, 0xC100, "weapon", 1.f, std::nullopt, true, nullptr,
                    false, 0x501}}, true);
    mix.setParam(core::math::Hash64::hashString("weapon", 0), 0.f);
    mix.advance(0.f);
    render::PoseFrame out;
    mix.evaluate(out);
    CHECK(out.bones.empty());
}

namespace {
    PoseFrame glockAliasFrame(bool loop, std::optional<float> fixedPhase) {
    constexpr uint64_t WEAPON_RIGHT = 0xA1100001;
    constexpr uint64_t GLOCK_CLIP = 0xC1;
    auto clip = makeClip(1.f);
    clip->tracks = {{WEAPON_RIGHT, {{0.f, 12.f, 0.f, 0.f}}, {}}};
    auto mask = std::make_shared<render::BoneMask>();
    mask->weights[WEAPON_RIGHT] = 1.f;

    MixStateInstance mix;
    mix.configure({
        {clip, GLOCK_CLIP, "glock",     1.f, fixedPhase, true, mask, false, 0x101},
        {clip, GLOCK_CLIP, "deagle",    1.f, fixedPhase, true, mask, false, 0x102},
        {clip, GLOCK_CLIP, "colt_1911", 1.f, fixedPhase, true, mask, false, 0x103},
        {clip, GLOCK_CLIP, "pmm",       1.f, fixedPhase, true, mask, false, 0x104},
        {clip, GLOCK_CLIP, "welrod",    1.f, fixedPhase, true, mask, false, 0x105},
    }, loop);
    mix.setParam(core::math::Hash64::hashString("glock", 0), 1.f);
    mix.advance(0.f);

    PoseFrame frame;
    mix.evaluate(frame);
    return frame;
    }
}

TEST_CASE(mix_keeps_the_glock_alias_pose_in_idle_configuration) {
    constexpr uint64_t WEAPON_RIGHT = 0xA1100001;
    const PoseFrame frame = glockAliasFrame(true, std::nullopt);
    CHECK(frame.bones.size() == 1);
    CHECK(frame.bones[0].boneNameHash == WEAPON_RIGHT);
}

TEST_CASE(mix_keeps_the_glock_alias_pose_in_equip_configuration) {
    constexpr uint64_t WEAPON_RIGHT = 0xA1100001;
    const PoseFrame frame = glockAliasFrame(false, 0.25f);
    CHECK(frame.bones.size() == 1);
    CHECK(frame.bones[0].boneNameHash == WEAPON_RIGHT);
}

TEST_CASE(mix_keeps_the_glock_alias_pose_in_unequip_configuration) {
    constexpr uint64_t WEAPON_RIGHT = 0xA1100001;
    const PoseFrame frame = glockAliasFrame(false, 0.75f);
    CHECK(frame.bones.size() == 1);
    CHECK(frame.bones[0].boneNameHash == WEAPON_RIGHT);
}

TEST_CASE(mix_state_instance_is_a_state_instance) {
    std::unique_ptr<StateInstance> si = std::make_unique<MixStateInstance>();
    CHECK(!si->active());
}

using render::CrossfadeStateInstance;

namespace {
    std::unique_ptr<MixStateInstance> mixWith(uint64_t bone, float y) {
        auto clip = std::make_shared<AnimationClip>();
        clip->duration = 1.0f;
        clip->tracks = { { bone, {{0.f, 0.f, y, 0.f}}, {} } };
        auto m = std::make_unique<MixStateInstance>();
        m->configure({ {clip, bone ^ 0xABCDu, "", 1.f, std::nullopt, true, nullptr, false} }, true);
        m->advance(0.2f);
        return m;
    }
    std::unique_ptr<MixStateInstance> mixWithMasked(uint64_t bone, float y, float maskWeight) {
        auto clip = std::make_shared<AnimationClip>();
        clip->duration = 1.0f;
        clip->tracks = { { bone, {{0.f, 0.f, y, 0.f}}, {} } };
        auto mask = std::make_shared<render::BoneMask>();
        mask->weights[bone] = maskWeight;
        mask->defaultWeight = 0.f;
        auto m = std::make_unique<MixStateInstance>();
        m->configure({ {clip, bone ^ 0xABCDu, "", 1.f, std::nullopt, true, mask, false} }, true);
        m->advance(0.2f);
        return m;
    }
    float boneY(const PoseFrame& f, uint64_t bone) {
        for (const auto& b : f.bones) if (b.boneNameHash == bone) return b.py;
        return -999.f;
    }
}

TEST_CASE(as_mix_reaches_through_a_time_blend_to_the_incoming_mix) {
    constexpr uint64_t B = 0xC0FEA001;
    auto out = mixWith(B, 1.f);
    auto in  = mixWith(B, 5.f);
    MixStateInstance* inRaw = in.get();
    CrossfadeStateInstance tb(std::move(out), std::move(in));

    CHECK(tb.asMix() == inRaw);                 // reaches the incoming mix
    const StateInstance& ctb = tb;
    CHECK(ctb.asMix() == inRaw);

    MixStateInstance m;
    CHECK(m.asMix() == &m);                     // a plain mix returns itself
}

TEST_CASE(time_blend_factor_zero_is_pure_outgoing) {
    constexpr uint64_t B = 0xB1E0D001;
    CrossfadeStateInstance tb(mixWith(B, 1.f), mixWith(B, 5.f));
    tb.setFactor(0.0f);
    PoseFrame f; tb.evaluate(f);
    CHECK(std::fabs(boneY(f, B) - 1.f) < 1e-3f);
}

TEST_CASE(time_blend_factor_one_is_pure_incoming) {
    constexpr uint64_t B = 0xB1E0D002;
    CrossfadeStateInstance tb(mixWith(B, 1.f), mixWith(B, 5.f));
    tb.setFactor(1.0f);
    PoseFrame f; tb.evaluate(f);
    CHECK(std::fabs(boneY(f, B) - 5.f) < 1e-3f);
}

TEST_CASE(time_blend_factor_half_is_midpoint) {
    constexpr uint64_t B = 0xB1E0D003;
    CrossfadeStateInstance tb(mixWith(B, 1.f), mixWith(B, 5.f));
    tb.setFactor(0.5f);
    PoseFrame f; tb.evaluate(f);
    CHECK(std::fabs(boneY(f, B) - 3.f) < 1e-3f);
}

TEST_CASE(time_blend_take_incoming_hands_over_the_live_mix) {
    constexpr uint64_t B = 0xC0FFEE01;
    auto in = mixWith(B, 5.f);
    MixStateInstance* inRaw = in.get();
    CrossfadeStateInstance tb(mixWith(B, 1.f), std::move(in));
    std::unique_ptr<StateInstance> taken = tb.takeIncoming();
    CHECK(taken.get() == inRaw);
    CHECK(tb.asMix() == nullptr);   // incoming is gone
}

TEST_CASE(time_blend_propagates_bone_coverage_across_the_factor) {
    constexpr uint64_t B = 0xB1E0D0C0;
    // outgoing asserts B at coverage 1.0 (unmasked), incoming at 0.85 (fractional mask). At factor
    // 0.5 the blended bone reports coverage lerp(1.0, 0.85, 0.5) = 0.925 — a fractional-mask state
    // fading IN ramps its base show-through with the crossfade instead of snapping to full assert.
    CrossfadeStateInstance tb(mixWith(B, 1.f), mixWithMasked(B, 5.f, 0.85f));
    tb.setFactor(0.5f);
    PoseFrame f; tb.evaluate(f);
    float cov = -1.f;
    for (const auto& p : f.bones) if (p.boneNameHash == B) cov = p.coverage;
    CHECK(std::fabs(cov - 0.925f) < 1e-3f);
}

TEST_CASE(time_blend_stop_stops_both_children) {
    constexpr uint64_t B = 0xC0FFEE02;
    CrossfadeStateInstance tb(mixWith(B, 1.f), mixWith(B, 5.f));
    tb.stop();
    CHECK(!tb.active());
}

// Task 3 (deferred coverage): a bone rotation present on BOTH sides nlerps toward the incoming
// orientation by m_factor.
TEST_CASE(time_blend_rotation_nlerps_by_factor) {
    constexpr uint64_t B = 0xC0DE01;
    auto out = std::make_shared<AnimationClip>(); out->duration = 1.f;
    auto in  = std::make_shared<AnimationClip>(); in->duration  = 1.f;
    out->tracks = { {B, {}, {{0.f, 0.f, 0.f, 0.f, 1.f}}} };                 // identity
    in->tracks  = { {B, {}, {{0.f, 0.f, 0.70710678f, 0.f, 0.70710678f}}} }; // 90deg about Y
    auto mo = std::make_unique<MixStateInstance>(); mo->configure({{out,B,"",1.f,std::nullopt,true,nullptr,false}}, true); mo->advance(0.f);
    auto mi = std::make_unique<MixStateInstance>(); mi->configure({{in, B,"",1.f,std::nullopt,true,nullptr,false}}, true); mi->advance(0.f);
    CrossfadeStateInstance tb(std::move(mo), std::move(mi));
    tb.setFactor(0.5f);
    PoseFrame f; tb.evaluate(f);
    float qy = 0, qw = 1;
    for (auto& p : f.bones) if (p.boneNameHash == B) { qy = p.qy; qw = p.qw; }
    CHECK(qy > 0.f && qy < 0.71f && qw > 0.71f && qw < 1.f);   // between identity and 90deg
}

// Task 3 (deferred coverage): PINS the Plan-A behaviour — a bone present in only ONE child is
// emitted at its full value regardless of m_factor (no fade toward "absent").
TEST_CASE(time_blend_bone_in_one_child_only_fades_with_factor) {
    constexpr uint64_t ONLY_IN = 0xC0DE02;
    auto in = mixWith(ONLY_IN, 8.f);
    CrossfadeStateInstance tb(std::make_unique<MixStateInstance>(), std::move(in));
    tb.setFactor(0.25f);
    PoseFrame f; tb.evaluate(f);
    float y = -1; for (auto& p : f.bones) if (p.boneNameHash == ONLY_IN) y = p.py;
    // spec-sanctioned Plan-A behaviour: bone present in one child emits at full value.
    // If Plan C changes TimeBlend to fade a one-sided bone toward "absent", update this to y≈2.
    CHECK(std::fabs(y - 8.f) < 1e-3f);
}

// Spec S6 / behavior option: state_length_contrib="false" only shortens the mix length when
// honorStateLengthContrib is opted in. The default sums every
// weighted member, so both members contribute.
TEST_CASE(mix_state_length_contrib_is_opt_in) {
    auto shortClip = makeClip(1.0f);
    auto longClip = makeClip(3.0f);
    const auto members = [&]() {
        return std::vector<MixMember>{
            {shortClip, 0x5101, "", 1.f, std::nullopt, true,  nullptr, false, 1},
            {longClip,  0x5102, "", 1.f, std::nullopt, false, nullptr, false, 2}};
    };

    MixStateInstance defaultMix;
    defaultMix.configure(members(), true);
    CHECK(std::fabs(defaultMix.blendedDuration() - 2.0f) < 1e-5f);

    render::AnimationBehaviorOptions options;
    options.honorStateLengthContrib = true;
    MixStateInstance honoredMix;
    honoredMix.setBehaviorOptions(options);
    honoredMix.configure(members(), true);
    CHECK(std::fabs(honoredMix.blendedDuration() - 1.0f) < 1e-5f);
}

// ---- Pass 7: Mix dominant-member triggers and mixRate ----------------------------------------------------

TEST_CASE(mix_trigger_keys_query_only_the_dominant_member) {
    const uint64_t ta = core::math::Hash64::hashString("p7_ta", 0);
    const uint64_t tb = core::math::Hash64::hashString("p7_tb", 0);
    auto a = makeClip(1.f); a->triggers = {{0.2f, ta}};
    auto b = makeClip(1.f); b->triggers = {{0.2f, tb}};
    MixStateInstance mix;
    mix.configure({{a, 0x7301, "", 0.3f, std::nullopt, true, nullptr, false, 0x7303},
                   {b, 0x7302, "", 0.7f, std::nullopt, true, nullptr, false, 0x7304}}, true);
    mix.advance(0.5f);
    CHECK(mix.crossedTrigger(tb));
    CHECK(!mix.crossedTrigger(ta));
    CHECK(mix.triggerInWindow(tb, 0.0, 0.5));
    CHECK(!mix.triggerInWindow(ta, 0.0, 0.5));
}

TEST_CASE(mix_dominant_member_is_the_first_strictly_largest_weight) {
    const uint64_t ta = core::math::Hash64::hashString("p7_tie_a", 0);
    const uint64_t tb = core::math::Hash64::hashString("p7_tie_b", 0);
    auto a = makeClip(1.f); a->triggers = {{0.2f, ta}};
    auto b = makeClip(1.f); b->triggers = {{0.2f, tb}};
    MixStateInstance mix;
    mix.configure({{a, 0x7311, "", 0.5f, std::nullopt, true, nullptr, false, 0x7313},
                   {b, 0x7312, "", 0.5f, std::nullopt, true, nullptr, false, 0x7314}}, true);
    mix.advance(0.5f);
    CHECK(mix.crossedTrigger(ta));      // tie: the first member wins
    CHECK(!mix.crossedTrigger(tb));
    CHECK(mix.triggerInWindow(ta, 0.0, 0.5));
    CHECK(!mix.triggerInWindow(tb, 0.0, 0.5));
}

TEST_CASE(mix_rate_advances_at_the_weighted_mean_frequency) {
    MixStateInstance mix;
    mix.configure({{makeClip(1.f), 0x7321, "", 0.5f, std::nullopt, true, nullptr, false, 0x7323},
                   {makeClip(3.f), 0x7322, "", 0.5f, std::nullopt, true, nullptr, false, 0x7324}}, true);
    mix.advance(0.1f);
    // Σ(w/len)/Σw = (0.5/1 + 0.5/3)/1 = 2/3 cycles per second, not 1/L = 0.5.
    CHECK(std::fabs(mix.activeTimeFraction() - 0.1f * (2.f / 3.f)) < 1e-5f);
}

TEST_CASE(mix_rate_skips_length_masked_members_in_both_sums_when_opted_in) {
    const auto run = [&](bool honorStateLengthContrib) {
        render::AnimationBehaviorOptions options;
        options.honorStateLengthContrib = honorStateLengthContrib;
        MixStateInstance mix;
        mix.setBehaviorOptions(options);
        mix.configure({{makeClip(1.f), 0x7331, "", 0.5f, std::nullopt, true, nullptr, false, 0x7333},
                       {makeClip(3.f), 0x7332, "", 0.5f, std::nullopt, false, nullptr, false, 0x7334}}, true);
        mix.advance(0.1f);
        return mix.activeTimeFraction();
    };
    CHECK(std::fabs(run(true) - 0.1f) < 1e-5f);                  // only the 1 s member
    CHECK(std::fabs(run(false) - 0.1f * (2.f / 3.f)) < 1e-5f);
}

TEST_CASE(mix_rate_with_zero_total_weight_falls_back_to_unit_rate_without_nan) {
    MixStateInstance mix;
    mix.configure({{makeClip(2.f), 0x7341, "", 0.f, std::nullopt, true, nullptr, false, 0x7343}}, true);
    mix.advance(0.5f);
    const float rel = mix.activeTimeFraction();
    CHECK(std::isfinite(rel));
    CHECK(std::fabs(rel - 0.25f) < 1e-5f);   // mixRate = 1 (native: 1.0 when Σw == 0), L falls back to 2 s
}

TEST_CASE(mix_rate_changes_with_param_driven_weights_on_the_same_advance) {
    const uint64_t wa = core::math::Hash64::hashString("p7_wa", 0);
    MixStateInstance mix;
    mix.configure({{makeClip(1.f), 0x7351, "p7_wa", 1.f, std::nullopt, true, nullptr, false, 0x7353},
                   {makeClip(4.f), 0x7352, "", 1.f, std::nullopt, true, nullptr, false, 0x7354}}, true);
    mix.setParam(wa, 0.f);                // member 0 muted: only the 4 s member remains
    mix.advance(1.f);
    CHECK(std::fabs(mix.activeTimeFraction() - 0.25f) < 1e-5f);
}

// ---- DELTA root path: cycle matrix, per-controller offset, loop wrap ---------------------------------

namespace {
    constexpr float kPi = 3.14159265358979f;
    // Root clip: position (px0,py0,0) -> (px1,py1,0) over `duration`, yaw yaw0 -> yaw1 (degrees).
    std::shared_ptr<AnimationClip> makeRootClip(float duration, float px0, float py0, float px1,
                                                float py1, float yaw0, float yaw1) {
        auto c = makeClip(duration);
        render::AnimationTrack t;
        t.boneNameHash = core::math::Hash64::hashString("root_point", 0);
        t.positionKeys = {{0.f, px0, py0, 0.f}, {duration, px1, py1, 0.f}};
        const auto q = [](float d) { return std::pair<float, float>{std::sin(d * kPi / 360.f), std::cos(d * kPi / 360.f)}; };
        t.rotationKeys = {{0.f, 0.f, 0.f, q(yaw0).first, q(yaw0).second},
                          {duration, 0.f, 0.f, q(yaw1).first, q(yaw1).second}};
        c->tracks = {t};
        return c;
    }
}

TEST_CASE(root_cycle_matrix_is_inverse_start_times_end_of_the_clip_root) {
    // Start: yaw 90, p = (1,0,0). End: yaw 90, p = (1,5,0): same orientation, shifted by (0,5,0).
    const auto clip = makeRootClip(2.f, 1.f, 0.f, 1.f, 5.f, 90.f, 90.f);
    const render::RigidXf a = render::clipCycleTransform(*clip);
    CHECK(std::fabs(a.qw - 1.0) < 1e-5 && std::fabs(a.qz) < 1e-5);
    CHECK(std::fabs(a.px) < 1e-4 && std::fabs(a.py - 5.0) < 1e-4 && std::fabs(a.pz) < 1e-4);

    // Pure turn: yaw 0 -> 90 over the cycle, no translation: A = yaw 90 (about the origin).
    const auto turn = makeRootClip(1.f, 0.f, 0.f, 0.f, 0.f, 0.f, 90.f);
    const render::RigidXf t = render::clipCycleTransform(*turn);
    CHECK(std::fabs(t.qz - std::sin(45.f * kPi / 180.f)) < 1e-5);
    CHECK(std::fabs(t.qw - std::cos(45.f * kPi / 180.f)) < 1e-5);

    // Start rotated, end translated: A(x) = Mend(M0^-1(x)); the start point itself maps to the end.
    const auto mixed = makeRootClip(1.f, 2.f, 0.f, 12.f, 3.f, 0.f, 90.f);
    const render::RigidXf m = render::clipCycleTransform(*mixed);
    double x, y, z;
    m.rotate(2.0, 0.0, 0.0, x, y, z);   // rot part of A applied to the start point...
    x += m.px; y += m.py; z += m.pz;    // ...A(start position) must be the end position
    CHECK(std::fabs(x - 12.0) < 1e-4 && std::fabs(y - 3.0) < 1e-4);

    // A clip without a root track gives the identity.
    const render::RigidXf id = render::clipCycleTransform(*makeClip(1.f));
    CHECK(id.qw == 1.0 && id.px == 0.0 && id.py == 0.0 && id.qz == 0.0);
}

TEST_CASE(single_state_loop_wrap_composes_the_cycle_matrix_into_the_controller_offset) {
    const auto clip = makeRootClip(1.f, 0.f, 0.f, 10.f, 0.f, 0.f, 90.f);
    MixStateInstance mix;
    mix.configure({{clip, 0x7401, "", 1.f, std::nullopt, true, nullptr, false, 0x7402}}, true);
    const render::RigidXf root;   // identity animator root
    mix.animatorStep(root);       // aligns the controller: offset = root * C(0)^-1 = identity
    CHECK(std::fabs(mix.controllerOffsetForTest(0).qw - 1.0) < 1e-6);
    mix.advance(0.6f); mix.animatorStep(root);
    CHECK(std::fabs(mix.controllerTimeForTest(0) - 0.6f) < 1e-5f);
    CHECK(std::fabs(mix.controllerOffsetForTest(0).qz) < 1e-6);        // no wrap yet
    mix.advance(0.6f);                                                // wraps: rel 1.2 -> 0.2
    // Wrap frame: time -= length, offset = A * offset; the animator step then sets prevTime = the
    // negative time (the sampler clamps it to key 0) and time = 0.2.
    CHECK(std::fabs(mix.controllerOffsetForTest(0).qz - std::sin(45.f * kPi / 180.f)) < 1e-5);
    mix.animatorStep(root);
    CHECK(std::fabs(mix.controllerTimeForTest(0) - 0.2f) < 1e-5f);
    std::vector<render::RootControllerSample> s;
    mix.collectRootControllers(s);
    CHECK(s.size() == 1 && s[0].hasPos && s[0].hasRot);
    // The delta is sample(0.2) - sample(clamped prev = 0), rotated by the offset (yaw 90 about Z).
    const render::TrackSample at = render::sampleTrack(clip->tracks[0], 0.2f);
    const render::TrackSample at0 = render::sampleTrack(clip->tracks[0], 0.f);
    const float dxClip = at.px - at0.px;
    CHECK(std::fabs(s[0].dx - 0.0) < 1e-4);                           // +X rotated 90 deg -> +Y
    CHECK(std::fabs(s[0].dy - dxClip) < 1e-4);
}

TEST_CASE(mix_loop_wrap_applies_each_members_own_cycle_matrix) {
    const auto a = makeRootClip(1.f, 0.f, 0.f, 4.f, 0.f, 0.f, 90.f);
    const auto b = makeRootClip(2.f, 0.f, 0.f, 8.f, 0.f, 0.f, 40.f);
    MixStateInstance mix;
    mix.configure({{a, 0x7411, "", 0.5f, std::nullopt, true, nullptr, false, 0x7413},
                   {b, 0x7412, "", 0.5f, std::nullopt, true, nullptr, false, 0x7414}}, true);
    const render::RigidXf root;
    mix.animatorStep(root);
    for (int i = 0; i < 40 && std::fabs(mix.controllerOffsetForTest(0).qz) < 1e-6; ++i) {
        mix.advance(0.1f);
        mix.animatorStep(root);
    }
    CHECK(std::fabs(mix.controllerOffsetForTest(0).qz - std::sin(45.f * kPi / 180.f)) < 1e-5);   // member 0: 90 deg
    CHECK(std::fabs(mix.controllerOffsetForTest(1).qz - std::sin(20.f * kPi / 180.f)) < 1e-5);   // member 1: 40 deg
    // Both clocks were wrapped by their own length.
    CHECK(mix.controllerTimeForTest(0) >= 0.f && mix.controllerTimeForTest(0) < 1.f);
    CHECK(mix.controllerTimeForTest(1) >= 0.f && mix.controllerTimeForTest(1) < 2.f);
}

TEST_CASE(controller_alignment_maps_the_clip_start_onto_the_animator_root) {
    // Offset = inverse(C(time)) * root, so the aligned absolute rotation at the
    // controller's start equals the animator root rotation (no jump when a state starts).
    const auto clip = makeRootClip(1.f, 3.f, 0.f, 9.f, 0.f, 30.f, 30.f);
    MixStateInstance mix;
    mix.configure({{clip, 0x7421, "", 1.f, std::nullopt, true, nullptr, false, 0x7422}}, true);
    const render::RigidXf root = render::RigidXf::make(0, 0, std::sin(10.0 * kPi / 180.0),
                                                       std::cos(10.0 * kPi / 180.0), 5, 6, 0);
    mix.animatorStep(root);
    mix.advance(0.0f);
    mix.animatorStep(root);
    std::vector<render::RootControllerSample> s;
    mix.collectRootControllers(s);
    CHECK(s.size() == 1 && s[0].hasRot);
    CHECK(std::fabs(s[0].qz - std::sin(10.0 * kPi / 180.0)) < 1e-5);
    CHECK(std::fabs(s[0].qw - std::cos(10.0 * kPi / 180.0)) < 1e-5);
}
