// Unit:anim_state_machine() wiring tests.
//
// Covers the AnimationStateMachine-level wiring these WorldBinding.cpp fixes are built on:
//   - segmentRelativeTime/segmentRealTime/stateSpeed/setStateSpeed: the segment-hash and state-hash
//     value queries set_speed/get_speed/segment_relative_time/segment_real_time need
//     (copmovement.lua:988-1003), now running on the normalized timebase.
//   - state_name_to_index/index_to_state_name: previously ABSENT from the `sm` table entirely —
//     calling either threw "attempt to call a nil value" right inside real cop/ally save/load code
//     paths (copactionwalk.lua, copactionidle.lua, copactionact.lua). These must never throw and
//     must round-trip for a real registered state name.
//
// loadStatesAssetBytes lets these tests register real states without a mounted PackageManager/bundle
// tree (no fixture like that exists yet in this project's test suite — see the task report).
#include "test_main.hpp"
#include "render/AnimationStateMachine.hpp"
#include "core/Math/Hash64.hpp"

#include <algorithm>
#include <memory>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

using render::AnimationStateMachine;

namespace {
    std::span<const uint8_t> xmlSpan(const std::string& s) {
        return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    }
}

// ---- segment / state time & speed queries ----------------------------------------------------

TEST_CASE(asm_state_speed_defaults_to_one_when_no_segment_has_that_state) {
    AnimationStateMachine sm;
    CHECK(sm.stateSpeed(0xDEAD) == 1.f);
    sm.setStateSpeed(0xDEAD, 3.f);      // no-op on a miss, must not crash
    CHECK(sm.stateSpeed(0xDEAD) == 1.f);
}

TEST_CASE(asm_segment_relative_time_and_real_time_default_to_zero) {
    AnimationStateMachine sm;
    // Segment never touched at all — lookup-only, returns the neutral without creating anything.
    CHECK(sm.segmentRelativeTime(0x2222) == 0.0f);
    CHECK(sm.segmentRealTime(0x2222) == 0.0f);
    CHECK(sm.segmentRelativeTime(0x2222) == 0.0f);   // repeat: still 0, still non-creating
}

TEST_CASE(asm_segment_time_queries_survive_a_crossfade_placeholder) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("a", 0xA1, 1.f);
    sm.registerTestClip("b", 0xA2, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="s/a" type="loop"><anim name="a"/></state>
        <state name="s/b" type="loop"><anim name="b"/></state>
    </states>)"));
    sm.playState(Hash64::hashString("s/a", 0));
    sm.update(0.25f);
    CHECK(sm.segmentRelativeTime(Hash64::hashString("base", 0)) > 0.f);
    CHECK(sm.segmentRealTime(Hash64::hashString("base", 0)) > 0.f);
    CHECK(sm.stateSpeed(Hash64::hashString("s/a", 0)) == 1.f);
    sm.setStateSpeed(Hash64::hashString("s/a", 0), 2.f);
    CHECK(sm.stateSpeed(Hash64::hashString("s/a", 0)) == 2.f);
}

// Diesel's set_animation_time_all_segments(fraction) is used by CopActionWalk when
// blending a turn back to the middle.  It must seek EVERY active segment to the same
// normalized time, even when their clips have different absolute durations.
TEST_CASE(asm_set_animation_time_all_segments_seeks_every_active_segment_to_fraction) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("base_idle", 0xBACE, 2.f);
    sm.registerTestClip("upper_idle", 0xA11CE, 6.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="s/base" type="loop"><anim name="base_idle"/></state>
        <state name="s/upper" segment="upper_body" type="loop"><anim name="upper_idle"/></state>
    </states>)"));
    sm.playState(Hash64::hashString("s/base", 0));
    sm.playState(Hash64::hashString("s/upper", 0));
    sm.update(0.01f);

    sm.setAnimationTimeAllSegments(0.5f);

    const uint64_t base = Hash64::hashString("base", 0);
    const uint64_t upper = Hash64::hashString("upper_body", 0);
    CHECK(sm.segmentRelativeTime(base) > 0.49f && sm.segmentRelativeTime(base) < 0.51f);
    CHECK(sm.segmentRelativeTime(upper) > 0.49f && sm.segmentRelativeTime(upper) < 0.51f);
    CHECK(sm.segmentRealTime(base) > 0.99f && sm.segmentRealTime(base) < 1.01f);
    CHECK(sm.segmentRealTime(upper) > 2.99f && sm.segmentRealTime(upper) < 3.01f);
}

// play_state(name, at_time): native State::start converts absolute seconds to wrapped normalized
// phase; controller, relative and real time start from that point. Negative/NaN/Inf are ignored.
TEST_CASE(asm_play_state_at_time_seeks_clip_to_seconds) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("clip4", 0xA101, 4.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/seek" type="loop"><anim name="clip4"/></state>
    </states>)"));
    sm.playState(H("p/seek"), 1.5f);
    CHECK(std::fabs(sm.segmentRelativeTime(H("base")) - 0.375f) < 1e-4f);
    CHECK(std::fabs(sm.segmentRealTime(H("base")) - 1.5f) < 1e-3f);
    CHECK(std::fabs(sm.segmentMixForTest(H("base"))->controllerTimeForTest(0) - 1.5f) < 1e-3f);

    // at_time beyond duration wraps (native subtracts integer part): 5.25 / 4 -> 0.3125.
    sm.playState(H("p/seek"), 5.25f);
    CHECK(std::fabs(sm.segmentRelativeTime(H("base")) - 0.3125f) < 1e-4f);
    CHECK(std::fabs(sm.segmentMixForTest(H("base"))->controllerTimeForTest(0) - 1.25f) < 1e-3f);

    // Non-positive / non-finite at_time is a no-op (starts at phase 0).
    sm.playState(H("p/seek"), -2.f);
    CHECK(sm.segmentRelativeTime(H("base")) == 0.f);
    sm.playState(H("p/seek"), std::numeric_limits<float>::quiet_NaN());
    CHECK(sm.segmentRelativeTime(H("base")) == 0.f);
}

TEST_CASE(asm_play_redirect_forwards_at_time_to_entered_state) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("clip4", 0xA102, 4.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="q/idle" type="loop"><anim name="clip4"/><to name="go" redirect="q/target"/></state>
        <state name="q/target" type="loop"><anim name="clip4"/></state>
    </states>)"));
    sm.playState(H("q/idle"));
    const uint64_t entered = sm.playRedirect(H("go"), 5.25f);
    CHECK(entered == H("q/target"));
    CHECK(std::fabs(sm.segmentRelativeTime(H("base")) - 0.3125f) < 1e-4f);
    CHECK(std::fabs(sm.segmentMixForTest(H("base"))->controllerTimeForTest(0) - 1.25f) < 1e-3f);
}

// ---- state_name_to_index / index_to_state_name -------------------------------------------------

// This is the core regression: before this task, neither method existed in WorldBinding.cpp's `sm`
// table at all, so calling them from Lua threw. At the AnimationStateMachine level (what the
// binding now delegates to), an unknown name/index must resolve to a sane sentinel, never crash.
TEST_CASE(asm_state_name_to_index_is_negative_one_for_unknown_name) {
    AnimationStateMachine sm;
    CHECK(sm.stateNameToIndex(0x12345) == -1);
}

TEST_CASE(asm_index_to_state_name_is_zero_for_out_of_range_index) {
    AnimationStateMachine sm;
    CHECK(sm.indexToStateName(0) == 0);
    CHECK(sm.indexToStateName(-1) == 0);
    CHECK(sm.indexToStateName(999) == 0);
}

// Real round trip against actual registered states, loaded from an inline .animation_state_machine
// fragment (bypassing PackageManager via loadStatesAssetBytes — see file header).
TEST_CASE(asm_state_name_to_index_round_trips_for_registered_states) {
    AnimationStateMachine sm;
    // registerStatesRecursive is fed reader->root() (PugiXmlReader::root() == the document's FIRST
    // child only, see PugiXmlReader.cpp), so multiple sibling <state> elements need one wrapping
    // root — matches the real .animation_states file shape (a single top-level element with
    // several <state> children), not a fragment of bare siblings.
    sm.loadStatesAssetBytes(xmlSpan(R"(
        <states>
            <state name="std/idle" type="loop">
                <anim name="idle_anim"/>
            </state>
            <state name="std/walk" type="loop">
                <anim name="walk_anim"/>
            </state>
            <state name="std/run" type="loop">
                <anim name="run_anim"/>
            </state>
        </states>
    )"));

    const uint64_t idleHash = core::math::Hash64::hashString("std/idle", 0);
    const uint64_t walkHash = core::math::Hash64::hashString("std/walk", 0);
    const uint64_t runHash  = core::math::Hash64::hashString("std/run", 0);

    const int idleIdx = sm.stateNameToIndex(idleHash);
    const int walkIdx = sm.stateNameToIndex(walkHash);
    const int runIdx  = sm.stateNameToIndex(runHash);

    CHECK(idleIdx >= 0);
    CHECK(walkIdx >= 0);
    CHECK(runIdx >= 0);
    // Indices are distinct positions in the sorted index.
    CHECK(idleIdx != walkIdx);
    CHECK(walkIdx != runIdx);
    CHECK(idleIdx != runIdx);

    // index_to_state_name is the exact inverse.
    CHECK(sm.indexToStateName(idleIdx) == idleHash);
    CHECK(sm.indexToStateName(walkIdx) == walkHash);
    CHECK(sm.indexToStateName(runIdx) == runHash);

    // A name that was never registered still resolves to -1, not a stale/garbage index.
    CHECK(sm.stateNameToIndex(0xFEEDFACE) == -1);
}

// ---- playState (civilian plan: Unit:movement():play_state -> Unit:play_state) -----------------

TEST_CASE(asm_play_state_enters_a_registered_state_and_returns_its_hash) {
    AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(
        <states>
            <state name="civ/spawn/loop" type="loop">
                <anim name="spawn_idle"/>
            </state>
        </states>
    )"));
    const uint64_t spawn = core::math::Hash64::hashString("civ/spawn/loop", 0);
    CHECK(sm.playState(spawn) == spawn);
    CHECK(sm.inState());
}

TEST_CASE(asm_play_state_returns_zero_for_an_unknown_state) {
    AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states><state name="a/b" type="loop"><anim name="x"/></state></states>)"));
    CHECK(sm.playState(core::math::Hash64::hashString("no/such/state", 0)) == 0);
}

// Regression (final-review B1): registerStatesRecursive is the PRODUCTION state-insert path (via
// ensureOwnLoaded), and unlike the test-only loadStatesAssetBytes it never used to invalidate the
// cached sorted state-name index. A stateNameToIndex/indexToStateName call landing before states
// are registered (simulating ensureOwnLoaded's deliberate no-latch-on-failure retry window — e.g.
// "package not mounted yet") built and PERMANENTLY latched an empty index for the machine's entire
// lifetime, even after states loaded correctly on a later call. Without the fix at the
// `m_states[sh] = std::move(d);` insert site, this test's post-registration lookups return -1/0
// forever instead of the real indices asserted below.
TEST_CASE(asm_state_name_to_index_recovers_after_early_query_races_registration) {
    AnimationStateMachine sm;

    // Simulate the race: query BEFORE any state has ever been registered. This builds and (absent
    // the fix) latches an empty m_stateIndex.
    CHECK(sm.stateNameToIndex(0x12345) == -1);
    CHECK(sm.indexToStateName(0) == 0);

    // Now states arrive via registerStatesAssetBytesForTest, which calls registerStatesRecursive (the
    // real production insert path — reached in practice through ensureOwnLoaded) WITHOUT
    // loadStatesAssetBytes's own separate trailing invalidation. This isolates the actual fix (the
    // `m_stateIndexBuilt = false` now living inside registerStatesRecursive's insert) from that
    // safety net: plain loadStatesAssetBytes would mask the bug either way, since it force-invalidates
    // on every call regardless of what registerStatesRecursive itself does.
    sm.registerStatesAssetBytesForTest(xmlSpan(R"(
        <states>
            <state name="std/idle" type="loop">
                <anim name="idle_anim"/>
            </state>
            <state name="std/walk" type="loop">
                <anim name="walk_anim"/>
            </state>
        </states>
    )"));

    const uint64_t idleHash = core::math::Hash64::hashString("std/idle", 0);
    const uint64_t walkHash = core::math::Hash64::hashString("std/walk", 0);

    const int idleIdx = sm.stateNameToIndex(idleHash);
    const int walkIdx = sm.stateNameToIndex(walkHash);

    // The empty-index latch must NOT persist: both real states must now resolve.
    CHECK(idleIdx >= 0);
    CHECK(walkIdx >= 0);
    CHECK(idleIdx != walkIdx);
    CHECK(sm.indexToStateName(idleIdx) == idleHash);
    CHECK(sm.indexToStateName(walkIdx) == walkHash);
}

// ---- segment time queries are non-creating -----------------------------------------------------

// Regression (final-review B2): segmentFor() push_backs an unknown segment hash onto m_segmentOrder,
// the FIXED layering-priority list evaluate() uses. The pure-query Lua bindings segment_relative_time
// / segment_real_time must NOT reach that get-or-create path — a query landing before the real
// pre-seed pass (ensureOwnLoaded's <segment name=..> pass, which appends "base" first) could
// otherwise insert an arbitrary segment ahead of "base", inverting the declared priority order, and
// grow m_segments/m_segmentOrder unbounded for any Lua-supplied name. segmentRelativeTime /
// segmentRealTime must be pure lookups: the neutral (0.f) on a miss, and no observable insertion.
TEST_CASE(asm_segment_time_queries_are_null_and_non_creating_for_unknown_segment) {
    using core::math::Hash64;
    AnimationStateMachine sm;

    // Query an unknown segment BEFORE anything real has touched the machine — the shape of the race
    // the review describes (segment_relative_time("upper_body") before the pre-seed pass).
    CHECK(sm.segmentRelativeTime(0x2222) == 0.f);
    CHECK(sm.segmentRealTime(0x2222) == 0.f);
    CHECK(sm.segmentRelativeTime(0x2222) == 0.f);  // repeat: still not created by the lookup

    // A real "base" segment entered next must layer FIRST (index 0) — proving the earlier queries did
    // not slip 0x2222 into m_segmentOrder ahead of it. evaluate() layers in m_segmentOrder order and
    // is the only public window onto that list, so drive a real clip and confirm base still wins.
    sm.registerTestClip("base_idle", 0xB0A5E, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="s/base" type="loop"><anim name="base_idle"/></state>
    </states>)"));
    sm.playState(Hash64::hashString("s/base", 0));
    sm.update(0.1f);
    CHECK(sm.segmentRelativeTime(Hash64::hashString("base", 0)) > 0.f);
    CHECK(sm.segmentRelativeTime(0x2222) == 0.f);   // still unknown, still non-creating
}

TEST_CASE(asm_template_chain_lists_only_template_state_prefix_ancestors_outer_to_inner) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="m" type="template_state"><to name="x" redirect="m/dest"/></state>
        <state name="m/mid" type="template_state">
            <keys><key at="enter" set_extension="anim_data" extension_key="f" extension_value="true"/></keys>
        </state>
        <state name="m/plain" type="loop"><anim name="a"/></state>
        <state name="m/plain/leaf" type="loop"><anim name="a"/></state>
        <state name="m/mid/leaf" type="once"><anim name="a"/></state>
    </states>)"));

    // m/mid/leaf: ancestors "m" (template) and "m/mid" (template), outer->inner.
    auto chain = sm.templateChainForTest(Hash64::hashString("m/mid/leaf", 0));
    CHECK(chain.size() == 2);
    CHECK(chain[0] == Hash64::hashString("m", 0));
    CHECK(chain[1] == Hash64::hashString("m/mid", 0));

    // m/plain/leaf: "m" is a template ancestor; "m/plain" exists but is NOT a template -> excluded.
    auto chain2 = sm.templateChainForTest(Hash64::hashString("m/plain/leaf", 0));
    CHECK(chain2.size() == 1);
    CHECK(chain2[0] == Hash64::hashString("m", 0));

    // a top-level template itself has no ancestors.
    CHECK(sm.templateChainForTest(Hash64::hashString("m", 0)).empty());
}

// ---- Task 2: fireKeys inherits template_state path-prefix ancestors' keys --------------------

TEST_CASE(asm_template_state_enter_key_is_inherited_by_concrete_child) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/t" type="template_state">
            <keys><key at="enter" set_extension="anim_data" extension_key="panic" extension_value="true"/></keys>
        </state>
        <state name="p/t/loop" type="loop">
            <anim name="a"/>
            <keys><key at="enter" set_extension="anim_data" extension_key="idle" extension_value="true"/></keys>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("p/t/loop", 0));
    CHECK(sm.hasExtension(Hash64::hashString("panic", 0), Hash64::hashString("true", 0))); // inherited
    CHECK(sm.hasExtension(Hash64::hashString("idle", 0),  Hash64::hashString("true", 0))); // own
}

TEST_CASE(asm_template_state_exit_key_clears_inherited_flag) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    // "once" leaf with an <exit> and no resolvable clip -> enterState force-exits in the same call,
    // firing enter then exit keys; net flag must be false.
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/t" type="template_state">
            <keys>
                <key at="enter" set_extension="anim_data" extension_key="panic" extension_value="true"/>
                <key at="exit"  set_extension="anim_data" extension_key="panic" extension_value="false"/>
            </keys>
        </state>
        <state name="p/t/enter" type="once"><exit name="p/end"/></state>
        <state name="p/end" type="loop"><anim name="a"/></state>
    </states>)"));

    sm.playState(Hash64::hashString("p/t/enter", 0));
    CHECK(sm.hasExtension(Hash64::hashString("panic", 0), Hash64::hashString("false", 0)));
    CHECK(!sm.hasExtension(Hash64::hashString("panic", 0), Hash64::hashString("true", 0)));
}

TEST_CASE(asm_template_state_key_emits_typed_extension_event) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    std::vector<render::AnimKeyEvent> events;
    sm.setKeyEventHandler([&](const render::AnimKeyEvent& ev) { events.push_back(ev); });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/t" type="template_state">
            <keys><key at="enter" set_extension="anim_data" extension_key="panic" extension_value="true"/></keys>
        </state>
        <state name="p/t/loop" type="loop"><anim name="a"/></state>
    </states>)"));

    sm.playState(Hash64::hashString("p/t/loop", 0));
    bool found = false;
    for (const auto& e : events)
        if (e.kind == render::AnimKeyEvent::Kind::Extension
            && e.extensionKey == "panic" && e.extensionValue == "true")
            found = true;
    CHECK(found);
    CHECK(sm.hasExtension(Hash64::hashString("panic", 0), Hash64::hashString("true", 0)));
}

TEST_CASE(asm_extension_key_is_not_dispatched_as_a_callback_sentinel) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    int callbackCalls = 0;
    sm.setKeyCallback([&](const std::string&, const std::string&,
                          const std::string&, const std::string&,
                          const std::string&) {
        ++callbackCalls;
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/ext" type="loop">
            <anim name="a"/>
            <keys><key at="enter" set_extension="anim_data" extension_key="panic" extension_value="true"/></keys>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("p/ext", 0));
    CHECK(callbackCalls == 0);
    CHECK(sm.hasExtension(Hash64::hashString("panic", 0), Hash64::hashString("true", 0)));
}

TEST_CASE(asm_leaf_key_wins_over_inherited_template_key_for_same_extension) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/t" type="template_state">
            <keys><key at="enter" set_extension="anim_data" extension_key="pose" extension_value="stand"/></keys>
        </state>
        <state name="p/t/loop" type="loop">
            <anim name="a"/>
            <keys><key at="enter" set_extension="anim_data" extension_key="pose" extension_value="crouch"/></keys>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("p/t/loop", 0));
    CHECK(sm.hasExtension(Hash64::hashString("pose", 0), Hash64::hashString("crouch", 0)));
    CHECK(!sm.hasExtension(Hash64::hashString("pose", 0), Hash64::hashString("stand", 0)));
}

TEST_CASE(asm_concrete_prefix_state_that_is_not_a_template_does_not_share_keys) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    // p/mid is a real playable state (type="loop"), NOT a template. Its key must NOT leak to p/mid/leaf.
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/mid" type="loop">
            <anim name="m"/>
            <keys><key at="enter" set_extension="anim_data" extension_key="leaked" extension_value="true"/></keys>
        </state>
        <state name="p/mid/leaf" type="loop">
            <anim name="a"/>
            <keys><key at="enter" set_extension="anim_data" extension_key="own" extension_value="true"/></keys>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("p/mid/leaf", 0));
    CHECK(sm.hasExtension(Hash64::hashString("own", 0), Hash64::hashString("true", 0)));      // own key
    CHECK(!sm.hasExtension(Hash64::hashString("leaked", 0), Hash64::hashString("true", 0)));  // not inherited
}

// ---- Task 3: transitionFrom resolves <to> through the template_state chain -------------------

TEST_CASE(asm_intermediate_template_to_transition_is_inherited) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p" type="template_state"/>
        <state name="p/t" type="template_state"><to name="go" redirect="p/dest"/></state>
        <state name="p/t/loop" type="loop"><anim name="a"/></state>
        <state name="p/dest" type="loop"><anim name="b"/></state>
    </states>)"));

    sm.playState(Hash64::hashString("p/t/loop", 0));
    const uint64_t entered = sm.playRedirect(Hash64::hashString("go", 0));
    CHECK(entered == Hash64::hashString("p/dest", 0));
}

TEST_CASE(asm_leaf_to_transition_overrides_inherited_template_to) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/t" type="template_state"><to name="go" redirect="p/tmpl_dest"/></state>
        <state name="p/t/loop" type="loop">
            <anim name="a"/>
            <to name="go" redirect="p/leaf_dest"/>
        </state>
        <state name="p/tmpl_dest" type="loop"><anim name="b"/></state>
        <state name="p/leaf_dest" type="loop"><anim name="c"/></state>
    </states>)"));

    sm.playState(Hash64::hashString("p/t/loop", 0));
    CHECK(sm.playRedirect(Hash64::hashString("go", 0)) == Hash64::hashString("p/leaf_dest", 0));
}

TEST_CASE(asm_two_templates_share_a_redirect_name_each_resolves_in_its_own_chain) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="a/t" type="template_state"><to name="go" redirect="a/dest"/></state>
        <state name="a/t/loop" type="loop"><anim name="a1"/></state>
        <state name="a/dest" type="loop"><anim name="a2"/></state>
        <state name="b/t" type="template_state"><to name="go" redirect="b/dest"/></state>
        <state name="b/t/loop" type="loop"><anim name="b1"/></state>
        <state name="b/dest" type="loop"><anim name="b2"/></state>
    </states>)"));

    // Global m_redirectToState is last-writer-wins: go -> b/dest. Only the step-2
    // template-chain walk makes each leaf resolve "go" to ITS OWN template's target.
    sm.playState(Hash64::hashString("a/t/loop", 0));
    CHECK(sm.playRedirect(Hash64::hashString("go", 0)) == Hash64::hashString("a/dest", 0));

    sm.playState(Hash64::hashString("b/t/loop", 0));
    CHECK(sm.playRedirect(Hash64::hashString("go", 0)) == Hash64::hashString("b/dest", 0));
}

// ---- Exit keys on hard state replacement (Part A) -------------------------------------------

TEST_CASE(asm_hard_redirect_fires_the_outgoing_states_exit_keys) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/a" type="loop">
            <anim name="x"/>
            <keys>
                <key at="enter" set_extension="anim_data" extension_key="flag" extension_value="true"/>
                <key at="exit"  set_extension="anim_data" extension_key="flag" extension_value="false"/>
            </keys>
        </state>
        <state name="p/b" type="loop"><anim name="y"/></state>
    </states>)"));

    sm.playState(Hash64::hashString("p/a", 0));
    CHECK(sm.hasExtension(Hash64::hashString("flag", 0), Hash64::hashString("true", 0)));
    sm.playState(Hash64::hashString("p/b", 0));                       // hard replace
    CHECK(sm.hasExtension(Hash64::hashString("flag", 0), Hash64::hashString("false", 0)));
    CHECK(!sm.hasExtension(Hash64::hashString("flag", 0), Hash64::hashString("true", 0)));
}

TEST_CASE(asm_hard_redirect_fires_inherited_template_exit_keys) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/t" type="template_state">
            <keys>
                <key at="enter" set_extension="anim_data" extension_key="panic" extension_value="true"/>
                <key at="exit"  set_extension="anim_data" extension_key="panic" extension_value="false"/>
            </keys>
        </state>
        <state name="p/t/loop" type="loop"><anim name="x"/></state>
        <state name="p/other" type="loop"><anim name="y"/></state>
    </states>)"));

    sm.playState(Hash64::hashString("p/t/loop", 0));
    CHECK(sm.hasExtension(Hash64::hashString("panic", 0), Hash64::hashString("true", 0)));
    sm.playState(Hash64::hashString("p/other", 0));
    CHECK(!sm.hasExtension(Hash64::hashString("panic", 0), Hash64::hashString("true", 0)));
}

TEST_CASE(asm_natural_completion_does_not_double_fire_exit_keys) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    int exitCbCount = 0;
    sm.setKeyCallback([&](const std::string& c, const std::string& cb,
                          const std::string&, const std::string&, const std::string&) {
        if (c == "base" && cb == "on_p_a_exit") ++exitCbCount;
    });
    // p/a: type="once", <exit>, an unresolvable <anim> -> enterState force-exit path fires its
    // exit keys once and transitions to p/end. Part A must NOT also fire them.
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/a" type="once">
            <anim name="nonexistent"/>
            <exit name="p/end"/>
            <keys><key at="exit" callback="on_p_a_exit" class_name="base"/></keys>
        </state>
        <state name="p/end" type="loop"><anim name="z"/></state>
    </states>)"));

    sm.playState(Hash64::hashString("p/a", 0));
    CHECK(exitCbCount == 1);
}

// ---- <exit> transition inheritance from template_state (Part B) -----------------------------

TEST_CASE(asm_exit_transition_is_inherited_from_template) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    // p/t (template) carries <exit>; concrete p/t/enter has none and force-exits (no clip).
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/t" type="template_state"><exit name="p/loop"/></state>
        <state name="p/t/enter" type="once"><anim name="nonexistent"/></state>
        <state name="p/loop" type="loop"><anim name="z"/></state>
    </states>)"));

    sm.playState(Hash64::hashString("p/t/enter", 0));
    CHECK(sm.currentStateName() == "p/loop");
}

TEST_CASE(asm_own_exit_wins_over_inherited_template_exit) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/t" type="template_state"><exit name="p/tmpl"/></state>
        <state name="p/t/enter" type="once">
            <anim name="nonexistent"/>
            <exit name="p/own"/>
        </state>
        <state name="p/tmpl" type="loop"><anim name="a"/></state>
        <state name="p/own"  type="loop"><anim name="b"/></state>
    </states>)"));

    sm.playState(Hash64::hashString("p/t/enter", 0));
    CHECK(sm.currentStateName() == "p/own");
}

TEST_CASE(asm_state_with_no_exit_anywhere_holds) {
    using core::math::Hash64;
    render::AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/x" type="once"><anim name="nonexistent"/></state>
    </states>)"));

    sm.playState(Hash64::hashString("p/x", 0));
    CHECK(sm.currentStateName() == "p/x");   // no <exit> own or inherited -> holds, no crash
}

TEST_CASE(asm_weighted_exit_picks_among_alternatives) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    // R3 form (a): the weighted pick draws from a process-global uint32_t LCG that persists across
    // AnimationStateMachine instances, so 40 fresh identically-seeded machines still advance the
    // shared state once per exit and land on different branches. Invariant proven: both <exit>
    // alternatives are reachable AND exactly one fires per run.
    const char* kXml =
        R"(<states><state name="w/once" type="once"><anim name="once"/>)"
        R"(<exit name="w/a" weight="1"/><exit name="w/b" weight="1"/></state>)"
        R"(<state name="w/a" type="loop"><anim name="da"/></state>)"
        R"(<state name="w/b" type="loop"><anim name="db"/></state></states>)";
    int a = 0, b = 0;
    for (int i = 0; i < 40; i++) {
        AnimationStateMachine s2;
        s2.registerTestClip("once", 0x501, 0.1f);
        s2.registerTestClip("da", 0x502, 1.f);
        s2.registerTestClip("db", 0x503, 1.f);
        s2.loadStatesAssetBytes(xmlSpan(kXml));
        s2.playState(H("w/once"));
        s2.update(0.2f);   // once finishes -> exit flagged
        s2.update(0.0f);   // spec S4: the flagged exit is performed at the start of the next tick
        if (s2.currentStateName() == "w/a") a++;
        else if (s2.currentStateName() == "w/b") b++;
    }
    CHECK(a > 0);
    CHECK(b > 0);              // both alternatives are reachable
    CHECK(a + b == 40);       // exactly one exit fires each run
}

// F3: weighted <exit> alternatives authored on a template_state must be inherited by a concrete
// child that has no <exit> of its own — and must still DISTRIBUTE, not collapse to alternative #1.
TEST_CASE(asm_weighted_exit_inherited_from_template_state_still_distributes) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const char* kXml =
        R"(<states><state name="t/base" type="template_state">)"
        R"(<exit name="t/a" weight="1"/><exit name="t/b" weight="1"/></state>)"
        R"(<state name="t/base/enter" type="once"><anim name="oc"/></state>)"
        R"(<state name="t/a" type="loop"><anim name="da"/></state>)"
        R"(<state name="t/b" type="loop"><anim name="db"/></state></states>)";
    int a = 0, b = 0;
    for (int i = 0; i < 40; i++) {
        AnimationStateMachine s2;
        s2.registerTestClip("oc", 0x521, 0.1f);
        s2.registerTestClip("da", 0x522, 1.f);
        s2.registerTestClip("db", 0x523, 1.f);
        s2.loadStatesAssetBytes(xmlSpan(kXml));
        s2.playState(H("t/base/enter"));
        s2.update(0.2f);   // once finishes -> natural exit chain -> inherited weighted pick
        s2.update(0.0f);   // spec S4: the flagged exit is performed at the start of the next tick
        if (s2.currentStateName() == "t/a") a++;
        else if (s2.currentStateName() == "t/b") b++;
    }
    CHECK(a > 0);
    CHECK(b > 0);              // both inherited alternatives reachable (not always #1)
    CHECK(a + b == 40);
}

TEST_CASE(asm_weighted_state_without_active_weight_starts_empty_and_clears_to_empty) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("knife_idle", 0x101, 1.f);
    render::AnimationTrack fistsTrack;
    fistsTrack.boneNameHash = 0xA102;
    fistsTrack.positionKeys = {{0.f, 3.f, 0.f, 0.f}};
    sm.registerTestClip("fists_idle", 0x102, 1.f, {fistsTrack});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="knife" value="0"/><global name="fists" value="0"/>
        <state name="combat/idle" type="mixloop">
            <anim name="knife_idle" weight="knife"/>
            <anim name="fists_idle" weight="fists"/>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("combat/idle", 0));
    CHECK(!sm.isClipPlaying(0x101));
    CHECK(!sm.isClipPlaying(0x102));
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    CHECK(pose.empty());

    sm.setGlobal("fists", 1.f);
    sm.update(0.2f);
    CHECK(!sm.isClipPlaying(0x101));
    CHECK(sm.isClipPlaying(0x102));
    pose.clear();
    sm.evaluate(pose);
    CHECK(!pose.empty());

    // Clearing the active parameter leaves the real mix empty rather than restoring a member.
    sm.setGlobal("fists", 0.f);
    sm.update(0.2f);
    CHECK(!sm.isClipPlaying(0x101));
    CHECK(!sm.isClipPlaying(0x102));
    pose.clear();
    sm.evaluate(pose);
    CHECK(pose.empty());
}

TEST_CASE(asm_mix_weight_expression_selects_tied_walk_from_cbt_and_gender_globals) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("normal_walk", 0x201, 1.f);
    sm.registerTestClip("tied_walk",   0x202, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"XML(<states><global name="ntl" value="0"/><global name="cbt" value="0"/><global name="female" value="0"/>
        <state name="civilian/walk" type="mixloop">
            <anim name="normal_walk" weight="ntl * (1-female)"/>
            <anim name="tied_walk"   weight="cbt * (1-female)"/>
        </state>
    </states>)XML"));

    sm.playState(Hash64::hashString("civilian/walk", 0));
    sm.setGlobal("ntl", 0.f);
    sm.setGlobal("cbt", 1.f);
    sm.setGlobal("female", 0.f);
    sm.update(0.2f);

    CHECK(!sm.isClipPlaying(0x201));
    CHECK(sm.isClipPlaying(0x202));
}

TEST_CASE(asm_single_weighted_member_reacts_to_parameter_changes) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("walk", 0x203, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="ntl" value="0"/>
        <state name="civilian/walk" type="mixloop">
            <anim name="walk" weight="ntl"/>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("civilian/walk", 0));
    CHECK(!sm.isClipPlaying(0x203));
    sm.setGlobal("ntl", 1.f);
    sm.update(0.f);   // setters only mark dirty; the tick's Mix update re-weights
    CHECK(sm.isClipPlaying(0x203));
    sm.setGlobal("ntl", 0.f);
    sm.update(0.f);
    CHECK(!sm.isClipPlaying(0x203));
}

// Phase 2 / Pass 7 (D3): a mixloop loops on the normalized phase at the weighted mean FREQUENCY
// (weighted mean frequency): rel += speed*dt*Σ(w/len)/Σw, so lengths 1 s and
// 3 s at equal weight cycle every 1.5 s (not the 2.0 s mean length).
TEST_CASE(asm_mixloop_duration_is_weighted_mean_of_member_clips) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("shortw", 0x51, 1.f);
    sm.registerTestClip("longw",  0x52, 3.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
      <state name="m/w" type="mixloop">
        <anim name="shortw"/><anim name="longw"/>
      </state></states>)"));
    sm.playState(Hash64::hashString("m/w", 0));
    sm.update(0.0f);
    CHECK(std::fabs(sm.segmentRealTime(Hash64::hashString("base",0)) ) < 1e-4f);
    // one native period (1 / (0.5/1 + 0.5/3) = 1.5s) -> back to phase ~0 (loop)
    sm.update(1.5f);
    CHECK(sm.segmentRelativeTime(Hash64::hashString("base",0)) < 0.05f);
}

// Phase 2: <state speed="N"> scales the normalized advance.
TEST_CASE(asm_state_speed_attribute_scales_playback) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("sp", 0x61, 2.f);
    sm.loadStatesAssetBytes(xmlSpan(
      R"(<states><state name="s/p" type="loop" speed="2"><anim name="sp"/></state></states>)"));
    sm.playState(Hash64::hashString("s/p", 0));
    sm.update(0.5f);   // 0.5 * 2 / 2.0 = 0.5 phase
    CHECK(std::fabs(sm.segmentRelativeTime(Hash64::hashString("base",0)) - 0.5f) < 1e-2f);
}

TEST_CASE(asm_stop_segment_preserves_other_segment_state) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="base_idle" type="loop" segment="base"><anim name="base"/></state>
        <state name="armed" type="loop" segment="upper_body"><anim name="gun"/></state>
    </states>)"));

    const uint64_t base = Hash64::hashString("base", 0);
    const uint64_t upper = Hash64::hashString("upper_body", 0);
    const uint64_t baseState = Hash64::hashString("base_idle", 0);
    sm.playState(baseState);
    sm.playState(Hash64::hashString("armed", 0));
    sm.stopSegment(upper);

    CHECK(sm.segmentState(upper) == 0);
    CHECK(sm.segmentState(base) == baseState);
}

// ---- segment playback runs through a StateInstance -------------------------------------------

TEST_CASE(asm_segment_runs_through_a_mix_state_instance) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("idle", 0x901, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(
        R"(<states><state name="a/idle" type="loop"><anim name="idle"/></state></states>)"));

    sm.playState(Hash64::hashString("a/idle", 0));
    sm.update(0.1f);
    CHECK(sm.active());
    CHECK(sm.isClipPlaying(0x901));

    // The base segment's playback is now a StateInstance, not a bare AnimationBlender.
    CHECK(sm.segmentInstanceIsMix(Hash64::hashString("base", 0)));
}

// ---- Task 1: per-transition crossfade DATA (<from>/<from_group blend>) -----------------------

TEST_CASE(asm_from_blend_time_resolves_exact_then_group_then_none) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("x", 0x71, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="a/idle"       type="loop"><anim name="x"/></state>
        <state name="a/walk/fwd"   type="loop"><anim name="x"/></state>
        <state name="a/run"        type="loop"><anim name="x"/>
            <from name="a/idle" blend="15"/>
            <from_group name="a/walk" blend="6"/>
        </state>
    </states>)"));
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    CHECK(std::fabs(sm.blendTimeForTest(H("a/idle"),     H("a/run")) - 0.5f) < 1e-4f);  // 15/30
    CHECK(std::fabs(sm.blendTimeForTest(H("a/walk/fwd"), H("a/run")) - 0.2f) < 1e-4f);  // 6/30, group prefix
    CHECK(sm.blendTimeForTest(H("a/idle"), H("a/walk/fwd")) == 0.f);                    // no <from>
}

TEST_CASE(asm_state_entry_with_from_blend_runs_a_crossfade_then_collapses) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("ca", 0x81, 1.f);
    sm.registerTestClip("cb", 0x82, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="c/a" type="loop"><anim name="ca"/></state>
        <state name="c/b" type="loop"><anim name="cb"/>
            <from name="c/a" blend="15"/>
        </state>
    </states>)"));
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    sm.playState(H("c/a"));
    sm.update(0.1f);
    sm.playState(H("c/b"));                          // 0.5s blend
    CHECK(sm.segmentIsCrossfadingForTest(H("base"))); // CrossfadeStateInstance active
    CHECK(sm.isClipPlaying(0x81));                    // outgoing still contributes
    CHECK(sm.isClipPlaying(0x82));                    // incoming already contributes
    sm.update(0.6f);                                  // past the 0.5s window
    CHECK(!sm.segmentIsCrossfadingForTest(H("base")));// collapsed to plain mix
    CHECK(!sm.isClipPlaying(0x81));
    CHECK(sm.isClipPlaying(0x82));
}

// Regression (fix round 1): the Diesel once->loop enter pattern. A `once` state completes and hands
// over (via <exit>) to a `loop` state that declares <from name="<the once state>">. The crossfade
// wraps the just-finished once mix as the OUTGOING child; while factor < 0.5 the TimeBlend's
// activeFinished() delegates to that finished child, so update() would fire the loop state's own
// <exit> before it has played a frame. update() must NOT fire <exit> while the window is open.
TEST_CASE(asm_crossfade_from_a_finished_once_state_does_not_prematurely_exit_the_loop) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("ce", 0x91, 1.f);
    sm.registerTestClip("cl", 0x92, 1.f);
    sm.registerTestClip("cx", 0x93, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="c/enter" type="once"><anim name="ce"/><exit name="c/loop"/></state>
        <state name="c/loop" type="loop"><anim name="cl"/>
            <from name="c/enter" blend="15"/>
            <exit name="c/after"/>
        </state>
        <state name="c/after" type="loop"><anim name="cx"/></state>
    </states>)"));
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    sm.playState(H("c/enter"));
    sm.update(1.0f);                                     // once completes -> exit flagged
    sm.update(0.0f);   // spec S4: the flagged exit is performed at the start of the next tick
    CHECK(sm.segmentIsCrossfadingForTest(H("base")));
    CHECK(sm.segmentState(H("base")) == H("c/loop"));
    sm.update(0.1f);                                     // dt < 0.5s window
    CHECK(sm.segmentState(H("base")) == H("c/loop"));    // NOT prematurely exited to c/after
    sm.update(0.6f);                                     // window closes
    CHECK(!sm.segmentIsCrossfadingForTest(H("base")));
    CHECK(sm.segmentState(H("base")) == H("c/loop"));    // a loop never self-exits
}

// Fix wave (finding #1): entering a THIRD state while a crossfade window is open takes the hard
// path (segMix replaces seg.instance with a plain MixStateInstance). That path must ALSO clear
// seg.blendElapsed/seg.blendDuration — otherwise the segment sits in an inconsistent state
// (blendDuration > 0 with a non-TimeBlend instance) until the next update() self-heals it.
// RED before the fix: segmentBlendDurationForTest() returns 0.5 here (segmentIsCrossfadingForTest
// masks it because it also checks the instance type).
TEST_CASE(asm_hard_reentry_during_a_crossfade_clears_the_stale_window) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("ha", 0xA01, 1.f);
    sm.registerTestClip("hb", 0xA02, 1.f);
    sm.registerTestClip("hc", 0xA03, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="h/a" type="loop"><anim name="ha"/></state>
        <state name="h/b" type="loop"><anim name="hb"/>
            <from name="h/a" blend="15"/>
        </state>
        <state name="h/c" type="loop"><anim name="hc"/></state>
    </states>)"));
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    sm.playState(H("h/a"));
    sm.update(0.1f);
    sm.playState(H("h/b"));                              // opens a 0.5s crossfade window
    CHECK(sm.segmentIsCrossfadingForTest(H("base")));
    CHECK(sm.segmentBlendDurationForTest(H("base")) > 0.f);
    sm.playState(H("h/c"));                             // THIRD state, no <from> -> hard path (snap)
    // Right after the hard re-entry, BEFORE any update(): the TimeBlend wrapper must be gone and the
    // segment must actually play C, not a frozen blend still dominated by the old outgoing A.
    CHECK(!sm.segmentIsCrossfadingForTest(H("base")));
    CHECK(sm.segmentBlendDurationForTest(H("base")) == 0.f);   // window fields cleared, not stale
    CHECK(sm.isClipPlaying(0xA03));                     // C is live
    CHECK(!sm.isClipPlaying(0xA01));                    // A (old outgoing) is gone, not frozen in
    sm.update(0.05f);                                   // must not misbehave
    CHECK(sm.segmentState(H("base")) == H("h/c"));
    CHECK(sm.isClipPlaying(0xA03));
    CHECK(!sm.isClipPlaying(0xA01));
    CHECK(!sm.segmentIsCrossfadingForTest(H("base")));
}

// Fix wave (finding #2): characterization/lock test for the crossfade ramp end to end. Originally
// written for a linear ramp; since spec S1 the factor is the native smoothstep, which also equals
// 0.5 at the window's midpoint, so this lock still holds. The quarter-window test below pins the
// curve shape itself.
TEST_CASE(asm_crossfade_linear_ramp_midwindow_pose_is_halfway) {
    using core::math::Hash64;
    constexpr uint64_t BONE = 0xB0E1;
    AnimationStateMachine sm;
    sm.registerTestClip("lo", 0xC01, 1.f,
        { render::AnimationTrack{ BONE, { { 0.f, 0.f, 0.f, 0.f } }, {} } });   // outgoing: y = 0
    sm.registerTestClip("li", 0xC02, 1.f,
        { render::AnimationTrack{ BONE, { { 0.f, 0.f, 10.f, 0.f } }, {} } });  // incoming: y = 10
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="r/a" type="loop"><anim name="lo"/></state>
        <state name="r/b" type="loop"><anim name="li"/>
            <from name="r/a" blend="20"/>
        </state>
    </states>)"));
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    sm.playState(H("r/a"));
    sm.update(0.1f);
    sm.playState(H("r/b"));                              // 20/30 = 0.667s window
    CHECK(sm.segmentIsCrossfadingForTest(H("base")));
    sm.update(0.333f);                                   // elapsed/duration ~ 0.5
    const render::PoseFrame f = sm.segmentPoseFrameForTest(H("base"));
    float y = -999.f;
    for (const auto& b : f.bones) if (b.boneNameHash == BONE) y = b.py;
    CHECK(std::fabs(y - 5.f) < 1.0f);                    // linear ramp: halfway between 0 and 10
}

// Spec S1: the crossfade factor follows Diesel's fade record curve t^2(3-2t). A quarter of a 1 s
// window must give 0.15625, not the linear 0.25.
TEST_CASE(asm_crossfade_factor_follows_native_smoothstep_curve) {
    using core::math::Hash64;
    constexpr uint64_t BONE = 0xB0E2;
    AnimationStateMachine sm;
    sm.registerTestClip("so", 0xC11, 1.f,
        { render::AnimationTrack{ BONE, { { 0.f, 0.f, 0.f, 0.f } }, {} } });
    sm.registerTestClip("si", 0xC12, 1.f,
        { render::AnimationTrack{ BONE, { { 0.f, 0.f, 10.f, 0.f } }, {} } });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="q/a" type="loop"><anim name="so"/></state>
        <state name="q/b" type="loop"><anim name="si"/>
            <from name="q/a" blend="30"/>
        </state>
    </states>)"));
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    sm.playState(H("q/a"));
    sm.update(0.1f);
    sm.playState(H("q/b"));                              // 30 frames = 1 s window
    sm.update(0.25f);
    const render::PoseFrame f = sm.segmentPoseFrameForTest(H("base"));
    float y = -999.f;
    for (const auto& b : f.bones) if (b.boneNameHash == BONE) y = b.py;
    CHECK(std::fabs(y - 1.5625f) < 1e-3f);
}

// The outgoing state's <exit> keys are dispatched when the state is LEFT, even though its pose
// keeps fading out afterwards. (Previously asserted deferral to window close.)
TEST_CASE(asm_leave_fires_the_outgoing_exit_keys_before_its_fade_out_completes) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("da", 0xD1, 1.f);
    sm.registerTestClip("db", 0xD2, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="d/a" type="loop"><anim name="da"/>
            <keys><key at="exit" set_extension="anim_data" extension_key="left_a" extension_value="true"/></keys>
        </state>
        <state name="d/b" type="loop"><anim name="db"/><from name="d/a" blend="15"/></state>
    </states>)"));
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    sm.playState(H("d/a"));
    sm.update(0.1f);
    sm.playState(H("d/b"));                 // opens a 0.5s crossfade
    CHECK(sm.hasExtension(H("left_a"), H("true")));    // d/a's exit key fired at leave
    CHECK(sm.segmentIsCrossfadingForTest(H("base")));  // while d/a still fades out
    CHECK(sm.isClipPlaying(0xD1));
    sm.update(0.6f);                        // fade complete: d/a's layer is destroyed
    CHECK(!sm.isClipPlaying(0xD1));
}

// F1: an <at="enter"> key that re-enters enterState (a Lua enter callback calling play_state/
// play_redirect) while a crossfade window from a PRIOR transition is still pending must not cause
// that first outgoing state's <exit> keys to be silently dropped. state a/a --crossfade--> a/b,
// a/b's enter key redirects to a/c (re-entrant, opens another crossfade). a/a's <exit> must fire.
TEST_CASE(asm_reentrant_enter_key_redirect_does_not_drop_the_first_exit) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("ca", 0xA1, 1.f);
    sm.registerTestClip("cb", 0xA2, 1.f);
    sm.registerTestClip("cc", 0xA3, 1.f);
    int aExit = 0;
    bool redirected = false;
    sm.setKeyCallback([&](const std::string&, const std::string& cb,
                          const std::string&, const std::string&, const std::string&) {
        if (cb == "on_a_exit") ++aExit;
        if (cb == "enter_b" && !redirected) { redirected = true; sm.playState(H("a/c")); }
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="a/a" type="loop"><anim name="ca"/>
            <keys><key at="exit" callback="on_a_exit" class_name="base"/></keys>
        </state>
        <state name="a/b" type="loop"><anim name="cb"/><from name="a/a" blend="15"/>
            <keys><key at="enter" callback="enter_b" class_name="base"/></keys>
        </state>
        <state name="a/c" type="loop"><anim name="cc"/><from name="a/b" blend="15"/></state>
    </states>)"));
    sm.playState(H("a/a"));
    sm.update(0.1f);
    sm.playState(H("a/b"));      // opens a/a->a/b crossfade; a/b's enter key re-enters -> a/c
    sm.update(1.0f);            // drain any remaining windows
    CHECK(aExit == 1);          // a/a's <exit> fired exactly once, not overwritten away
}

// F2 RULING (characterization): the natural <exit>-chain path fires the outgoing state's <exit>
// keys EAGERLY when the window opens — it does NOT defer them to window close the way F1's
// interrupting-redirect path does. A state that reached its natural end has logically exited.
TEST_CASE(asm_natural_exit_fires_its_exit_keys_immediately_even_with_a_from_blend) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("no", 0xE1, 0.1f);
    sm.registerTestClip("nl", 0xE2, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="n/once" type="once"><anim name="no"/><exit name="n/loop"/>
            <keys><key at="exit" set_extension="anim_data" extension_key="done" extension_value="true"/></keys>
        </state>
        <state name="n/loop" type="loop"><anim name="nl"/><from name="n/once" blend="30"/></state>
    </states>)"));
    sm.playState(H("n/once"));
    sm.update(0.2f);   // once completes -> natural exit flagged
    sm.update(0.0f);   // spec S4: the flagged exit is performed at the start of the next tick
    CHECK(sm.segmentIsCrossfadingForTest(H("base")));   // window IS open
    CHECK(sm.hasExtension(H("done"), H("true")));       // yet n/once's exit key already fired
}

// Mix weights reach the controllers only from the CURRENT MixState::update: a layer that is
// fading out keeps the weights it had when it was left. (Previously asserted that a mid-crossfade
// param change re-weighted the outgoing side too.)
TEST_CASE(asm_crossfade_param_change_reaches_only_the_current_layer) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("m0", 0xC1, 1.f);
    sm.registerTestClip("m1", 0xC2, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="w" value="0"/>
        <state name="e/a" type="mixloop"><anim name="m0" weight="w"/></state>
        <state name="e/b" type="mixloop"><anim name="m1" weight="w"/><from name="e/a" blend="30"/></state>
    </states>)"));
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    sm.setGlobal("w", 1.f);
    sm.playState(H("e/a"));
    sm.update(0.1f);
    sm.playState(H("e/b"));                 // 1.0s crossfade
    sm.setGlobal("w", 0.f);         // clear it mid-crossfade
    sm.update(0.2f);
    CHECK(sm.isClipPlaying(0xC1));          // outgoing layer keeps its frozen weight 1
    CHECK(!sm.isClipPlaying(0xC2));         // the current layer re-weighted to 0
    sm.update(0.9f);                        // the outgoing fade completes
    CHECK(!sm.isClipPlaying(0xC1));
}

// ---- Task 4 (Phase 6): <global> parameter defaults + <block> redirect suppression ------------

TEST_CASE(asm_global_defaults_initialise_parameters_on_load) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("ntlclip", 0x301, 1.f);
    sm.registerTestClip("cbtclip", 0x302, 1.f);
    // registerStatesRecursive already walks through a <state_machine> wrapper into <states>; it now
    // also harvests <global> defaults on the way. cbtclip is authored FIRST so the "hold the first
    // member on entry" fallback would select it when no param is set -- only the
    // <global name="ntl" value="1"/> default makes ntlclip win instead.
    sm.loadStatesAssetBytes(xmlSpan(R"(<state_machine>
        <global name="ntl" value="1"/><global name="cbt" value="0"/>
        <states><state name="g/x" type="mixloop">
            <anim name="cbtclip" weight="cbt"/><anim name="ntlclip" weight="ntl"/>
        </state></states>
    </state_machine>)"));
    sm.playState(Hash64::hashString("g/x", 0));
    sm.update(0.05f);
    CHECK(sm.isClipPlaying(0x301));    // ntl defaulted to 1
    CHECK(!sm.isClipPlaying(0x302));   // cbt defaulted to 0
}

TEST_CASE(asm_block_suppresses_a_redirect_while_in_the_state) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("bx", 0x401, 1.f);
    sm.registerTestClip("by", 0x402, 1.f);
    sm.registerTestClip("bz", 0x403, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="b/x" type="loop"><anim name="bx"/>
            <to name="go_y" redirect="b/y"/>
            <to name="go_z" redirect="b/z"/>
            <block name="go_y"/>
        </state>
        <state name="b/y" type="loop"><anim name="by"/></state>
        <state name="b/z" type="loop"><anim name="bz"/></state>
    </states>)"));
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    sm.playState(H("b/x"));
    sm.playRedirect(H("go_y"));          // blocked -> no-op
    CHECK(sm.currentStateName() == "b/x");
    CHECK(sm.isClipPlaying(0x401));

    // An UNBLOCKED redirect from the same state still transitions — the block-check must not
    // over-gate legitimate redirects.
    sm.playRedirect(H("go_z"));
    CHECK(sm.currentStateName() == "b/z");
    CHECK(sm.isClipPlaying(0x403));
}

// A fractional blend_set (upper_body: Spine2 = 0.85) on the UPPER segment must partially blend the
// base segment's Spine2 through, not hard-override it. A bone the mask keeps at weight 1 is a full
// override; a bone only the base touches is untouched.
TEST_CASE(asm_fractional_upper_body_mask_partially_blends_base_spine_through) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t SPINE2 = H("Spine2"), LARM = H("LeftArm"), HIPS = H("Hips");

    auto track = [](uint64_t bone, float x) {
        render::AnimationTrack t; t.boneNameHash = bone;
        t.positionKeys = {{0.f, x, 0.f, 0.f}, {1.f, x, 0.f, 0.f}};
        return t;
    };
    AnimationStateMachine sm;
    sm.registerTestClip("base",  0xB1, 1.f, {track(SPINE2, 10.f), track(HIPS, 1.f)});
    sm.registerTestClip("upper", 0xB2, 1.f, {track(SPINE2, 20.f), track(LARM, 5.f)});

    auto mask = std::make_shared<render::BoneMask>();
    mask->defaultWeight = 0.f;
    mask->weights[SPINE2] = 0.85f;
    mask->weights[LARM]   = 1.0f;
    sm.registerTestBlendSet("upper_body", mask);

    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="s/base"  type="loop"><anim name="base"/></state>
        <state name="s/upper" segment="upper_body" type="loop">
            <anim name="upper" blend_set="upper_body"/>
        </state>
    </states>)"));
    sm.playState(H("s/base"));
    sm.playState(H("s/upper"));
    sm.update(0.05f);

    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    float sp = -999.f, la = -999.f, hp = -999.f;
    for (const auto& p : pose) {
        if (p.boneNameHash == SPINE2) sp = p.px;
        if (p.boneNameHash == LARM)   la = p.px;
        if (p.boneNameHash == HIPS)   hp = p.px;
    }
    // Spine2 = lerp(base 10, upper 20, 0.85) = 18.5
    CHECK(std::fabs(sp - 18.5f) < 0.1f);
    // LeftArm: upper only, mask weight 1 -> full
    CHECK(std::fabs(la - 5.0f) < 0.1f);
    // Hips: base only -> untouched
    CHECK(std::fabs(hp - 1.0f) < 0.1f);
}

// A bone shared by base and upper with a binary mask weight (1.0) must be a clean override --
// the upper clip's value exactly, never a blend. This is the invariant the fractional-mask
// change promises to preserve: coverage == 1 -> plain overwrite.
TEST_CASE(asm_binary_mask_shared_bone_is_a_clean_override) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t SPINE2 = H("Spine2"), NECK = H("Neck");

    auto track = [](uint64_t bone, float x) {
        render::AnimationTrack t; t.boneNameHash = bone;
        t.positionKeys = {{0.f, x, 0.f, 0.f}, {1.f, x, 0.f, 0.f}};
        return t;
    };
    AnimationStateMachine sm;
    sm.registerTestClip("base",  0xD1, 1.f, {track(SPINE2, 10.f), track(NECK, 7.f)});
    sm.registerTestClip("upper", 0xD2, 1.f, {track(SPINE2, 20.f), track(NECK, 40.f)});

    auto mask = std::make_shared<render::BoneMask>();
    mask->defaultWeight = 0.f;
    mask->weights[SPINE2] = 0.85f;
    mask->weights[NECK]   = 1.0f;
    sm.registerTestBlendSet("upper_body", mask);

    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="s/base"  type="loop"><anim name="base"/></state>
        <state name="s/upper" segment="upper_body" type="loop">
            <anim name="upper" blend_set="upper_body"/>
        </state>
    </states>)"));
    sm.playState(H("s/base"));
    sm.playState(H("s/upper"));
    sm.update(0.05f);

    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    float neck = -999.f;
    for (const auto& p : pose)
        if (p.boneNameHash == NECK) neck = p.px;
    // mask weight 1.0 on a shared bone -> exact upper value, not lerp(7, 40, ...)
    CHECK(std::fabs(neck - 40.f) < 0.1f);
}

// Ratified (Task 2 review): the coverage gate also catches a non-base multi-member mix whose
// <anim weight> values sum to < 1 on a bone the base drives -> the base bleeds through by the
// deficit, matching Diesel's alpha-budget composite. This is deliberate; do not "fix" it back to
// a hard overwrite.
TEST_CASE(asm_sub_unity_upper_mix_bleeds_base_through_by_the_weight_deficit) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t SPINE2 = H("Spine2");
    auto track = [](uint64_t bone, float x) {
        render::AnimationTrack t; t.boneNameHash = bone;
        t.positionKeys = {{0.f, x, 0.f, 0.f}, {1.f, x, 0.f, 0.f}};
        return t;
    };
    AnimationStateMachine sm;
    sm.registerTestClip("base", 0xC1, 1.f, {track(SPINE2, 10.f)});
    sm.registerTestClip("uA",   0xC2, 1.f, {track(SPINE2, 30.f)});
    sm.registerTestClip("uB",   0xC3, 1.f, {track(SPINE2, 30.f)});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="wa" value="0"/><global name="wb" value="0"/>
        <state name="s/base"  type="loop"><anim name="base"/></state>
        <state name="s/upper" segment="upper_body" type="mixloop">
            <anim name="uA" weight="wa"/>
            <anim name="uB" weight="wb"/>
        </state>
    </states>)"));
    sm.setGlobal("wa", 0.3f);
    sm.setGlobal("wb", 0.3f);            // sum = 0.6 on Spine2
    sm.playState(H("s/base"));
    sm.playState(H("s/upper"));
    sm.update(0.05f);
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    float sp = -999.f;
    for (const auto& p : pose) if (p.boneNameHash == SPINE2) sp = p.px;
    // upper mix value normalises to 30; coverage 0.6 -> lerp(base 10, 30, 0.6) = 22 exactly.
    // Pinned (not a loose range) to stop a revert of the widening.
    CHECK(std::fabs(sp - 22.f) < 0.1f);
}

// The PRODUCTION eval path (sm.evaluate / sm.evaluateFrame, not segmentPoseFrameForTest) must run
// CrossfadeStateInstance::evaluate during a live crossfade — i.e. blend the pose over the window,
// not snap to the incoming state. Before the migration sm.evaluate reached asMix() straight to the
// incoming mix and this showed y == 10 (pure incoming) at the window midpoint.
TEST_CASE(asm_production_evaluate_blends_the_pose_during_a_crossfade) {
    using core::math::Hash64;
    constexpr uint64_t BONE = 0xB0E2;
    AnimationStateMachine sm;
    sm.registerTestClip("lo", 0xD01, 1.f,
        { render::AnimationTrack{ BONE, { { 0.f, 0.f, 0.f, 0.f } }, {} } });   // outgoing y = 0
    sm.registerTestClip("li", 0xD02, 1.f,
        { render::AnimationTrack{ BONE, { { 0.f, 0.f, 10.f, 0.f } }, {} } });  // incoming y = 10
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="x/a" type="loop"><anim name="lo"/></state>
        <state name="x/b" type="loop"><anim name="li"/>
            <from name="x/a" blend="20"/>
        </state>
    </states>)"));
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    sm.playState(H("x/a"));
    sm.update(0.1f);
    sm.playState(H("x/b"));                 // 20/30 = 0.667s window
    sm.update(0.333f);                      // ~ midpoint

    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);                      // production wrapper
    float y = -999.f;
    for (const auto& b : pose) if (b.boneNameHash == BONE) y = b.py;
    CHECK(std::fabs(y - 5.f) < 1.5f);       // halfway blended, NOT 10 (pure incoming)

    render::PoseFrame f;
    sm.evaluateFrame(f);                    // new direct path — same result
    float yf = -999.f;
    for (const auto& b : f.bones) if (b.boneNameHash == BONE) yf = b.py;
    CHECK(std::fabs(yf - y) < 1e-3f);
}

// Lock-in (2026-09-06 state-type census): PAYDAY 2 never authors sequence/offset/snapshot states,
// but it does author 5 `type="timeblend"` states — multiple <anim time="1" weight="<selector>">,
// no <exit>. The port must treat that as a mix whose selected member is HELD at its final frame and
// which never self-exits (there's no <exit>), until a redirect elsewhere moves it. This is the
// generic mix + fixedPhase + no-exit path — no special-casing — and this test pins that.
TEST_CASE(asm_authored_timeblend_state_holds_its_fixed_weighted_pose) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    constexpr uint64_t BONE = 0x7B1E;
    AnimationStateMachine sm;
    sm.registerTestClip("ta", 0x7A1, 2.f,
        { render::AnimationTrack{ BONE, { { 0.f, 0.f, 0.f, 0.f }, { 2.f, 0.f, 7.f, 0.f } }, {} } });
    sm.registerTestClip("tb", 0x7A2, 2.f,
        { render::AnimationTrack{ BONE, { { 0.f, 0.f, 0.f, 0.f }, { 2.f, 0.f, 99.f, 0.f } }, {} } });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="wa" value="0"/><global name="wb" value="0"/>
        <state name="tb/x" type="timeblend" segment="base">
            <anim name="ta" time="1" weight="wa"/>
            <anim name="tb" time="1" weight="wb"/>
        </state>
    </states>)"));
    sm.setGlobal("wa", 1.f);       // select member ta; wb stays 0
    CHECK(sm.playState(H("tb/x")) != 0);

    sm.update(0.05f);
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    float y = -999.f;
    for (const auto& p : pose) if (p.boneNameHash == BONE) y = p.py;
    CHECK(std::fabs(y - 7.f) < 0.1f);       // ta held at time="1" -> end-of-clip value, not 0

    // Advance well past both clip durations: fixed-phase members don't move, and with no <exit>
    // the state does not hand over — the frozen pose persists.
    sm.update(10.f);
    sm.evaluate(pose);
    y = -999.f;
    for (const auto& p : pose) if (p.boneNameHash == BONE) y = p.py;
    CHECK(std::fabs(y - 7.f) < 0.1f);
    CHECK(sm.currentStateName() == "tb/x");
}

// ---- Spec S13.1 TimeBlend: frozen weighted controllers driven by the shared `t` -------------------

namespace {
// fps/wheel_turn_left analogue: 3 members of different lengths, weights selected by machine globals,
// authored time="1".
constexpr const char* kTimeBlendXml = R"(<states><global name="falcogini" value="0"/>
    <global name="forklift" value="0"/><global name="truck" value="0"/>
    <state name="fps/wheel_turn_left" type="timeblend" segment="base">
        <anim name="tb_a" time="1" weight="falcogini"/>
        <anim name="tb_b" time="1" weight="forklift"/>
        <anim name="tb_c" time="1" weight="truck"/>
    </state>
    <state name="fps/other" type="loop" segment="base"><anim name="tb_a"/></state>
</states>)";

void registerTimeBlendClips(AnimationStateMachine& sm) {
    sm.registerTestClip("tb_a", 0x7B01, 2.f);
    sm.registerTestClip("tb_b", 0x7B02, 4.f);
    sm.registerTestClip("tb_c", 0x7B03, 5.f);
}

constexpr float kTbLen[3] = {2.f, 4.f, 5.f};

bool timeBlendTimesAre(const AnimationStateMachine& sm, float t) {
    const render::MixStateInstance* mix = sm.segmentMixForTest(core::math::Hash64::hashString("base", 0));
    if (!mix || mix->memberCountForTest() != 3) return false;
    for (size_t i = 0; i < 3; ++i)
        if (std::fabs(mix->controllerTimeForTest(i) - t * kTbLen[i]) > 1e-4f) return false;
    return true;
}
}

TEST_CASE(asm_timeblend_steering_t_override_sets_member_times_and_vehicle_weights) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    registerTimeBlendClips(sm);
    sm.loadStatesAssetBytes(xmlSpan(kTimeBlendXml));
    sm.setGlobal("falcogini", 1.f);
    // set_parameter(state, "t", 0.3) BEFORE the state is current, then enter (the Lua pattern).
    sm.setSegmentParameter(H("fps/wheel_turn_left"), H("t"), 0.3f);
    CHECK(sm.playState(H("fps/wheel_turn_left")) != 0);
    sm.update(0.016f);
    const render::MixStateInstance* mix = sm.segmentMixForTest(H("base"));
    CHECK(mix != nullptr);
    CHECK(mix->memberCountForTest() == 3);            // weight-0 members keep their controllers
    CHECK(timeBlendTimesAre(sm, 0.3f));
    CHECK(mix->controllerMixWeightForTest(0) == 1.f);
    CHECK(mix->controllerMixWeightForTest(1) == 0.f);
    CHECK(mix->controllerMixWeightForTest(2) == 0.f);

    // Never finishes, never exits, frozen: the clock runs over the one-year length.
    for (int i = 0; i < 10; ++i) sm.update(1.f);
    CHECK(timeBlendTimesAre(sm, 0.3f));
    CHECK(sm.currentStateName() == "fps/wheel_turn_left");
    CHECK(!sm.segmentFinishedForTest(H("base")));
    CHECK(mix->activeTimeFraction() < 1e-5f);
    CHECK(!mix->activeFinished());
}

TEST_CASE(asm_timeblend_t_override_persists_is_shared_and_minus_one_restores_authored_times) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const std::string xml = kTimeBlendXml;
    const uint64_t machineFile = H("tests/timeblend_shared_machine");
    AnimationStateMachine::setResourceReaderForTest(
        [](uint64_t, animation::AnimationAssetKind) -> std::optional<std::vector<uint8_t>> {
            return std::nullopt;
        });
    AnimationStateMachine a, b;
    for (AnimationStateMachine* sm : {&a, &b}) {
        registerTimeBlendClips(*sm);
        sm->setFileScope(machineFile);      // same machine definition
        sm->loadStatesAssetBytes(xmlSpan(xml));
    }
    CHECK(a.playState(H("fps/wheel_turn_left")) != 0);
    a.update(0.016f);
    CHECK(timeBlendTimesAre(a, 1.f));       // authored time="1"

    a.setSegmentParameter(H("fps/wheel_turn_left"), H("t"), 0.8f);   // while current
    a.update(0.016f);
    CHECK(timeBlendTimesAre(a, 0.8f));

    // Leave, re-enter without set_parameter: the override persists.
    CHECK(a.playState(H("fps/other")) != 0);
    CHECK(a.playState(H("fps/wheel_turn_left")) != 0);
    a.update(0.016f);
    CHECK(timeBlendTimesAre(a, 0.8f));

    // A second machine instance of the same definition sees the same override.
    CHECK(b.playState(H("fps/wheel_turn_left")) != 0);
    b.update(0.016f);
    CHECK(timeBlendTimesAre(b, 0.8f));

    // set_parameter on a state that is NOT current changes no segment but still sets the override.
    CHECK(a.playState(H("fps/other")) != 0);
    a.setSegmentParameter(H("fps/wheel_turn_left"), H("t"), 0.25f);
    CHECK(a.currentStateName() == "fps/other");
    CHECK(a.playState(H("fps/wheel_turn_left")) != 0);
    a.update(0.016f);
    CHECK(timeBlendTimesAre(a, 0.25f));
    b.update(0.016f);
    CHECK(timeBlendTimesAre(b, 0.25f));     // shared

    // -1 restores the authored per-member time expressions.
    a.setSegmentParameter(H("fps/wheel_turn_left"), H("t"), -1.f);
    a.update(0.016f);
    CHECK(timeBlendTimesAre(a, 1.f));
    AnimationStateMachine::setResourceReaderForTest({});
}

TEST_CASE(asm_timeblend_member_defaults_negative_weight_and_time_expression) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    registerTimeBlendClips(sm);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="g" value="0"/>
        <state name="tb/defaults" type="timeblend" segment="base">
            <param name="k" value="2"/>
            <anim name="tb_a"/>                                   <!-- no time: held at 0 -->
            <anim name="tb_b" time="0.5" weight="g - 0.5"/>       <!-- negative weight -> 0 -->
            <anim name="tb_c" time="1" weight="k * 3"/>           <!-- segment override feeds weight -->
        </state>
    </states>)"));
    CHECK(sm.playState(H("tb/defaults")) != 0);
    sm.update(0.016f);
    const render::MixStateInstance* mix = sm.segmentMixForTest(H("base"));
    CHECK(mix != nullptr && mix->memberCountForTest() == 3);
    CHECK(std::fabs(mix->controllerTimeForTest(0) - 0.f) < 1e-6f);        // time default "0"
    CHECK(std::fabs(mix->controllerTimeForTest(1) - 2.f) < 1e-5f);        // 0.5 * 4
    CHECK(std::fabs(mix->controllerTimeForTest(2) - 5.f) < 1e-5f);        // 1 * 5
    CHECK(mix->controllerMixWeightForTest(0) == 1.f);                     // weight default "1"
    CHECK(mix->controllerMixWeightForTest(1) == 0.f);                     // max(-0.5, 0), controller kept
    CHECK(std::fabs(mix->controllerMixWeightForTest(2) - 6.f) < 1e-5f);   // raw, not normalised

    sm.setSegmentParameter(H("tb/defaults"), H("k"), 0.5f);   // the state's own <param> override
    sm.update(0.016f);
    CHECK(std::fabs(mix->controllerMixWeightForTest(2) - 1.5f) < 1e-5f);
}

TEST_CASE(asm_timeblend_does_not_register_variable_t_for_authored_states) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    registerTimeBlendClips(sm);
    sm.loadStatesAssetBytes(xmlSpan(kTimeBlendXml));
    CHECK(!sm.variableDeclaredForTest(Hash64::hashString("t", 0)));
    CHECK(sm.variableDeclaredForTest(Hash64::hashString("falcogini", 0)));
}

// Lock-in: an `emptyloop` / `empty` state (55 uses in shipped data — a <state> with no <anim>)
// contributes no bones to the blended pose, so lower segments / the bind pose show through.
TEST_CASE(asm_emptyloop_state_emits_no_bones) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="e/idle" type="emptyloop" segment="base"></state>
    </states>)"));
    CHECK(sm.playState(H("e/idle")) != 0);
    sm.update(0.1f);

    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    static const uint64_t kRootPoint = Hash64::hashString("root_point", 0);
    size_t skeletonBones = 0;
    for (const auto& p : pose) if (p.boneNameHash != kRootPoint) ++skeletonBones;
    CHECK(skeletonBones == 0);
}

// Native EmptyState has no pose-data object. Entering an empty/emptyloop state after a concrete
// one-shot must therefore remove the outgoing pose; retaining its MixStateInstance freezes the
// last mask-equip frame until a later recoil/shot happens to replace it.
TEST_CASE(asm_transition_from_once_to_emptyloop_drops_the_completed_pose) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    render::AnimationStateMachine sm;
    int fullBlendCallbacks = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "anim_clbk_empty_full_blend") ++fullBlendCallbacks;
    });

    render::AnimationTrack hand;
    hand.boneNameHash = H("LeftHand");
    hand.positionKeys = {{0.f, 10.f, 20.f, 30.f}, {0.1f, 40.f, 50.f, 60.f}};
    sm.registerTestClip("mask_equip", 0xE001, 0.1f, {hand});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="fps/mask_equip" type="once" segment="base">
            <anim name="mask_equip"/><exit name="fps/empty"/>
        </state>
        <state name="fps/empty" type="emptyloop" segment="base">
            <keys><key at="0.9" callback="anim_clbk_empty_full_blend" class_name="base"/></keys>
        </state>
    </states>)"));

    sm.playState(H("fps/mask_equip"));
    sm.update(0.2f);
    sm.update(0.0f);   // spec S4: the flagged exit is performed at the start of the next tick
    CHECK(sm.currentStateName() == "fps/empty");
    CHECK(fullBlendCallbacks == 0); // numeric key is not an enter key

    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    CHECK(pose.empty());

    sm.update(0.9f);
    CHECK(fullBlendCallbacks == 0);
    sm.update(0.2f);                // wraps across the emptyloop's at="0.9" marker
    CHECK(fullBlendCallbacks == 1);
}

// The key parser assigns `full_blend` its own event kind (enum 7),
// distinct from enter (enum 0).  The callback is due only after the incoming state has contributed
// a fully weighted pose.  FPCameraPlayerBase uses this exact ordering to apply fps/idle once before
// redirecting to fps/empty and freezing that stance.
TEST_CASE(asm_full_blend_key_fires_only_after_one_fully_weighted_pose_frame) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    render::AnimationStateMachine sm;

    render::AnimationTrack hand;
    hand.boneNameHash = H("RightHand");
    hand.positionKeys = {{0.f, 7.f, 8.f, 9.f}, {1.f, 7.f, 8.f, 9.f}};
    sm.registerTestClip("idle_pose", 0xF001, 1.f, {hand});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="fps/idle" type="mixloop" segment="base">
            <anim name="idle_pose"/>
            <keys><key at="full_blend" callback="go_empty" class_name="base"/></keys>
        </state>
        <state name="fps/empty" type="emptyloop" segment="base"/>
    </states>)"));

    int callbacks = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "go_empty") {
            ++callbacks;
            sm.playState(H("fps/empty"));
        }
    });

    sm.playState(H("fps/idle"));
    CHECK(callbacks == 0);                         // not an enter key
    CHECK(sm.currentStateName() == "fps/idle");

    sm.update(1.f / 60.f);                        // one full-weight idle frame becomes available
    CHECK(callbacks == 0);
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    CHECK(pose.size() == 1);
    CHECK(pose[0].boneNameHash == H("RightHand"));
    CHECK(std::fabs(pose[0].px - 7.f) < 1e-5f);

    sm.update(1.f / 60.f);                        // callback may now retire the idle state
    CHECK(callbacks == 1);
    CHECK(sm.currentStateName() == "fps/empty");
}

// Pass 7 residual: member 0 is attached even at weight 0 when no member is attached yet, so
// full_blend keys out of its fade-in and still fires while every member is muted. The shared
// per-state fade-in of the layer model is that first-attached fade-in.
TEST_CASE(asm_full_blend_fires_for_a_mix_whose_members_are_all_weight_zero) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    render::AnimationStateMachine sm;
    sm.registerTestClip("fb_a", 0xF101, 1.f);
    sm.registerTestClip("fb_b", 0xF102, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="fb/mix" type="mixloop" segment="base">
            <anim name="fb_a" weight="fb_w"/><anim name="fb_b" weight="fb_w"/>
            <keys><key at="full_blend" callback="fb_done" class_name="base"/></keys>
        </state>
    </states>)"));
    int callbacks = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "fb_done") ++callbacks;
    });
    sm.setGlobal("fb_w", 0.f);
    sm.playState(H("fb/mix"));
    for (int i = 0; i < 5; ++i) sm.update(1.f / 60.f);
    CHECK(callbacks == 1);
}

// Blend-set names are local to an animation definition. Every shipped def declares an `all`, but
// FPS gives root_point aliases "link root" and then zeros `link`, while the cop defs give it
// "all root". A process-global name-only cache lets the last rig loaded rewrite every other rig.
TEST_CASE(asm_same_named_blend_sets_are_isolated_between_machine_instances) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    // A body bone, not root_point: the root now comes from the DELTA path only (X10), so a plain
    // evaluate() without an animator step carries no root sample.
    const uint64_t ROOT = H("Hips");

    render::AnimationStateMachine fps, cop;
    auto fpsAll = std::make_shared<render::BoneMask>();
    fpsAll->defaultWeight = 0.f;
    fpsAll->weights[ROOT] = 0.f;
    auto copAll = std::make_shared<render::BoneMask>();
    copAll->defaultWeight = 0.f;
    copAll->weights[ROOT] = 1.f;
    fps.registerTestBlendSet("all", fpsAll);
    cop.registerTestBlendSet("all", copAll); // must not overwrite fps::all

    render::AnimationTrack root;
    root.boneNameHash = ROOT;
    root.positionKeys = {{0.f, 25.f, 0.f, 0.f}};
    fps.registerTestClip("pose", 0xA110, 1.f, {root});
    cop.registerTestClip("pose", 0xC011, 1.f, {root});
    const std::string stateXml = R"(<states><state name="s" type="loop">
        <anim name="pose" blend_set="all"/>
    </state></states>)";
    fps.loadStatesAssetBytes(xmlSpan(stateXml));
    cop.loadStatesAssetBytes(xmlSpan(stateXml));
    fps.playState(H("s"));
    cop.playState(H("s"));

    std::vector<render::BlendedBonePose> fpsPose, copPose;
    fps.evaluate(fpsPose);
    cop.evaluate(copPose);
    CHECK(fpsPose.empty());
    CHECK(copPose.size() == 1);
    CHECK(copPose[0].boneNameHash == ROOT);
}

// Subset aliases belong to the machine that declared the matching subset. A second rig may reuse
// the same authored alias for a different concrete clip without rewriting the first rig's lookup.
TEST_CASE(asm_subset_aliases_are_isolated_between_machine_instances) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };

    render::AnimationStateMachine first, second;
    first.registerSubsetAssetBytesForTest(xmlSpan(
        R"(<subset><anim name="shared_idle" file="anim/a" blend_set="all"/></subset>)"));
    second.registerSubsetAssetBytesForTest(xmlSpan(
        R"(<subset><anim name="shared_idle" file="anim/b" blend_set="upper"/></subset>)"));

    CHECK(first.resolveName(H("shared_idle")) == H("anim/a"));
    CHECK(second.resolveName(H("shared_idle")) == H("anim/b"));
}

TEST_CASE(asm_loads_authored_clip_aliases_from_own_animation_definition) {
    using core::math::Hash64;
    const auto H = [](const char* s) { return Hash64::hashString(s, 0); };
    const uint64_t machinePath = H("tests/cop/cop_machine");
    const uint64_t statesPath = H("tests/cop/std");
    const uint64_t definitionPath = H("tests/cop/cop_def");
    const uint64_t subsetPath = H("tests/cop/neutral_legs");
    const uint64_t clipPath = H("anims/shared/test_walk_fwd");
    const std::string machineXml = R"(<state_machine name="cop">
        <global name="cop" value="1"/><global name="ntl" value="1"/>
        <states file="tests/cop/std"/>
    </state_machine>)";
    const std::string statesXml = R"(<states>
        <state name="std/stand/move/walk/fwd" type="mixloop" segment="base">
            <anim name="ntl_legs_walk_fwd" weight="cop * ntl"/>
        </state>
    </states>)";
    const std::string definitionXml = R"(<xml><animation_set name="cop">
        <subset file="tests/cop/std"/><subset file="tests/cop/neutral_legs"/>
    </animation_set></xml>)";
    const std::string subsetXml = R"(<xml>
        <anim name="ntl_legs_walk_fwd" file="anims/shared/test_walk_fwd" blend_set="legs"/>
    </xml>)";
    const std::string emptySubset = "<xml/>";
    const auto bytes = [](const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); };
    AnimationStateMachine::setResourceReaderForTest(
        [&](uint64_t path, animation::AnimationAssetKind kind) -> std::optional<std::vector<uint8_t>> {
            if (path == machinePath && kind == animation::AnimationAssetKind::StateMachine)
                return bytes(machineXml);
            if (path == statesPath && kind == animation::AnimationAssetKind::States) return bytes(statesXml);
            if (path == definitionPath && kind == animation::AnimationAssetKind::Definition)
                return bytes(definitionXml);
            if (kind == animation::AnimationAssetKind::Subset) {
                if (path == statesPath) return bytes(emptySubset);
                if (path == subsetPath) return bytes(subsetXml);
            }
            return std::nullopt;
        });

    AnimationStateMachine sm;
    render::AnimationTrack hips;
    hips.boneNameHash = H("Hips");
    hips.positionKeys = {{0.f, 12.f, 0.f, 0.f}};
    sm.registerTestClip("unused_test_alias", clipPath, 1.f, {hips});
    sm.setAnimationDefScope(definitionPath);
    sm.setFileScope(machinePath);
    CHECK(sm.resolveName(H("ntl_legs_walk_fwd")) == clipPath);
    CHECK(sm.playState(H("std/stand/move/walk/fwd")) != 0);
    render::PoseFrame pose;
    sm.evaluateFrame(pose);
    CHECK(!pose.bones.empty());
    AnimationStateMachine::setResourceReaderForTest({});
}

TEST_CASE(asm_failed_subset_read_is_retryable) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t machinePath = H("tests/retry_subset_machine");
    int subsetReads = 0;
    const std::string machineXml = R"(<state_machine/>)";
    const std::string subsetXml =
        R"(<subset><anim name="retry_idle" file="anim/retried" blend_set="all"/></subset>)";

    AnimationStateMachine::setResourceReaderForTest(
        [&](uint64_t path, animation::AnimationAssetKind kind) -> std::optional<std::vector<uint8_t>> {
            if (path != machinePath) return std::nullopt;
            if (kind == animation::AnimationAssetKind::StateMachine)
                return std::vector<uint8_t>(machineXml.begin(), machineXml.end());
            if (kind == animation::AnimationAssetKind::Subset) {
                ++subsetReads;
                if (subsetReads == 1) return std::nullopt;
                return std::vector<uint8_t>(subsetXml.begin(), subsetXml.end());
            }
            return std::nullopt;
        });

    AnimationStateMachine sm;
    sm.setFileScope(machinePath);
    CHECK(sm.resolveName(H("retry_idle")) == 0);
    CHECK(sm.resolveName(H("retry_idle")) == H("anim/retried"));
    CHECK(subsetReads == 2);
    AnimationStateMachine::setResourceReaderForTest({});
}

TEST_CASE(asm_failed_subset_parse_is_retryable) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t machinePath = H("tests/retry_malformed_subset_machine");
    int subsetReads = 0;
    const std::string machineXml = R"(<state_machine/>)";
    const std::string validSubset =
        R"(<subset><anim name="parse_retry" file="anim/parse_retried"/></subset>)";
    AnimationStateMachine::setResourceReaderForTest(
        [&](uint64_t path, animation::AnimationAssetKind kind) -> std::optional<std::vector<uint8_t>> {
            if (path != machinePath) return std::nullopt;
            if (kind == animation::AnimationAssetKind::StateMachine)
                return std::vector<uint8_t>(machineXml.begin(), machineXml.end());
            if (kind != animation::AnimationAssetKind::Subset) return std::nullopt;
            ++subsetReads;
            if (subsetReads == 1) return std::vector<uint8_t>{'<', 's', 'u', 'b', 's', 'e', 't'};
            return std::vector<uint8_t>(validSubset.begin(), validSubset.end());
        });

    AnimationStateMachine sm;
    sm.setFileScope(machinePath);
    CHECK(sm.resolveName(H("parse_retry")) == 0);
    CHECK(sm.resolveName(H("parse_retry")) == H("anim/parse_retried"));
    CHECK(subsetReads == 2);
    AnimationStateMachine::setResourceReaderForTest({});
}

TEST_CASE(asm_failed_animation_definition_read_is_retryable) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t defPath = H("tests/retry_animation_def");
    int reads = 0;
    const std::string validXml = R"(<animation_def>
        <modifier type="ik" name="retry_look" animatable_set="head">
            <bone name="Head" rotate="1"/>
        </modifier>
    </animation_def>)";
    AnimationStateMachine::setResourceReaderForTest(
        [&](uint64_t path, animation::AnimationAssetKind kind) -> std::optional<std::vector<uint8_t>> {
            if (path != defPath || kind != animation::AnimationAssetKind::Definition) return std::nullopt;
            ++reads;
            if (reads == 1) return std::nullopt;
            return std::vector<uint8_t>(validXml.begin(), validXml.end());
        });

    CHECK(AnimationStateMachine::loadIkModifiers(defPath)->empty());
    const auto retried = AnimationStateMachine::loadIkModifiers(defPath);
    CHECK(retried->size() == 1);
    CHECK(!retried->empty() && retried->front().name == H("retry_look"));
    CHECK(reads == 2);
    AnimationStateMachine::setResourceReaderForTest({});
}

TEST_CASE(asm_failed_animation_definition_parse_is_retryable) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t defPath = H("tests/retry_malformed_animation_def");
    int reads = 0;
    const std::string validXml = R"(<animation_def>
        <modifier type="ik" name="parse_retry_look"><bone name="Head" rotate="1"/></modifier>
    </animation_def>)";
    AnimationStateMachine::setResourceReaderForTest(
        [&](uint64_t path, animation::AnimationAssetKind kind) -> std::optional<std::vector<uint8_t>> {
            if (path != defPath || kind != animation::AnimationAssetKind::Definition) return std::nullopt;
            ++reads;
            if (reads == 1) return std::vector<uint8_t>{'<', 'b', 'r', 'o', 'k', 'e', 'n'};
            return std::vector<uint8_t>(validXml.begin(), validXml.end());
        });

    CHECK(AnimationStateMachine::loadIkModifiers(defPath)->empty());
    const auto retried = AnimationStateMachine::loadIkModifiers(defPath);
    CHECK(retried->size() == 1);
    CHECK(!retried->empty() && retried->front().name == H("parse_retry_look"));
    CHECK(reads == 2);
    AnimationStateMachine::setResourceReaderForTest({});
}

TEST_CASE(asm_machine_frame_timebase_fires_numeric_keys_at_thirty_fps) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("one_second", 0xF406, 1.f);

    int callbacks = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "frame_six") ++callbacks;
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<state_machine timebase="frames">
        <state name="timed/frames" type="loop">
            <anim name="one_second"/>
            <keys><key at="6" callback="frame_six" class_name="base"/></keys>
        </state>
    </state_machine>)"));

    sm.playState(Hash64::hashString("timed/frames", 0));
    sm.update(0.2f);
    CHECK(callbacks == 0); // the new endpoint itself is not part of this interval
    sm.update(0.01f);
    CHECK(callbacks == 1);
}

TEST_CASE(asm_relative_timebase_uses_normalized_phase_for_different_clip_lengths) {
    using core::math::Hash64;
    const auto H = [](const char* s) { return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("one_second", 0xF451, 1.f);
    sm.registerTestClip("two_seconds", 0xF452, 2.f);

    int callbacks = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "halfway") ++callbacks;
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<state_machine timebase="frames">
        <state name="timed/short" type="loop">
            <anim name="one_second"/>
            <keys timebase="relative"><key at="0.5" callback="halfway" class_name="base"/></keys>
        </state>
        <state name="timed/long" type="loop">
            <anim name="two_seconds"/>
            <keys timebase="relative"><key at="0.5" callback="halfway" class_name="base"/></keys>
        </state>
    </state_machine>)"));

    sm.playState(H("timed/short"));
    sm.update(0.5f);
    CHECK(callbacks == 0);
    sm.update(0.01f);
    CHECK(callbacks == 1);

    sm.playState(H("timed/long"));
    sm.update(1.f);
    CHECK(callbacks == 1);
    sm.update(0.01f);
    CHECK(callbacks == 2);
}

TEST_CASE(asm_numeric_key_interval_includes_previous_and_excludes_new_endpoint) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("one_second", 0xF400, 1.f);

    int zeroCallbacks = 0;
    int endpointCallbacks = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "at_zero") ++zeroCallbacks;
        if (callback == "at_endpoint") ++endpointCallbacks;
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="timed/bounds" type="loop">
            <anim name="one_second"/>
            <keys timebase="seconds">
                <key at="0" callback="at_zero" class_name="base"/>
                <key at="0.25" callback="at_endpoint" class_name="base"/>
            </keys>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("timed/bounds", 0));
    sm.update(0.25f);
    CHECK(zeroCallbacks == 1);
    CHECK(endpointCallbacks == 0);
    sm.update(0.01f);
    CHECK(zeroCallbacks == 1);
    CHECK(endpointCallbacks == 1);
}

TEST_CASE(asm_key_callback_preserves_all_three_authored_parameters_in_order) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    std::array<std::string, 5> received;
    int callbacks = 0;
    sm.setKeyCallback([&](const std::string& className, const std::string& callback,
                          const std::string& param1, const std::string& param2,
                          const std::string& param3) {
        received = {className, callback, param1, param2, param3};
        ++callbacks;
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="timed/params" type="emptyloop">
            <keys><key at="enter" callback="link_device" class_name="base"
                       param1="iphone" param2="hand_r" param3="true"/></keys>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("timed/params", 0));
    CHECK(callbacks == 1);
    const std::array<std::string, 5> expected =
        {"base", "link_device", "iphone", "hand_r", "true"};
    CHECK(received == expected);
}

TEST_CASE(asm_crossfade_timed_keys_follow_the_incoming_state_timeline) {
    using core::math::Hash64;
    const auto H = [](const char* s) { return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("outgoing", 0xF501, 1.f);
    sm.registerTestClip("incoming", 0xF502, 1.f);

    int callbacks = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "incoming_point_two") ++callbacks;
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="timed/outgoing" type="loop">
            <anim name="outgoing"/>
        </state>
        <state name="timed/incoming" type="loop">
            <anim name="incoming"/>
            <from name="timed/outgoing" blend="30"/>
            <keys timebase="relative">
                <key at="0.2" callback="incoming_point_two" class_name="base"/>
            </keys>
        </state>
    </states>)"));

    sm.playState(H("timed/outgoing"));
    sm.update(0.8f);                  // outgoing phase is deliberately far ahead
    sm.playState(H("timed/incoming"));
    sm.update(0.21f);                 // incoming crosses 0.2 while outgoing wraps 0.8 -> 0.01

    CHECK(callbacks == 1);
}

TEST_CASE(asm_exact_cycle_advance_dispatches_each_numeric_marker_in_time_order) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("one_second", 0xF510, 1.f);

    std::vector<std::string> callbacks;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        callbacks.push_back(callback);
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="timed/exact_cycle" type="loop">
            <anim name="one_second"/>
            <keys timebase="relative">
                <key at="0.75" callback="three_quarters" class_name="base"/>
                <key at="0" callback="zero" class_name="base"/>
                <key at="0.25" callback="one_quarter" class_name="base"/>
            </keys>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("timed/exact_cycle", 0));
    sm.update(1.f);

    const std::vector<std::string> expected = {"zero", "one_quarter", "three_quarters"};
    CHECK(callbacks == expected);
}

TEST_CASE(asm_multi_cycle_advance_dispatches_every_marker_in_traversal_order) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("one_second", 0xF520, 1.f);

    std::vector<std::string> callbacks;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        callbacks.push_back(callback);
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="timed/multi_cycle" type="loop">
            <anim name="one_second"/>
            <keys timebase="relative">
                <key at="0.75" callback="three_quarters" class_name="base"/>
                <key at="0" callback="zero" class_name="base"/>
                <key at="0.25" callback="one_quarter" class_name="base"/>
            </keys>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("timed/multi_cycle", 0));
    sm.update(2.5f);

    const std::vector<std::string> expected = {
        "zero", "one_quarter", "three_quarters",
        "zero", "one_quarter", "three_quarters",
        "zero", "one_quarter"
    };
    CHECK(callbacks == expected);
}

TEST_CASE(asm_frame_marker_on_long_clip_excludes_the_exact_seconds_endpoint) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("five_seconds", 0xF530, 5.f);

    int callbacks = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "frame_six") ++callbacks;
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<state_machine timebase="frames">
        <state name="timed/long_frames" type="loop">
            <anim name="five_seconds"/>
            <keys><key at="6" callback="frame_six" class_name="base"/></keys>
        </state>
    </state_machine>)"));

    sm.playState(Hash64::hashString("timed/long_frames", 0));
    sm.update(0.2f);
    CHECK(callbacks == 0);
    sm.update(0.01f);
    CHECK(callbacks == 1);
}

TEST_CASE(asm_seconds_marker_on_long_clip_excludes_the_exact_endpoint) {
    using core::math::Hash64;
    AnimationStateMachine sm;
    sm.registerTestClip("five_seconds", 0xF531, 5.f);

    int callbacks = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "seconds_point_two") ++callbacks;
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="timed/long_seconds" type="loop">
            <anim name="five_seconds"/>
            <keys timebase="seconds">
                <key at="0.2" callback="seconds_point_two" class_name="base"/>
            </keys>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("timed/long_seconds", 0));
    sm.update(0.2f);
    CHECK(callbacks == 0);
    sm.update(0.01f);
    CHECK(callbacks == 1);
}

TEST_CASE(asm_non_loop_empty_state_fires_end_marker_when_update_crosses_one) {
    using core::math::Hash64;
    AnimationStateMachine sm;

    int callbacks = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "at_end") ++callbacks;
    });
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="timed/empty_once" type="empty">
            <keys timebase="relative">
                <key at="1" callback="at_end" class_name="base"/>
            </keys>
        </state>
    </states>)"));

    sm.playState(Hash64::hashString("timed/empty_once", 0));
    sm.update(1.1f);
    CHECK(callbacks == 1);
}

TEST_CASE(asm_clip_triggers_dispatch_matching_keys_and_stop_after_reentrant_redirect) {
    using core::math::Hash64;
    const auto H = [](const char* s) { return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("trigger_clip", 0xF540, 1.f, {},
                        {{0.1f, H("mag_grab")}, {0.2f, H("mag_insert")}});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="trigger/source" type="loop">
            <anim name="trigger_clip"/>
            <keys>
                <key at="trigger" trigger="mag_grab" callback="first" class_name="base"/>
                <key at="trigger" trigger="mag_insert" callback="second" class_name="base"/>
            </keys>
        </state>
        <state name="trigger/redirected" type="emptyloop"/>
    </states>)"));

    std::vector<std::string> callbacks;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        callbacks.push_back(callback);
        if (callback == "first") sm.playState(H("trigger/redirected"));
    });
    sm.playState(H("trigger/source"));
    sm.update(0.3f);

    // Spec S8: both crossed triggers were queued during the tick and the queue runs after
    // it; the executor does not re-check state ownership, so "second" still runs
    // after "first" redirected. Previously PetrolEngine dispatched synchronously and suppressed it.
    CHECK(callbacks == std::vector<std::string>({"first", "second"}));
    CHECK(sm.currentStateName() == "trigger/redirected");
}

TEST_CASE(asm_crossfade_trigger_reentry_does_not_read_destroyed_child) {
    using core::math::Hash64;
    const auto H = [](const char* s) { return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("trigger_old", 0xF546, 1.f);
    sm.registerTestClip("trigger_new", 0xF547, 1.f, {},
                        {{0.1f, H("first_marker")}, {0.2f, H("second_marker")}});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="trigger/old" type="loop"><anim name="trigger_old"/></state>
        <state name="trigger/new" type="loop">
            <anim name="trigger_new"/>
            <from name="trigger/old" blend="30"/>
            <keys>
                <key at="trigger" trigger="first_marker" callback="restart" class_name="base"/>
                <key at="trigger" trigger="second_marker" callback="stale" class_name="base"/>
            </keys>
        </state>
    </states>)"));
    int restarts = 0;
    int stale = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "restart") {
            ++restarts;
            sm.playState(H("trigger/new"));
        }
        if (callback == "stale") ++stale;
    });
    sm.playState(H("trigger/old"));
    sm.playState(H("trigger/new"));
    sm.update(0.3f);
    CHECK(restarts == 1);
    // Deferred dispatch (spec S8): the second marker was queued in the same tick and still runs.
    // The memory-safety property this test guards is now structural: no callback runs while the
    // TimeBlend children are being iterated.
    CHECK(stale == 1);
}

TEST_CASE(asm_timed_key_reentry_stops_old_instance_events) {
    using core::math::Hash64;
    const auto H = [](const char* s) { return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("timed_reentry_clip", 0xF548, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="timed/reentry" type="loop">
            <anim name="timed_reentry_clip"/>
            <keys timebase="relative">
                <key at="0.1" callback="restart" class_name="base"/>
                <key at="0.2" callback="stale" class_name="base"/>
            </keys>
        </state>
    </states>)"));
    int restarts = 0;
    int stale = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "restart") {
            ++restarts;
            sm.playState(H("timed/reentry"));
        }
        if (callback == "stale") ++stale;
    });
    sm.playState(H("timed/reentry"));
    sm.update(0.3f);
    CHECK(restarts == 1);
    CHECK(stale == 1);                                   // queued in the same tick (spec S8)
    CHECK(sm.segmentRealTime(H("base")) < 0.01f);        // the restart still took effect
}

TEST_CASE(asm_trigger_resolver_deduplicates_members_and_uses_authored_key_order) {
    using core::math::Hash64;
    const auto H = [](const char* s) { return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("trigger_a", 0xF541, 1.f, {}, {{0.1f, H("shared")}});
    sm.registerTestClip("trigger_b", 0xF542, 1.f, {}, {{0.1f, H("shared")}});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="trigger/dedup" type="loop">
            <anim name="trigger_a"/><anim name="trigger_b"/>
            <keys>
                <key at="trigger" trigger="shared" callback="authored_first" class_name="base"/>
                <key at="trigger" trigger="shared" callback="authored_second" class_name="base"/>
            </keys>
        </state>
    </states>)"));
    std::vector<std::string> callbacks;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        callbacks.push_back(callback);
    });

    sm.playState(H("trigger/dedup"));
    sm.update(2.5f); // several occurrences and two members still mean one resolver hit per key
    CHECK(callbacks == std::vector<std::string>({"authored_first", "authored_second"}));
}

// A state's <key at="trigger"> list is dispatched only by its own State::update, so a state that
// has been LEFT stops dispatching even while its layer is still fading out. (Previously asserted
// that the outgoing state also fired.)
TEST_CASE(asm_crossfade_dispatches_trigger_keys_only_for_the_current_state) {
    using core::math::Hash64;
    const auto H = [](const char* s) { return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("trigger_out", 0xF543, 1.f, {}, {{0.1f, H("shared")}});
    sm.registerTestClip("trigger_in", 0xF544, 1.f, {}, {{0.1f, H("shared")}});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="trigger/out" type="loop">
            <anim name="trigger_out"/>
            <keys><key at="trigger" trigger="shared" callback="outgoing" class_name="base"/></keys>
        </state>
        <state name="trigger/in" type="loop">
            <anim name="trigger_in"/>
            <from name="trigger/out" blend="30"/>
            <keys><key at="trigger" trigger="shared" callback="incoming" class_name="base"/></keys>
        </state>
    </states>)"));
    std::vector<std::string> callbacks;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        callbacks.push_back(callback);
    });

    sm.playState(H("trigger/out"));
    sm.playState(H("trigger/in"));
    sm.update(0.2f);
    CHECK(sm.segmentIsCrossfadingForTest(H("base")));       // trigger/out still fading out
    CHECK(callbacks == std::vector<std::string>({"incoming"}));
}

TEST_CASE(asm_set_enabled_pauses_and_resumes_without_destroying_state) {
    using core::math::Hash64;
    const auto H = [](const char* s) { return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("pause_clip", 0xF550, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="pause/live" type="loop" segment="base">
            <anim name="pause_clip"/>
            <keys timebase="relative">
                <key at="enter" callback="entered" class_name="base"/>
                <key at="0.3" callback="crossed" class_name="base"/>
            </keys>
        </state>
    </states>)"));
    int entered = 0;
    int crossed = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "entered") ++entered;
        if (callback == "crossed") ++crossed;
    });

    sm.playState(H("pause/live"));
    sm.update(0.25f);
    const float pausedAt = sm.segmentRealTime(H("base"));
    CHECK(entered == 1);
    CHECK(crossed == 0);

    sm.setEnabled(false);
    CHECK(!sm.enabled());
    sm.update(1.f);
    CHECK(std::fabs(sm.segmentRealTime(H("base")) - pausedAt) < 1e-6f);
    CHECK(sm.currentStateName() == "pause/live");
    CHECK(crossed == 0);

    sm.setEnabled(true);
    CHECK(sm.enabled());
    sm.update(0.25f);
    CHECK(std::fabs(sm.segmentRealTime(H("base")) - 0.5f) < 1e-4f);
    CHECK(entered == 1);
    CHECK(crossed == 1);
}

// ---- Spec S4/S5: native state lifecycle timing ------------------------------------------------
#include "render/AnimationOptions.hpp"

// A once state with an exit is flagged when rel > 1 - speed*blend/length, so the exit crossfade
// ends exactly at the clip end; the switch itself happens on the next tick.
TEST_CASE(asm_natural_exit_starts_one_blend_before_the_clip_end) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("e_once", 0xE101, 2.f);
    sm.registerTestClip("e_loop", 0xE102, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="e/once" type="once"><anim name="e_once"/><exit name="e/loop"/></state>
        <state name="e/loop" type="loop"><anim name="e_loop"/><from name="e/once" blend="15"/></state>
    </states>)"));
    sm.playState(H("e/once"));
    sm.update(1.4f);                                   // rel 0.70 <= 1 - 0.5/2 = 0.75
    sm.update(0.0f);
    CHECK(sm.segmentState(H("base")) == H("e/once"));
    sm.update(0.2f);                                   // rel 0.80 > 0.75 -> flagged
    CHECK(sm.segmentState(H("base")) == H("e/once"));
    sm.update(0.0f);                                   // performed at the next tick
    CHECK(sm.segmentState(H("base")) == H("e/loop"));
    CHECK(sm.segmentIsCrossfadingForTest(H("base")));
}

// <exit weight> is an integer repeat count: weight 0 and fractional weights below 1 contribute no
// entries.
TEST_CASE(asm_exit_weights_are_integer_repeat_counts) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    for (int i = 0; i < 20; ++i) {
        AnimationStateMachine sm;
        sm.registerTestClip("w_once", 0xE201, 0.1f);
        sm.registerTestClip("w_a", 0xE202, 1.f);
        sm.registerTestClip("w_b", 0xE203, 1.f);
        sm.registerTestClip("w_c", 0xE204, 1.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states>
            <state name="i/once" type="once"><anim name="w_once"/>
                <exit name="i/a" weight="0.5"/><exit name="i/b" weight="1"/><exit name="i/c" weight="0"/>
            </state>
            <state name="i/a" type="loop"><anim name="w_a"/></state>
            <state name="i/b" type="loop"><anim name="w_b"/></state>
            <state name="i/c" type="loop"><anim name="w_c"/></state>
        </states>)"));
        sm.playState(H("i/once"));
        sm.update(0.2f);
        sm.update(0.0f);
        CHECK(sm.segmentState(H("base")) == H("i/b"));
    }
}

// A state entered by the tick itself does not advance in that tick (enter stamp == frame -> dt 0).
TEST_CASE(asm_state_entered_inside_the_tick_does_not_advance_that_tick) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("t_once", 0xE301, 0.1f);
    sm.registerTestClip("t_loop", 0xE302, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="t/once" type="once"><anim name="t_once"/><exit name="t/loop"/></state>
        <state name="t/loop" type="loop"><anim name="t_loop"/></state>
    </states>)"));
    sm.playState(H("t/once"));
    sm.update(0.2f);                                   // finish flagged
    sm.update(0.3f);                                   // exit performed, new state holds still
    CHECK(sm.segmentState(H("base")) == H("t/loop"));
    CHECK(sm.segmentRelativeTime(H("base")) == 0.f);
    CHECK(sm.segmentElapsedForTest(H("base")) == 0.f);
    sm.update(0.25f);
    CHECK(std::fabs(sm.segmentRelativeTime(H("base")) - 0.25f) < 1e-4f);
}

// Time in state: wall delta by default, speed-scaled delta when opted in.
TEST_CASE(asm_time_in_state_follows_behavior_options) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const auto run = [&](render::AnimationBehaviorOptions::StateClock stateClock) {
        AnimationStateMachine sm;
        render::AnimationBehaviorOptions options;
        options.stateClock = stateClock;
        sm.setBehaviorOptions(options);
        sm.registerTestClip("p_loop", 0xE401, 4.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states><state name="p/loop" type="loop"><anim name="p_loop"/></state></states>)"));
        sm.playState(H("p/loop"));
        sm.setStateSpeed(H("p/loop"), 2.f);
        sm.update(0.5f);
        return sm.segmentElapsedForTest(H("base"));
    };
    CHECK(std::fabs(run(render::AnimationBehaviorOptions::StateClock::WallDelta) - 0.5f) < 1e-5f);
    CHECK(std::fabs(run(render::AnimationBehaviorOptions::StateClock::SpeedScaledDelta) - 1.0f) < 1e-5f);
}

// A once state without <exit> is released when it finishes only while a lower-index segment is busy;
// with nothing underneath it holds its last pose.
TEST_CASE(asm_finished_upper_segment_without_exit_is_released_over_a_busy_base) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("r_base", 0xE501, 1.f);
    sm.registerTestClip("r_up", 0xE502, 0.1f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="r/base" type="loop"><anim name="r_base"/></state>
        <state name="r/up" type="once" segment="upper_body"><anim name="r_up"/></state>
    </states>)"));
    sm.playState(H("r/base"));
    sm.playState(H("r/up"));
    sm.update(0.2f);
    sm.update(0.0f);
    CHECK(sm.segmentState(H("upper_body")) == 0);
    CHECK(sm.segmentState(H("base")) == H("r/base"));

    AnimationStateMachine lone;
    lone.registerTestClip("r_up", 0xE502, 0.1f);
    lone.loadStatesAssetBytes(xmlSpan(R"(<states><state name="r/up" type="once" segment="upper_body"><anim name="r_up"/></state></states>)"));
    lone.playState(H("r/up"));
    lone.update(0.2f);
    lone.update(0.0f);
    CHECK(lone.segmentState(H("upper_body")) == H("r/up"));
}

// Data case (civilian.animation_states:595): two <to> alternatives for the same redirect name,
// weighted "1-female" / "female". Resolution picks by weighted random over the evaluated
// weights; zero-weight alternatives are never chosen. The old map kept only
// the last <to>, so every civilian took the female variant.
TEST_CASE(asm_weighted_to_alternatives_follow_their_weight_expressions) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const char* kXml = R"(<states><global name="female" value="0"/>
        <state name="c/idle" type="loop"><anim name="ci"/>
            <to name="sit" redirect="c/sit/male" weight="1-female"/>
            <to name="sit" redirect="c/sit/female" weight="female"/>
        </state>
        <state name="c/sit/male" type="loop"><anim name="cm"/></state>
        <state name="c/sit/female" type="loop"><anim name="cf"/></state>
    </states>)";
    for (int female = 0; female <= 1; ++female) {
        for (int i = 0; i < 10; ++i) {
            AnimationStateMachine sm;
            sm.registerTestClip("ci", 0xF101, 1.f);
            sm.registerTestClip("cm", 0xF102, 1.f);
            sm.registerTestClip("cf", 0xF103, 1.f);
            sm.loadStatesAssetBytes(xmlSpan(kXml));
            sm.setGlobal("female", static_cast<float>(female));
            sm.playState(H("c/idle"));
            const uint64_t entered = sm.playRedirect(H("sit"));
            CHECK(entered == (female ? H("c/sit/female") : H("c/sit/male")));
        }
    }
}

// Unweighted alternatives are equally likely (each counts 1): both must be reachable.
TEST_CASE(asm_unweighted_to_alternatives_are_both_reachable) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    int a = 0, b = 0;
    for (int i = 0; i < 40; ++i) {
        AnimationStateMachine sm;
        sm.registerTestClip("ui", 0xF201, 1.f);
        sm.registerTestClip("ua", 0xF202, 1.f);
        sm.registerTestClip("ub", 0xF203, 1.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states>
            <state name="u/idle" type="loop"><anim name="ui"/>
                <to name="go" redirect="u/a"/><to name="go" redirect="u/b"/>
            </state>
            <state name="u/a" type="loop"><anim name="ua"/></state>
            <state name="u/b" type="loop"><anim name="ub"/></state>
        </states>)"));
        sm.playState(H("u/idle"));
        const uint64_t e = sm.playRedirect(H("go"));
        if (e == H("u/a")) ++a; else if (e == H("u/b")) ++b;
    }
    CHECK(a > 0);
    CHECK(b > 0);
    CHECK(a + b == 40);
}

// <default blend> is the root of the from-group tree (the deepest node reached, root = default):
// it applies when no <from>/<from_group> matches. 149 shipped uses.
TEST_CASE(asm_default_blend_is_the_final_blend_fallback) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("x", 0xF301, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="d/idle" type="loop"><anim name="x"/></state>
        <state name="d/walk/fwd" type="loop"><anim name="x"/></state>
        <state name="d/run" type="loop"><anim name="x"/>
            <default blend="3" blend_out="6"/>
            <from_group name="d/walk" blend="9"/>
        </state>
    </states>)"));
    CHECK(std::fabs(sm.blendTimeForTest(H("d/idle"), H("d/run")) - 0.1f) < 1e-5f);      // default 3/30
    CHECK(std::fabs(sm.blendTimeForTest(H("d/walk/fwd"), H("d/run")) - 0.3f) < 1e-5f);  // group wins
}

// Exact <from> lookup recurses into the template parent.
TEST_CASE(asm_exact_from_blend_is_inherited_from_the_template_state) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("x", 0xF311, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="g" type="template_state"><from name="g/idle" blend="12"/></state>
        <state name="g/idle" type="loop"><anim name="x"/></state>
        <state name="g/run" type="loop"><anim name="x"/></state>
    </states>)"));
    CHECK(std::fabs(sm.blendTimeForTest(H("g/idle"), H("g/run")) - 0.4f) < 1e-5f);
}

// <default blend> is inherited through the template_state chain; an explicit <default blend="0"/>
// stops the walk with a hard cut. Same for <from_group> (own beats template; matched zero wins).
TEST_CASE(asm_default_and_group_blend_are_inherited_from_template_state) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("x", 0xF331, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="t" type="template_state">
            <default blend="7"/>
            <from_group name="t/stand" blend="0"/>
        </state>
        <state name="t/stand/idle" type="loop"><anim name="x"/></state>
        <state name="t/stand/move" type="loop"><anim name="x"/></state>
        <state name="t/other/idle" type="loop"><anim name="x"/></state>
        <state name="t/react" type="loop"><anim name="x"/></state>
        <state name="t/sit" type="loop"><anim name="x"/></state>
        <state name="t/hard" type="loop"><anim name="x"/><default blend="0"/></state>
        <state name="t/own" type="loop"><anim name="x"/>
            <from_group name="t/stand" blend="9"/>
        </state>
    </states>)"));
    // Inherited default: 7 frames / 30 = 0.2333 s.
    CHECK(std::fabs(sm.blendTimeForTest(H("t/other/idle"), H("t/react")) - 7.f / 30.f) < 1e-5f);
    CHECK(std::fabs(sm.blendTimeForTest(H("t/react"), H("t/sit")) - 7.f / 30.f) < 1e-5f);
    // Inherited group: t/stand/* matches blend="0" -> hard cut, while t/react falls to default 7.
    CHECK(sm.blendTimeForTest(H("t/stand/move"), H("t/react")) == 0.f);
    // Explicit own <default blend="0"/> overrides the template's 7.
    CHECK(sm.blendTimeForTest(H("t/react"), H("t/hard")) == 0.f);
    // Own <from_group> beats the template default for its prefix.
    CHECK(std::fabs(sm.blendTimeForTest(H("t/stand/idle"), H("t/own")) - 0.3f) < 1e-5f);
    CHECK(std::fabs(sm.blendTimeForTest(H("t/react"), H("t/own")) - 7.f / 30.f) < 1e-5f);
}

// The inherited template default actually drives a crossfade (not a hard cut) at state entry.
TEST_CASE(asm_inherited_template_default_blend_crossfades_into_leaf_state) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("ca", 0xF341, 1.f);
    sm.registerTestClip("cb", 0xF342, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="civ" type="template_state"><default blend="7"/></state>
        <state name="civ/idle" type="loop"><anim name="ca"/></state>
        <state name="civ/sit" type="loop"><anim name="cb"/></state>
    </states>)"));
    sm.playState(H("civ/idle"));
    sm.update(0.1f);
    sm.playState(H("civ/sit"));                       // inherited 7/30 s blend
    CHECK(sm.segmentIsCrossfadingForTest(H("base")));
    CHECK(sm.isClipPlaying(0xF341));
    CHECK(sm.isClipPlaying(0xF342));
    sm.update(0.5f);                                  // past the 0.233 s window
    CHECK(!sm.segmentIsCrossfadingForTest(H("base")));
    CHECK(!sm.isClipPlaying(0xF341));
    CHECK(sm.isClipPlaying(0xF342));
}

// A once state whose exit lives on another segment starts its exit <default blend_out> early
// (cross-segment branch).
TEST_CASE(asm_cross_segment_exit_uses_the_leaving_states_default_blend_out) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("xo", 0xF321, 2.f);
    sm.registerTestClip("xb", 0xF322, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="x/up" type="once" segment="upper_body"><anim name="xo"/>
            <default blend_out="30"/><exit name="x/base"/></state>
        <state name="x/base" type="loop"><anim name="xb"/></state>
    </states>)"));
    sm.playState(H("x/up"));
    sm.update(0.9f);                                   // rel 0.45 <= 1 - 1/2
    sm.update(0.0f);
    CHECK(sm.segmentState(H("base")) == 0);
    sm.update(0.2f);                                   // rel 0.55 > 0.5 -> flagged
    sm.update(0.0f);
    CHECK(sm.segmentState(H("base")) == H("x/base"));
}

// ---- Spec S8: deferred key callbacks ----------------------------------------------------------

// A Lua-initiated redirect completes the whole transition first and only then runs the queued
// exit/enter callbacks.
TEST_CASE(asm_redirect_callbacks_run_after_the_transition_completes) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("da", 0xF601, 1.f);
    sm.registerTestClip("db", 0xF602, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="k/a" type="loop"><anim name="da"/><to name="go" redirect="k/b"/>
            <keys><key at="exit" callback="a_exit" class_name="base"/></keys></state>
        <state name="k/b" type="loop"><anim name="db"/>
            <keys><key at="enter" callback="b_enter" class_name="base"/></keys></state>
    </states>)"));
    std::vector<std::string> seen;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        seen.push_back(callback + "@" + sm.currentStateName());
    });
    sm.playState(H("k/a"));
    seen.clear();
    sm.playRedirect(H("go"));
    CHECK(seen == std::vector<std::string>({"a_exit@k/b", "b_enter@k/b"}));
    CHECK(sm.pendingKeyCallbacksForTest() == 0);
}

// With manual flushing (what GameObject selects) tick callbacks wait for flushKeyCallbacks(), which the
// owner calls after root motion and before modifiers (GameObject::update order).
TEST_CASE(asm_manual_key_flush_holds_tick_callbacks_until_flushed) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("ml", 0xF611, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="m/loop" type="loop"><anim name="ml"/>
            <keys timebase="relative"><key at="0.5" callback="half" class_name="base"/></keys></state>
    </states>)"));
    int calls = 0;
    sm.setKeyCallback([&](const std::string&, const std::string& callback,
                          const std::string&, const std::string&, const std::string&) {
        if (callback == "half") ++calls;
    });
    sm.setManualKeyFlush(true);
    sm.playState(H("m/loop"));
    sm.update(0.6f);
    CHECK(calls == 0);
    CHECK(sm.pendingKeyCallbacksForTest() == 1);
    sm.flushKeyCallbacks();
    CHECK(calls == 1);
    CHECK(sm.pendingKeyCallbacksForTest() == 0);
}

// ---- Spec S6: SingleState (once/loop) plays ONE <anim>, weight = atof(text) ---------------------

TEST_CASE(asm_single_state_with_variants_plays_exactly_one) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    int first = 0, second = 0;
    for (int i = 0; i < 40; ++i) {
        AnimationStateMachine sm;
        sm.registerTestClip("v1", 0xF701, 1.f);
        sm.registerTestClip("v2", 0xF702, 1.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states><state name="v/walk" type="loop">
            <anim name="v1"/><anim name="v2"/></state></states>)"));
        sm.playState(H("v/walk"));
        const bool p1 = sm.isClipPlaying(0xF701), p2 = sm.isClipPlaying(0xF702);
        CHECK(p1 != p2);                                  // never both (no mixing)
        if (p1) ++first; else if (p2) ++second;
    }
    CHECK(first > 0);
    CHECK(second > 0);
}

// civilian/idle/group_2/blend_4/*: weight="1 - sand" / "sand" -> atof 1 / 0: the parameter is never
// evaluated, so the first variant plays even with sand = 1.
TEST_CASE(asm_single_state_weights_are_atof_not_expressions) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    for (int i = 0; i < 10; ++i) {
        AnimationStateMachine sm;
        sm.registerTestClip("b1", 0xF711, 1.f);
        sm.registerTestClip("b2", 0xF712, 1.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states><state name="b/idle" type="once">
            <anim name="b1" weight="1 - sand"/><anim name="b2" weight="sand"/></state></states>)"));
        sm.setGlobal("sand", 1.f);
        sm.playState(H("b/idle"));
        CHECK(sm.isClipPlaying(0xF711));
        CHECK(!sm.isClipPlaying(0xF712));
    }
}

// std upper_body/stop: weight="rifle" / "pistol" -> atof 0 / 0: no running sum exceeds the threshold,
// so the native fallback picks the LAST entry every time.
TEST_CASE(asm_single_state_with_all_zero_weights_picks_the_last_anim) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    for (int i = 0; i < 10; ++i) {
        AnimationStateMachine sm;
        sm.registerTestClip("g_rifle", 0xF721, 1.f);
        sm.registerTestClip("g_pistol", 0xF722, 1.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states><state name="g/stop" type="once">
            <anim name="g_rifle" weight="rifle"/><anim name="g_pistol" weight="pistol"/></state></states>)"));
        sm.setGlobal("rifle", 1.f);
        sm.playState(H("g/stop"));
        CHECK(!sm.isClipPlaying(0xF721));
        CHECK(sm.isClipPlaying(0xF722));
    }
}

// A single-anim once/loop state plays at full weight regardless of an authored weight expression.
TEST_CASE(asm_single_state_plays_its_only_anim_at_full_weight) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("o1", 0xF731, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states><state name="o/one" type="loop">
        <anim name="o1" weight="never_set"/></state></states>)"));
    sm.playState(H("o/one"));
    CHECK(sm.isClipPlaying(0xF731));
}

// ---- Spec S2: top-down segment composite ------------------------------------------------------------------

namespace {
    render::AnimationTrack constTrack(uint64_t bone, float x) {
        render::AnimationTrack t; t.boneNameHash = bone;
        t.positionKeys = {{0.f, x, 0.f, 0.f}, {1.f, x, 0.f, 0.f}};
        return t;
    }
    float boneX(const std::vector<render::BlendedBonePose>& pose, uint64_t bone) {
        for (const auto& p : pose) if (p.boneNameHash == bone) return p.px;
        return -999.f;
    }
}

// Both segments only partially cover the bone: native renormalises by the weight actually used,
// (0.5*20 + 0.5*0.5*10) / 0.75 = 16.667, where the old coverage blend gave lerp(10, 20, 0.5) = 15.
TEST_CASE(asm_composite_renormalises_partially_covered_segments) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t BONE = H("Spine1");
    AnimationStateMachine sm;
    sm.registerTestClip("pb", 0xF801, 1.f, {constTrack(BONE, 10.f)});
    sm.registerTestClip("pu", 0xF802, 1.f, {constTrack(BONE, 20.f)});
    auto half = std::make_shared<render::BoneMask>();
    half->weights[BONE] = 0.5f;
    sm.registerTestBlendSet("half", half);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="p/base" type="loop"><anim name="pb" blend_set="half"/></state>
        <state name="p/up" segment="upper_body" type="loop"><anim name="pu" blend_set="half"/></state>
    </states>)"));
    sm.playState(H("p/base"));
    sm.playState(H("p/up"));
    sm.update(0.05f);
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    CHECK(std::fabs(boneX(pose, BONE) - 16.6667f) < 0.01f);
}

// Three segments: the highest index wins its share first, each lower one only gets what is left.
// up2 0.5 -> w 0.5; up1 0.5 of the remaining 0.5 -> 0.25; base 1 -> 0.25.  (0.5*30+0.25*20+0.25*10)=22.5
TEST_CASE(asm_composite_gives_priority_to_the_highest_segment) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t BONE = H("Spine2");
    AnimationStateMachine sm;
    sm.registerTestClip("tb", 0xF811, 1.f, {constTrack(BONE, 10.f)});
    sm.registerTestClip("t1", 0xF812, 1.f, {constTrack(BONE, 20.f)});
    sm.registerTestClip("t2", 0xF813, 1.f, {constTrack(BONE, 30.f)});
    auto half = std::make_shared<render::BoneMask>();
    half->weights[BONE] = 0.5f;
    sm.registerTestBlendSet("half", half);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="t/base" type="loop"><anim name="tb"/></state>
        <state name="t/u1" segment="upper_body" type="loop"><anim name="t1" blend_set="half"/></state>
        <state name="t/u2" segment="upper_body_ext" type="loop"><anim name="t2" blend_set="half"/></state>
    </states>)"));
    sm.playState(H("t/base"));
    sm.playState(H("t/u1"));
    sm.playState(H("t/u2"));
    sm.update(0.05f);
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    CHECK(std::fabs(boneX(pose, BONE) - 22.5f) < 0.01f);
}

// ---- Spec S1/S2: per-segment layer stack ----------------------------------------------------------
// Expected values follow the fade record: smoothstep
// s(t) = t^2(3-2t); startTo never extends a running fade toward the same target;
// a layer is destroyed at fade-in target 0 / current 0; segment pose = average over
// every layer weighted by its fade-in.
namespace {
    float smooth(float t) { return t * t * (3.f - 2.f * t); }
    float layerFade(const std::vector<std::pair<uint64_t, float>>& layers, uint64_t state) {
        for (const auto& [s, f] : layers) if (s == state) return f;
        return -1.f;
    }
}

// A -> B (1 s) interrupted at 0.25 s by C (1 s): three layers overlap, each on its own record.
// A was already heading to 0 with 0.75 s left, so C's 1 s leave fade is IGNORED for A (never extend);
// B restarts toward 0 from its current weight; C fades in from 0.
TEST_CASE(asm_layer_stack_three_overlapping_fades_are_independent) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t BONE = H("Spine");
    AnimationStateMachine sm;
    sm.registerTestClip("la", 0xA101, 1.f, {constTrack(BONE, 0.f)});
    sm.registerTestClip("lb", 0xA102, 1.f, {constTrack(BONE, 10.f)});
    sm.registerTestClip("lc", 0xA103, 1.f, {constTrack(BONE, 100.f)});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="l/a" type="loop"><anim name="la"/></state>
        <state name="l/b" type="loop"><anim name="lb"/><from name="l/a" blend="30"/></state>
        <state name="l/c" type="loop"><anim name="lc"/><from name="l/b" blend="30"/></state>
    </states>)"));
    sm.playState(H("l/a"));
    sm.update(0.1f);
    sm.playState(H("l/b"));
    sm.update(0.25f);
    const float b0 = smooth(0.25f);                                      // 0.15625
    CHECK(std::fabs(layerFade(sm.segmentLayersForTest(H("base")), H("l/b")) - b0) < 1e-5f);
    CHECK(std::fabs(layerFade(sm.segmentLayersForTest(H("base")), H("l/a")) - (1.f - b0)) < 1e-5f);

    sm.playState(H("l/c"));
    CHECK(sm.segmentLayerCountForTest(H("base")) == 3);
    sm.update(0.25f);
    const float a = 1.f - smooth(0.5f);                // A's ORIGINAL 1 s fade, now at 0.5 s
    const float b = b0 * (1.f - smooth(0.25f));        // B restarted 0.15625 -> 0 over 1 s
    const float c = smooth(0.25f);
    const auto layers = sm.segmentLayersForTest(H("base"));
    CHECK(layers.size() == 3);
    CHECK(std::fabs(layerFade(layers, H("l/a")) - a) < 1e-5f);
    CHECK(std::fabs(layerFade(layers, H("l/b")) - b) < 1e-5f);
    CHECK(std::fabs(layerFade(layers, H("l/c")) - c) < 1e-5f);
    CHECK(std::fabs(sm.segmentFadeForTest(H("base")) - 1.f) < 1e-6f);   // segment record stays 1

    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    const float expected = (a * 0.f + b * 10.f + c * 100.f) / (a + b + c);
    CHECK(std::fabs(boneX(pose, BONE) - expected) < 1e-3f);
}

// Continuation of the interruption: A's original fade ends at 1.0 s after A was left (destroyed),
// while B's restarted fade is still running; after B's fade ends only C remains.
TEST_CASE(asm_interrupted_crossfade_destroys_layers_when_their_own_fades_end) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("ia", 0xA111, 1.f);
    sm.registerTestClip("ib", 0xA112, 1.f);
    sm.registerTestClip("ic", 0xA113, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="i/a" type="loop"><anim name="ia"/></state>
        <state name="i/b" type="loop"><anim name="ib"/><from name="i/a" blend="30"/></state>
        <state name="i/c" type="loop"><anim name="ic"/><from name="i/b" blend="30"/></state>
    </states>)"));
    sm.playState(H("i/a"));
    sm.update(0.1f);
    sm.playState(H("i/b"));
    sm.update(0.25f);
    sm.playState(H("i/c"));
    sm.update(0.5f);                          // A at 0.75 of its fade, B/C at 0.5
    CHECK(sm.segmentLayerCountForTest(H("base")) == 3);
    sm.update(0.25f);                         // A's fade ends exactly (1.0 s) -> destroyed
    CHECK(sm.segmentLayerCountForTest(H("base")) == 2);
    CHECK(!sm.isClipPlaying(0xA111));
    CHECK(sm.isClipPlaying(0xA112));
    const float b = smooth(0.25f) * (1.f - smooth(0.75f));
    CHECK(std::fabs(layerFade(sm.segmentLayersForTest(H("base")), H("i/b")) - b) < 1e-5f);
    sm.update(0.25f);                         // B's restarted 1 s fade ends
    CHECK(sm.segmentLayerCountForTest(H("base")) == 1);
    CHECK(!sm.isClipPlaying(0xA112));
    CHECK(std::fabs(layerFade(sm.segmentLayersForTest(H("base")), H("i/c")) - 1.f) < 1e-6f);
    CHECK(!sm.segmentIsCrossfadingForTest(H("base")));
}

// A once state finishes while its own blend-in from X is still running. The natural exit leaves it
// toward L with L's 0.5 s blend: X's running 1 s fade had 0.8 s left, so the SHORTER 0.5 s fade
// replaces it (startTo accepts newDur <= remaining), E restarts toward 0, L fades in.
TEST_CASE(asm_natural_exit_during_a_transition_restarts_shorter_fades) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("nx", 0xA121, 1.f);
    sm.registerTestClip("ne", 0xA122, 0.6f);
    sm.registerTestClip("nl", 0xA123, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="n/x" type="loop"><anim name="nx"/></state>
        <state name="n/e" type="once"><anim name="ne"/><from name="n/x" blend="30"/><exit name="n/l"/></state>
        <state name="n/l" type="loop"><anim name="nl"/><from name="n/e" blend="15"/></state>
    </states>)"));
    sm.playState(H("n/x"));
    sm.update(0.1f);
    sm.playState(H("n/e"));                   // 1 s crossfade X -> E
    sm.update(0.2f);                          // E rel 0.333 > 1 - 0.5/0.6: exit flagged
    CHECK(sm.segmentState(H("base")) == H("n/e"));
    const float e0 = smooth(0.2f);            // 0.104
    sm.update(0.1f);                          // exit performed at the start of this tick
    CHECK(sm.segmentState(H("base")) == H("n/l"));
    const auto layers = sm.segmentLayersForTest(H("base"));
    CHECK(layers.size() == 3);
    const float s = smooth(0.1f / 0.5f);
    CHECK(std::fabs(layerFade(layers, H("n/x")) - (1.f - e0) * (1.f - s)) < 1e-5f);
    CHECK(std::fabs(layerFade(layers, H("n/e")) - e0 * (1.f - s)) < 1e-5f);
    CHECK(std::fabs(layerFade(layers, H("n/l")) - s) < 1e-5f);
    sm.update(0.4f);                          // the 0.5 s fades complete together
    CHECK(sm.segmentLayerCountForTest(H("base")) == 1);
}

// stop_segment mid-fade-in: the upper segment fades out from its CURRENT weight over the state's
// <default blend_out>, and the segment record multiplies the layer weight (coverage = segFade x
// fadeIn). Base (x = 0) under upper (x = 10).
TEST_CASE(asm_segment_removal_during_a_fade_fades_from_the_current_weight) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t BONE = H("Spine1");
    AnimationStateMachine sm;
    sm.registerTestClip("sb", 0xA131, 1.f, {constTrack(BONE, 0.f)});
    sm.registerTestClip("su", 0xA132, 1.f, {constTrack(BONE, 10.f)});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="s/b" type="loop"><anim name="sb"/></state>
        <state name="s/u" segment="upper_body" type="loop"><anim name="su"/>
            <default blend="30" blend_out="15"/></state>
    </states>)"));
    sm.playState(H("s/b"));
    sm.playState(H("s/u"));                   // empty segment: segment 0 -> 1 and layer 0 -> 1 over 1 s
    sm.update(0.5f);
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    CHECK(std::fabs(sm.segmentFadeForTest(H("upper_body")) - 0.5f) < 1e-6f);
    CHECK(std::fabs(boneX(pose, BONE) - 10.f * 0.5f * 0.5f) < 1e-4f);   // coverage 0.25

    sm.stopSegment(H("upper_body"));
    CHECK(sm.segmentState(H("upper_body")) == 0);
    CHECK(sm.segmentLayerCountForTest(H("upper_body")) == 1);           // still fading out
    sm.update(0.25f);                         // half of the 0.5 s blend_out: 0.5 -> 0.25 each
    sm.evaluate(pose);
    CHECK(std::fabs(boneX(pose, BONE) - 10.f * 0.25f * 0.25f) < 1e-4f);
    sm.update(0.3f);
    CHECK(sm.segmentLayerCountForTest(H("upper_body")) == 0);
    sm.evaluate(pose);
    CHECK(std::fabs(boneX(pose, BONE)) < 1e-5f);
}

// Each segment owns its layer stack: a base crossfade runs underneath a fully covering upper body.
// Spine (both segments) stays on the upper value; Hips (base only) blends across the base crossfade.
TEST_CASE(asm_upper_and_lower_body_layer_stacks_are_independent) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t SPINE = H("Spine"), HIPS = H("Hips");
    AnimationStateMachine sm;
    sm.registerTestClip("b1", 0xA141, 1.f, {constTrack(SPINE, 0.f), constTrack(HIPS, 0.f)});
    sm.registerTestClip("b2", 0xA142, 1.f, {constTrack(SPINE, 10.f), constTrack(HIPS, 10.f)});
    sm.registerTestClip("up", 0xA143, 1.f, {constTrack(SPINE, 50.f)});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="u/b1" type="loop"><anim name="b1"/></state>
        <state name="u/b2" type="loop"><anim name="b2"/><from name="u/b1" blend="30"/></state>
        <state name="u/up" segment="upper_body" type="loop"><anim name="up"/></state>
    </states>)"));
    sm.playState(H("u/b1"));
    sm.playState(H("u/up"));
    sm.update(0.1f);
    sm.playState(H("u/b2"));
    sm.update(0.25f);
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    CHECK(std::fabs(boneX(pose, SPINE) - 50.f) < 1e-4f);
    CHECK(std::fabs(boneX(pose, HIPS) - 10.f * smooth(0.25f)) < 1e-4f);
    CHECK(sm.segmentLayerCountForTest(H("upper_body")) == 1);
    CHECK(sm.segmentLayerCountForTest(H("base")) == 2);
}

// A blend shorter than one frame completes within that frame: the record snaps to its target once
// elapsed >= dur, so the outgoing layer is destroyed and the pose is exactly the incoming one.
TEST_CASE(asm_fade_shorter_than_a_frame_snaps_at_the_frame_end) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t BONE = H("Neck");
    AnimationStateMachine sm;
    sm.registerTestClip("fa", 0xA151, 1.f, {constTrack(BONE, 0.f)});
    sm.registerTestClip("fb", 0xA152, 1.f, {constTrack(BONE, 10.f)});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="f/a" type="loop"><anim name="fa"/></state>
        <state name="f/b" type="loop"><anim name="fb"/><from name="f/a" blend="1"/></state>
    </states>)"));
    sm.playState(H("f/a"));
    sm.update(0.1f);
    sm.playState(H("f/b"));                   // 1/30 s
    CHECK(sm.segmentLayerCountForTest(H("base")) == 2);
    sm.update(0.1f);
    CHECK(sm.segmentLayerCountForTest(H("base")) == 1);
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    CHECK(boneX(pose, BONE) == 10.f);
}

// A zero-duration fade snaps immediately (startTo with newDur 0 sets current = target): the
// outgoing layer is gone and the incoming one is at full weight before any update.
TEST_CASE(asm_zero_duration_fade_snaps_immediately) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t BONE = H("Head");
    AnimationStateMachine sm;
    sm.registerTestClip("za", 0xA161, 1.f, {constTrack(BONE, 0.f)});
    sm.registerTestClip("zb", 0xA162, 1.f, {constTrack(BONE, 10.f)});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="z/a" type="loop"><anim name="za"/></state>
        <state name="z/b" type="loop"><anim name="zb"/></state>
    </states>)"));
    sm.playState(H("z/a"));
    sm.update(0.1f);
    sm.playState(H("z/b"));                   // no <from>, no <default blend>: 0
    CHECK(sm.segmentLayerCountForTest(H("base")) == 1);
    CHECK(!sm.isClipPlaying(0xA161));
    CHECK(sm.segmentFadeForTest(H("base")) == 1.f);
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    CHECK(boneX(pose, BONE) == 10.f);
}

// A key callback that redirects runs after the transition that queued it and goes through
// play_state's own flush. B's enter key redirects to C: B is left before it gained any weight
// (destroyed at once), A's running 1 s fade is replaced by C's shorter 0.5 s blend from its
// current weight 1, and every exit key fires exactly once, in queue order.
TEST_CASE(asm_reentrant_redirect_from_a_key_callback_layers_correctly) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("ra", 0xA171, 1.f);
    sm.registerTestClip("rb", 0xA172, 1.f);
    sm.registerTestClip("rc", 0xA173, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="r/a" type="loop"><anim name="ra"/>
            <keys><key at="exit" callback="exit_a" class_name="base"/></keys></state>
        <state name="r/b" type="loop"><anim name="rb"/><from name="r/a" blend="30"/>
            <keys><key at="enter" callback="enter_b" class_name="base"/>
                  <key at="exit" callback="exit_b" class_name="base"/></keys></state>
        <state name="r/c" type="loop"><anim name="rc"/><from name="r/b" blend="15"/>
            <keys><key at="enter" callback="enter_c" class_name="base"/></keys></state>
    </states>)"));
    std::vector<std::string> calls;
    sm.setKeyCallback([&](const std::string&, const std::string& cb,
                          const std::string&, const std::string&, const std::string&) {
        calls.push_back(cb);
        if (cb == "enter_b") sm.playState(H("r/c"));
    });
    sm.playState(H("r/a"));
    calls.clear();
    sm.update(0.1f);
    sm.playState(H("r/b"));
    CHECK(calls == std::vector<std::string>({"exit_a", "enter_b", "exit_b", "enter_c"}));
    CHECK(sm.segmentState(H("base")) == H("r/c"));
    CHECK(sm.segmentLayerCountForTest(H("base")) == 2);   // A and C; B never gained weight
    sm.update(0.25f);
    const auto layers = sm.segmentLayersForTest(H("base"));
    CHECK(std::fabs(layerFade(layers, H("r/a")) - 0.5f) < 1e-5f);
    CHECK(std::fabs(layerFade(layers, H("r/c")) - 0.5f) < 1e-5f);
}

// instant_blending (TARGET path): a flagged bone uses the fade TARGETS, so it jumps
// to the destination pose while unflagged bones still crossfade.
TEST_CASE(asm_instant_blending_bones_use_the_fade_targets) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t ARM = H("LeftArm"), LEG = H("LeftLeg");
    AnimationStateMachine sm;
    sm.registerTestClip("ta", 0xA181, 1.f, {constTrack(ARM, 0.f), constTrack(LEG, 0.f)});
    sm.registerTestClip("tb", 0xA182, 1.f, {constTrack(ARM, 10.f), constTrack(LEG, 10.f)});
    sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="t/a" type="loop"><anim name="ta"/></state>
        <state name="t/b" type="loop"><anim name="tb"/><from name="t/a" blend="30"/></state>
    </states>)"));
    sm.setInstantBlending(ARM, true);
    sm.playState(H("t/a"));
    sm.update(0.1f);
    sm.playState(H("t/b"));
    sm.update(0.25f);
    std::vector<render::BlendedBonePose> pose;
    sm.evaluate(pose);
    CHECK(std::fabs(boneX(pose, ARM) - 10.f) < 1e-5f);
    CHECK(std::fabs(boneX(pose, LEG) - 10.f * smooth(0.25f)) < 1e-4f);
}

// The machine's first enter (its <default state>) is instant: native instance bind sets the
// instant flag and the blend resolves to 0 through the sentinel. Any later enter on an
// empty segment fades the segment in over the state's blend.
TEST_CASE(asm_first_enter_of_the_machine_default_state_is_instant) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const uint64_t machinePath = H("tests/instant_default_machine");
    const std::string machineXml = R"(<state_machine>
        <segment name="base"/><segment name="upper_body"/>
        <default state="d/idle"/>
        <states>
            <state name="d/idle" type="loop"><anim name="dd"/><default blend="30"/></state>
            <state name="d/up" type="loop" segment="upper_body"><anim name="dd"/><default blend="30"/></state>
        </states>
    </state_machine>)";
    AnimationStateMachine::setResourceReaderForTest(
        [&](uint64_t path, animation::AnimationAssetKind kind) -> std::optional<std::vector<uint8_t>> {
            if (path == machinePath && kind == animation::AnimationAssetKind::StateMachine)
                return std::vector<uint8_t>(machineXml.begin(), machineXml.end());
            return std::nullopt;
        });
    AnimationStateMachine sm;
    sm.registerTestClip("dd", 0xA191, 1.f);
    sm.setFileScope(machinePath);
    CHECK(sm.playRedirect(H("no_such_redirect")) == 0);   // loads the machine, enters its default
    CHECK(sm.segmentState(H("base")) == H("d/idle"));
    CHECK(sm.segmentFadeForTest(H("base")) == 1.f);
    CHECK(!sm.segmentIsCrossfadingForTest(H("base")));
    CHECK(sm.playState(H("d/up")) != 0);                  // ordinary enter: 1 s fade-in
    CHECK(sm.segmentFadeForTest(H("upper_body")) == 0.f);
    CHECK(sm.segmentIsCrossfadingForTest(H("upper_body")));
    AnimationStateMachine::setResourceReaderForTest({});
}

// Animation LOD: skipped frames tick the states but only carry the animator time; the next
// evaluated frame advances every fade by the carried total.
TEST_CASE(asm_lod_skipped_frames_carry_fade_time_to_the_next_evaluation) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const auto make = [&](AnimationStateMachine& sm) {
        sm.registerTestClip("oa", 0xA1A1, 1.f);
        sm.registerTestClip("ob", 0xA1A2, 1.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states>
            <state name="o/a" type="loop"><anim name="oa"/></state>
            <state name="o/b" type="loop"><anim name="ob"/><from name="o/a" blend="30"/></state>
        </states>)"));
        sm.playState(H("o/a"));
        sm.update(0.1f);
        sm.playState(H("o/b"));
    };
    AnimationStateMachine lod, full;
    make(lod);
    make(full);
    lod.update(0.25f, false);
    lod.update(0.25f, false);
    CHECK(std::fabs(layerFade(lod.segmentLayersForTest(H("base")), H("o/b"))) < 1e-6f);  // held
    CHECK(std::fabs(lod.segmentRealTime(H("base")) - 0.5f) < 1e-4f);                    // state ticks
    lod.update(0.25f, true);
    for (int i = 0; i < 3; ++i) full.update(0.25f);
    const float b = smooth(0.75f);
    CHECK(std::fabs(layerFade(lod.segmentLayersForTest(H("base")), H("o/b")) - b) < 1e-5f);
    CHECK(std::fabs(layerFade(full.segmentLayersForTest(H("base")), H("o/b")) - b) < 1e-5f);
    CHECK(std::fabs(lod.segmentRealTime(H("base")) - full.segmentRealTime(H("base"))) < 1e-5f);
}

// ---- Expression variable table: registration order, defaults, per-frame speed ------------------

// An identifier used before its name is registered is DROPPED from the token stream: "7 ghost" is
// `7` (weight 7, plays) when `ghost` is unknown, but `7 ghost` -> ghost (default 0) when declared.
TEST_CASE(asm_undeclared_identifier_is_dropped_but_declared_one_is_read) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    {
        AnimationStateMachine sm;
        sm.registerTestClip("c", 0x9A1, 1.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states>
            <state name="v/m" type="mixloop"><anim name="c" weight="7 ghost"/></state>
        </states>)"));
        sm.playState(H("v/m"));
        CHECK(sm.isClipPlaying(0x9A1));          // `ghost` dropped -> 7
    }
    {
        AnimationStateMachine sm;
        sm.registerTestClip("c", 0x9A1, 1.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="ghost" value="0"/>
            <state name="v/m" type="mixloop"><anim name="c" weight="7 ghost"/></state>
        </states>)"));
        sm.playState(H("v/m"));
        CHECK(!sm.isClipPlaying(0x9A1));         // declared -> top of stack = ghost = 0
    }
    {
        // Registered AFTER the state that uses it: still dropped for that state.
        AnimationStateMachine sm;
        sm.registerTestClip("c", 0x9A1, 1.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states>
            <state name="v/m" type="mixloop"><anim name="c" weight="7 late"/></state>
            <global name="late" value="0"/>
        </states>)"));
        sm.playState(H("v/m"));
        CHECK(sm.isClipPlaying(0x9A1));
    }
}

// A registered name with no live value reads its registered default: a state-level <param> of a
// state that was never entered, and a <global> without a value attribute (INFERRED default 0).
TEST_CASE(asm_registered_default_is_read_when_no_live_value) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("c1", 0x9B1, 1.f);
    sm.registerTestClip("c2", 0x9B2, 1.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="g"/>
        <state name="v/a" type="loop"><param name="q" value="1"/><anim name="c1"/></state>
        <state name="v/b" type="mixloop">
            <anim name="c1" weight="q"/>
            <anim name="c2" weight="1 - g"/>
        </state>
    </states>)"));
    sm.playState(H("v/b"));
    CHECK(sm.isClipPlaying(0x9B1));   // q = 1 (registered by v/a's <param>), never set live
    CHECK(sm.isClipPlaying(0x9B2));   // g = 0 -> weight 1
    // `q` is a state <param>, not a machine <global>: set_global ignores it (spec S9.1), so q keeps
    // reading its registered default.
    sm.setGlobal("q", 0.f);
    CHECK(sm.isClipPlaying(0x9B1));
    sm.setGlobal("g", 1.f);
    sm.update(0.f);
    CHECK(sm.isClipPlaying(0x9B1));
    CHECK(!sm.isClipPlaying(0x9B2));
}

// The state `speed` expression is re-evaluated every frame: changing a global mid-state
// changes the playback rate, and set_speed stops the expression from writing.
TEST_CASE(asm_state_speed_expression_is_reevaluated_each_frame) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    sm.registerTestClip("sp", 0x9C1, 2.f);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="rate" value="1"/>
        <state name="s/p" type="loop" speed="rate"><anim name="sp"/></state>
    </states>)"));
    sm.playState(H("s/p"));
    sm.update(0.5f);                                        // 0.5 * 1 / 2 = 0.25
    CHECK(std::fabs(sm.segmentRelativeTime(H("base")) - 0.25f) < 1e-3f);
    sm.setGlobal("rate", 2.f);
    sm.update(0.5f);                                        // + 0.5 * 2 / 2 = 0.5 -> 0.75
    CHECK(std::fabs(sm.segmentRelativeTime(H("base")) - 0.75f) < 1e-3f);
    CHECK(std::fabs(sm.stateSpeed(H("s/p")) - 2.f) < 1e-5f);
    sm.setStateSpeed(H("s/p"), 1.f);                        // explicit override wins from now on
    sm.setGlobal("rate", 4.f);
    sm.update(0.5f);
    CHECK(std::fabs(sm.stateSpeed(H("s/p")) - 1.f) < 1e-5f);
}

// A Mix state exports its current speed as the `speed` variable to its member weights (U3):
// "speed - 1" is 1 (member plays) only because the state's speed is 2.
TEST_CASE(asm_mix_state_exports_speed_variable_to_member_weights) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    for (int fast = 0; fast <= 1; ++fast) {
        AnimationStateMachine sm;
        sm.registerTestClip("c", 0x9D1, 1.f);
        sm.registerTestClip("d", 0x9D2, 1.f);   // tiny always-on member: no all-zero "hold first" fallback
        sm.loadStatesAssetBytes(xmlSpan(std::string(R"(<states>
            <state name="v/m" type="mixloop" )") + (fast ? R"(speed="2")" : "") + R"(>
                <anim name="c" weight="speed - 1"/><anim name="d" weight="1"/></state>
        </states>)"));
        sm.playState(H("v/m"));
        CHECK_EQ(sm.isClipPlaying(0x9D1), fast == 1);
    }
}

// ---- S9.1: segment parameter overrides + machine globals --------------------------------------
// Fixture modelled on cop std.animation_states:1382 (std/stand/still/turn/l, params angle45/90/135).
namespace {
constexpr const char* kTurnXml = R"(<states><global name="female" value="0"/>
    <state name="t/l" type="mixloop">
        <param name="angle45" value="0"/><param name="angle90" value="0"/><param name="angle135" value="0"/>
        <anim name="c45" weight="angle45"/><anim name="c90" weight="angle90"/>
        <anim name="c135" weight="angle135"/><anim name="cd" weight="1"/>
    </state>
    <state name="t/r" type="mixloop"><param name="angle90" value="0"/><anim name="cd" weight="1"/></state>
    <state name="u/m" type="mixloop" segment="upper_body"><param name="angle90" value="0.7"/>
        <anim name="cu" weight="angle90"/></state>
</states>)";

void registerTurnClips(AnimationStateMachine& sm) {
    sm.registerTestClip("c45", 0xA101, 1.f);
    sm.registerTestClip("c90", 0xA102, 1.f);
    sm.registerTestClip("c135", 0xA103, 1.f);
    sm.registerTestClip("cd", 0xA104, 1.f);
    sm.registerTestClip("cu", 0xA105, 1.f);
}
} // namespace

TEST_CASE(asm_set_parameter_writes_state_params_and_mix_weights_see_them) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    registerTurnClips(sm);
    sm.loadStatesAssetBytes(xmlSpan(kTurnXml));
    const uint64_t turn = sm.playState(H("t/l"));
    CHECK_EQ(turn, H("t/l"));
    CHECK_EQ(sm.getSegmentParameter(turn, H("angle90")), 0.f);
    CHECK(!sm.isClipPlaying(0xA102));
    // A multi-pair Lua call is one setSegmentParameter per pair (the binding only decodes varargs).
    CHECK(sm.setSegmentParameter(turn, H("angle90"), 0.4f));
    CHECK(sm.setSegmentParameter(turn, H("angle45"), 0.6f));
    CHECK_EQ(sm.getSegmentParameter(turn, H("angle90")), 0.4f);
    CHECK_EQ(sm.getSegmentParameter(turn, H("angle45")), 0.6f);
    CHECK(sm.dirty());
    CHECK(!sm.isClipPlaying(0xA101));   // setters do not re-weight; the tick does
    sm.update(0.f);
    CHECK(!sm.dirty());                 // cleared after the tick
    CHECK(sm.isClipPlaying(0xA101));   // isClipPlaying needs a member weight > 0.5: 0.6 yes, 0.4 no
    CHECK(!sm.isClipPlaying(0xA102));
    CHECK(!sm.isClipPlaying(0xA103));
    sm.setSegmentParameter(turn, H("angle90"), 0.9f);
    sm.update(0.f);
    CHECK(sm.isClipPlaying(0xA102));
}

TEST_CASE(asm_set_parameter_unknown_name_and_non_current_state_are_no_ops) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    registerTurnClips(sm);
    sm.loadStatesAssetBytes(xmlSpan(kTurnXml));
    const uint64_t turn = sm.playState(H("t/l"));
    CHECK(!sm.setSegmentParameter(turn, H("foo"), 1.f));          // not a <param> of the state
    CHECK_EQ(sm.getSegmentParameter(turn, H("foo")), 0.f);        // get miss = 0
    CHECK(!sm.setSegmentParameter(H("t/r"), H("angle90"), 1.f));  // known state, not current
    CHECK(!sm.setSegmentParameter(H("t/nope"), H("angle90"), 1.f));
    CHECK_EQ(sm.getSegmentParameter(H("t/r"), H("angle90")), 0.f);
    CHECK_EQ(sm.getSegmentParameter(turn, H("angle90")), 0.f);    // the t/r write did not leak
    CHECK(!sm.isClipPlaying(0xA102));
}

TEST_CASE(asm_segment_overrides_are_isolated_between_segments) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    registerTurnClips(sm);
    sm.loadStatesAssetBytes(xmlSpan(kTurnXml));
    const uint64_t base = sm.playState(H("t/l"));
    const uint64_t upper = sm.playState(H("u/m"));
    CHECK(sm.isClipPlaying(0xA105));                              // upper reads its own 0.7
    CHECK_EQ(sm.getSegmentParameter(upper, H("angle90")), 0.7f);
    sm.setSegmentParameter(base, H("angle90"), 0.9f);
    CHECK_EQ(sm.getSegmentParameter(base, H("angle90")), 0.9f);
    CHECK_EQ(sm.getSegmentParameter(upper, H("angle90")), 0.7f);  // same name, other segment untouched
    sm.update(0.f);
    CHECK(sm.isClipPlaying(0xA102));                              // base mix sees 0.9
    CHECK(sm.isClipPlaying(0xA105));                              // upper mix still sees 0.7
    sm.setSegmentParameter(upper, H("angle90"), 0.f);
    sm.update(0.f);
    CHECK(!sm.isClipPlaying(0xA105));                             // upper mix muted
    CHECK_EQ(sm.getSegmentParameter(base, H("angle90")), 0.9f);
    CHECK(sm.isClipPlaying(0xA102));                              // base unaffected by the upper write
}

TEST_CASE(asm_segment_overrides_reset_on_every_enter) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    registerTurnClips(sm);
    sm.loadStatesAssetBytes(xmlSpan(kTurnXml));
    const uint64_t turn = sm.playState(H("t/l"));
    sm.setSegmentParameter(turn, H("angle90"), 0.9f);
    sm.update(0.f);
    CHECK(sm.isClipPlaying(0xA102));
    sm.playState(H("t/l"));                                       // re-enter of the SAME state
    CHECK_EQ(sm.getSegmentParameter(turn, H("angle90")), 0.f);
    CHECK(!sm.isClipPlaying(0xA102));
    sm.setSegmentParameter(turn, H("angle90"), 0.9f);
    sm.playState(H("t/r"));                                       // another state: Lua values do not carry
    CHECK_EQ(sm.getSegmentParameter(turn, H("angle90")), 0.f);    // t/l is no longer current -> 0
    CHECK_EQ(sm.getSegmentParameter(H("t/r"), H("angle90")), 0.f);
}

TEST_CASE(asm_set_parameter_soft_lerps_once_with_either_blend_position) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    registerTurnClips(sm);
    sm.loadStatesAssetBytes(xmlSpan(kTurnXml));
    const uint64_t turn = sm.playState(H("t/l"));
    sm.setSegmentParameter(turn, H("angle90"), 0.4f);
    sm.setSegmentParameterSoft(turn, H("angle90"), 1.f, 0.25f);   // (state, name, v, blend)
    CHECK(std::fabs(sm.getSegmentParameter(turn, H("angle90")) - 0.55f) < 1e-5f);
    sm.setSegmentParameterSoft(turn, H("angle90"), 0.f, 0.5f);    // (state, blend, name, v) decodes alike
    CHECK(std::fabs(sm.getSegmentParameter(turn, H("angle90")) - 0.275f) < 1e-5f);
    CHECK(!sm.setSegmentParameterSoft(turn, H("foo"), 1.f, 0.5f));
}

TEST_CASE(asm_set_global_overwrites_declared_entries_only) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    registerTurnClips(sm);
    sm.loadStatesAssetBytes(xmlSpan(kTurnXml));
    CHECK(sm.setGlobal("female", 1.f));
    CHECK_EQ(sm.getGlobal(H("female")), 1.f);
    CHECK(!sm.setGlobal("undeclared", 1.f));                      // ignored, no new entry
    CHECK_EQ(sm.getGlobal(H("undeclared")), 0.f);
    CHECK(!sm.setGlobal("angle90", 1.f));                         // a state <param> is not a global
    CHECK(sm.setGlobalSoft("female", 0.f, 0.25f));
    CHECK(std::fabs(sm.getGlobal(H("female")) - 0.75f) < 1e-5f);
    CHECK(!sm.setGlobalSoft("undeclared", 0.f, 0.5f));
}

// A <to weight=..> pick reads the machine globals plus the overrides of the segment owning the
// redirecting state (here upper_body's `pick`, while base declares its own, different `pick`).
TEST_CASE(asm_to_pick_sees_redirecting_segments_overrides) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    for (int pick = 0; pick <= 1; ++pick) {
        AnimationStateMachine sm;
        sm.registerTestClip("cb", 0xA201, 1.f);
        sm.registerTestClip("cx", 0xA202, 1.f);
        sm.registerTestClip("c1", 0xA203, 1.f);
        sm.registerTestClip("c2", 0xA204, 1.f);
        sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="g" value="0"/>
            <state name="p/base" type="loop"><param name="pick" value="1"/><anim name="cb"/></state>
            <state name="p/x" type="loop" segment="upper_body"><param name="pick" value="0"/>
                <to name="go" redirect="p/one" weight="pick"/>
                <to name="go" redirect="p/two" weight="1 - pick"/>
                <anim name="cx"/></state>
            <state name="p/one" type="loop"><anim name="c1"/></state>
            <state name="p/two" type="loop"><anim name="c2"/></state>
        </states>)"));
        sm.playState(H("p/base"));
        const uint64_t x = sm.playState(H("p/x"));
        sm.setSegmentParameter(x, H("pick"), static_cast<float>(pick));
        for (int i = 0; i < 6; ++i) {
            sm.playState(H("p/base"));                            // reset the base segment each round
            const uint64_t entered = sm.playRedirect(H("go"));
            CHECK_EQ(entered, pick ? H("p/one") : H("p/two"));
        }
    }
}

// ---- Spec S12.1 play_raw / runtime-created states ----

namespace {
struct RawFixture {
    AnimationStateMachine sm;
    std::vector<std::string> fired;
    RawFixture() {
        sm.setKeyCallback([this](const std::string&, const std::string& cb, const std::string&,
                                 const std::string&, const std::string&) { fired.push_back(cb); });
        sm.registerTestClip("cs_anim", 0xC501, 4.f);
        sm.registerTestClip("bs", 0xC502, 2.f);
        sm.registerTestClip("ub", 0xC503, 2.f);
    }
    void loadTwoSegments() {
        sm.loadStatesAssetBytes(xmlSpan(R"(<states timebase="frames">
            <state name="b/idle" type="loop" segment="base"><anim name="bs"/>
                <keys><key at="exit" callback="b_exit" class_name="base"/></keys></state>
            <state name="u/idle" type="loop" segment="upper"><anim name="ub"/>
                <keys><key at="exit" callback="u_exit" class_name="base"/></keys></state>
        </states>)"));
    }
    const render::MixStateInstance* mix() const {
        return sm.segmentMixForTest(core::math::Hash64::hashString("base", 0));
    }
};
}

TEST_CASE(asm_play_raw_without_params_is_timeblend_leaves_all_segments_and_snaps) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    RawFixture f;
    f.loadTwoSegments();
    CHECK(f.sm.playState(H("b/idle")) != 0);
    CHECK(f.sm.playState(H("u/idle")) != 0);
    f.sm.update(0.1f);
    f.fired.clear();

    const uint64_t entered = f.sm.playRaw(H("cs_anim"));
    CHECK_EQ(entered, H("cs_anim"));                         // returns the state name
    CHECK_EQ(f.fired.size(), size_t(2));                     // both old states fired their exit keys
    if (f.fired.size() == 2) { CHECK(f.fired[0] == "b_exit"); CHECK(f.fired[1] == "u_exit"); }
    CHECK_EQ(f.sm.segmentState(H("base")), H("cs_anim"));
    CHECK_EQ(f.sm.segmentState(H("upper")), uint64_t(0));    // every other segment is left
    CHECK(f.sm.isPlaying(H("cs_anim")));
    CHECK(!f.sm.isPlaying(H("b/idle")));
    CHECK_EQ(f.sm.segmentLayerCountForTest(H("base")), size_t(1));    // snapped: old layer gone at once
    CHECK_EQ(f.sm.segmentLayerCountForTest(H("upper")), size_t(0));
    CHECK(f.sm.segmentBlendDurationForTest(H("base")) == 0.f);

    // set_parameter(name, "t", 0.25): the member time follows t and never finishes.
    CHECK(f.sm.setSegmentParameter(H("cs_anim"), H("t"), 0.25f));
    f.sm.update(0.016f);
    CHECK(f.mix() != nullptr && f.mix()->memberCountForTest() == 1);
    CHECK(std::fabs(f.mix()->controllerTimeForTest(0) - 0.25f * 4.f) < 1e-4f);
    for (int i = 0; i < 10; ++i) f.sm.update(1.f);
    CHECK(std::fabs(f.mix()->controllerTimeForTest(0) - 1.f) < 1e-4f);
    CHECK(!f.sm.segmentFinishedForTest(H("base")));
    CHECK(f.sm.variableDeclaredForTest(H("t")));             // the machine variable t is created
}

TEST_CASE(asm_play_raw_type_selects_single_or_timeblend_exactly) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const auto run = [&](const char* type, int seconds) {
        RawFixture f;
        render::RawStateParams p;
        p.type = type;
        CHECK_EQ(f.sm.playRaw(H("cs_anim"), p), H("cs_anim"));
        f.sm.update(0.016f);
        for (int s = 0; s < seconds; ++s) f.sm.update(1.f);
        return std::pair<bool, bool>{f.sm.segmentFinishedForTest(H("base")),
                                     f.sm.segmentState(H("base")) == H("cs_anim")};
    };
    // "once": plays through (clip 4 s) and holds the last frame; segment flagged finished, still current.
    const auto once = run("once", 6);
    CHECK(once.first && once.second);
    // "loop": wraps, never finishes.
    const auto loop = run("loop", 9);
    CHECK(!loop.first && loop.second);
    // Anything else - "mix", "timeblend", wrong case - is a TimeBlend: frozen at t = 0, never finishes.
    for (const char* other : {"mix", "timeblend", "LOOP", "Once", ""}) {
        const auto r = run(other, 6);
        CHECK(!r.first && r.second);
    }
    RawFixture f;
    render::RawStateParams p;
    p.type = "mix";
    f.sm.playRaw(H("cs_anim"), p);
    f.sm.update(5.f);
    CHECK(std::fabs(f.mix()->controllerTimeForTest(0) - 0.f) < 1e-4f);   // TimeBlend pins time to t = 0
    p = {};
    p.type = "loop";
    f.sm.playRaw(H("cs_anim"), p);
    f.sm.update(1.f);
    CHECK(std::fabs(f.mix()->controllerTimeForTest(0) - 1.f) < 1e-4f);  // looping single advances at speed 1
}

TEST_CASE(asm_play_raw_t_param_seeds_first_frame_and_second_call_replaces_with_fresh_override) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    RawFixture f;
    render::RawStateParams p;
    p.t = 0.5f;
    f.sm.playRaw(H("cs_anim"), p);
    f.sm.update(0.016f);
    CHECK(std::fabs(f.mix()->controllerTimeForTest(0) - 2.f) < 1e-4f);          // 0.5 * 4 s

    f.sm.setSegmentParameter(H("cs_anim"), H("t"), 0.25f);
    f.sm.update(0.016f);
    CHECK(std::fabs(f.mix()->controllerTimeForTest(0) - 1.f) < 1e-4f);

    // Second call: a NEW state replaces the map entry; the 0.25 override must not leak into it.
    CHECK_EQ(f.sm.playRaw(H("cs_anim")), H("cs_anim"));
    f.sm.update(0.016f);
    CHECK(std::fabs(f.mix()->controllerTimeForTest(0) - 0.f) < 1e-4f);
    const auto names = f.sm.stateNames();
    CHECK_EQ(std::count(names.begin(), names.end(), H("cs_anim")), std::ptrdiff_t(2));   // appended again
}

TEST_CASE(asm_play_raw_replaces_an_authored_state_and_disabled_machine_returns_empty) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    RawFixture f;
    f.sm.loadStatesAssetBytes(xmlSpan(R"(<states>
        <state name="cs_anim" type="once" segment="upper"><anim name="ub"/></state>
        <state name="b/idle" type="loop" segment="base"><anim name="bs"/></state>
    </states>)"));
    CHECK(f.sm.playState(H("b/idle")) != 0);
    f.sm.update(0.1f);

    f.sm.setEnabled(false);
    CHECK_EQ(f.sm.playRaw(H("cs_anim")), uint64_t(0));                  // Idstring("") sentinel
    CHECK_EQ(f.sm.segmentState(H("base")), H("b/idle"));                // nothing changed
    CHECK(f.sm.stateNames().size() == 2);
    f.sm.setEnabled(true);

    CHECK_EQ(f.sm.playRaw(H("cs_anim")), H("cs_anim"));
    // The authored upper-segment "once" definition is gone: the name now lives in base as a raw state.
    CHECK_EQ(f.sm.segmentState(H("base")), H("cs_anim"));
    CHECK(f.sm.isPlaying(H("cs_anim")));
    f.sm.update(0.016f);
    for (int i = 0; i < 6; ++i) f.sm.update(1.f);
    CHECK(!f.sm.segmentFinishedForTest(H("base")));                     // TimeBlend, not the authored once
}

TEST_CASE(asm_config_state_animations_lists_member_clip_names) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    RawFixture f;
    f.sm.loadStatesAssetBytes(xmlSpan(R"(<states><global name="g" value="0"/>
        <state name="m/mix" type="mix"><anim name="bs" weight="g"/><anim name="ub"/></state>
        <state name="m/empty" type="emptyloop"/>
    </states>)"));
    CHECK(f.sm.hasState(H("m/mix")));
    CHECK(!f.sm.hasState(H("nope")));
    const auto mixAnims = f.sm.stateAnimations(H("m/mix"));
    CHECK(mixAnims.size() == 2 && mixAnims[0] == H("bs") && mixAnims[1] == H("ub"));
    CHECK(f.sm.stateAnimations(H("m/empty")).empty());
    CHECK(f.sm.stateAnimations(H("nope")).empty());
    f.sm.playRaw(H("cs_anim"));
    const auto raw = f.sm.stateAnimations(H("cs_anim"));
    CHECK(raw.size() == 1 && raw[0] == H("cs_anim"));
    const auto names = f.sm.stateNames();
    CHECK(names.size() == 3 && names[0] == H("m/mix") && names[1] == H("m/empty") && names[2] == H("cs_anim"));
}

TEST_CASE(asm_play_raw_blend_set_applies_only_when_the_clip_record_is_created) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    const auto spineCoverage = [&](const AnimationStateMachine& sm) {
        for (const auto& b : sm.segmentPoseFrameForTest(H("base")).bones)
            if (b.boneNameHash == H("Spine")) return b.coverage;
        return -1.f;
    };
    render::AnimationTrack spine;
    spine.boneNameHash = H("Spine");
    spine.positionKeys = {{0.f, 1.f, 2.f, 3.f}};
    auto mask = std::make_shared<render::BoneMask>();
    mask->weights[H("Spine")] = 0.5f;
    render::RawStateParams p;
    p.type = "loop";
    p.blendSet = H("half_spine");

    // Clip already known to the instance: the existing record is reused, blend_set ignored.
    AnimationStateMachine known;
    known.registerTestClip("spine_clip", 0xC510, 2.f, {spine});
    known.registerTestBlendSet("half_spine", mask);
    known.playRaw(H("spine_clip"), p);
    known.update(0.016f);
    CHECK(std::fabs(spineCoverage(known) - 1.f) < 1e-5f);

    // Unknown clip: a record {file = name, blend_set} is created; it resolves nothing to load here,
    // but the state is entered all the same.
    AnimationStateMachine fresh;
    fresh.registerTestBlendSet("half_spine", mask);
    CHECK_EQ(fresh.playRaw(H("not_in_subset"), p), H("not_in_subset"));
    fresh.update(0.016f);
    CHECK_EQ(fresh.segmentState(H("base")), H("not_in_subset"));
}

namespace {
// A reader that serves an (empty) machine file so ensureOwnLoaded completes for a scoped instance.
void serveEmptyMachine() {
    AnimationStateMachine::setResourceReaderForTest(
        [](uint64_t, animation::AnimationAssetKind kind) -> std::optional<std::vector<uint8_t>> {
            if (kind != animation::AnimationAssetKind::StateMachine) return std::nullopt;
            static const std::string xml = "<animation_state_machine/>";
            return std::vector<uint8_t>(xml.begin(), xml.end());
        });
}
}

TEST_CASE(asm_play_raw_registers_on_the_shared_definition_for_other_instances) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    serveEmptyMachine();
    const uint64_t machineFile = H("tests/play_raw_shared_machine");
    AnimationStateMachine a, b;
    for (AnimationStateMachine* sm : {&a, &b}) {
        sm->registerTestClip("cs_anim", 0xC501, 4.f);
        sm->registerTestClip("fps_x", 0xC520, 2.f);
        sm->setFileScope(machineFile);
        sm->loadStatesAssetBytes(xmlSpan(R"(<states><state name="fps_x" type="loop"><anim name="fps_x"/></state></states>)"));
    }
    CHECK(a.playRaw(H("cs_anim")) == H("cs_anim"));
    // b adopts the raw state (state map + name list) the next time it consults the definition.
    CHECK(b.hasState(H("cs_anim")));
    const auto names = b.stateNames();
    CHECK(std::count(names.begin(), names.end(), H("cs_anim")) == 1);
    CHECK(b.playState(H("cs_anim")) != 0);
    b.update(0.016f);
    // The t override cell belongs to the definition: a set_parameter on a drives b.
    a.setSegmentParameter(H("cs_anim"), H("t"), 0.5f);
    b.update(0.016f);
    CHECK(std::fabs(b.segmentMixForTest(H("base"))->controllerTimeForTest(0) - 2.f) < 1e-4f);

    // A raw state named like an authored one replaces it for every instance of the definition.
    CHECK(a.playRaw(H("fps_x")) == H("fps_x"));
    CHECK(b.playState(H("fps_x")) != 0);
    for (int i = 0; i < 5; ++i) b.update(1.f);   // authored loop would wrap; raw TimeBlend pins t = 0
    CHECK(std::fabs(b.segmentMixForTest(H("base"))->controllerTimeForTest(0)) < 1e-4f);
    AnimationStateMachine::setResourceReaderForTest({});
}

// ---- Spec S13.1a: TimeBlend states fire keys through the generic path ----

TEST_CASE(asm_timeblend_state_keys_time_enter_exit_fire_relative_loop_full_blend_do_not) {
    using core::math::Hash64;
    const auto H = [](const char* s){ return Hash64::hashString(s, 0); };
    AnimationStateMachine sm;
    std::vector<std::pair<std::string, double>> fired;
    double now = 0.0;
    sm.setKeyCallback([&](const std::string&, const std::string& cb, const std::string&,
                          const std::string&, const std::string&) { fired.emplace_back(cb, now); });
    registerTimeBlendClips(sm);
    sm.loadStatesAssetBytes(xmlSpan(R"(<states timebase="frames"><global name="falcogini" value="1"/>
        <state name="tb/keys" type="timeblend" segment="base">
            <anim name="tb_a" time="1" weight="falcogini"/>
            <keys>
                <key at="enter" callback="k_enter" class_name="base"/>
                <key at="15" callback="k_frame15" class_name="base"/>
                <key at="exit" callback="k_exit" class_name="base"/>
                <key at="loop" callback="k_loop" class_name="base"/>
                <key at="full_blend" callback="k_full" class_name="base"/>
            </keys>
            <keys timebase="relative"><key at="0.5" callback="k_rel" class_name="base"/></keys>
        </state>
    </states>)"));
    CHECK(sm.playState(H("tb/keys")) != 0);
    CHECK(fired.size() == 1 && fired[0].first == "k_enter");
    for (int i = 0; i < 1000; ++i) { now += 0.01; sm.update(0.01f); }    // 10 s
    int frame15 = 0, other = 0;
    for (const auto& [name, at] : fired) {
        if (name == "k_frame15") { ++frame15; CHECK(at > 0.49 && at < 0.52); }
        else if (name != "k_enter") ++other;                             // k_rel / k_loop / k_full never
    }
    CHECK_EQ(frame15, 1);
    CHECK_EQ(other, 0);

    // Re-entering the same state: exit keys first, then enter keys, in the same call.
    fired.clear();
    CHECK(sm.playState(H("tb/keys")) != 0);
    CHECK(fired.size() == 2 && fired[0].first == "k_exit" && fired[1].first == "k_enter");
}
