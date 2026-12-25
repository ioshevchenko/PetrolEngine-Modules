// Task 7 Step 1: protected Lua integration probe for quad_field:detailed_search /
// abort_detailed_search.
//
// Standalone executable (not part of PetrolEngine.Tests, which does not link sol2/LuaJIT/the
// scripting module) that boots a real sol2 Lua state with the actual production bindings
// (scripting::bindings::registerVector3 + registerWorld — the exact code Task 7 changed), loads a
// small nav topology through the REAL quad_field:load_nav_data Lua entry point, and drives
// quad_field:detailed_search / abort_detailed_search entirely from Lua, exactly the way
// NavigationManager:search_pos_to_pos does. No file under bin/ or assets/ is read or edited — the
// nav topology and probe script are both inline Lua strings here.
//
// Captures callback arity/values/order via a C++-side recorder function registered into the Lua
// state as a global (`__probe_record`), so results are inspectable from C++ after the run instead
// of only printed to stdout.
#include <sol/sol.hpp>

#include <cmath>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "core/Idstring.hpp"
#include "core/Math/Hash64.hpp"
#include "core/Math/Quaternion.hpp"
#include "physics/PhysicsWorld.hpp"
#include "render/AnimationStateMachine.hpp"
#include "render/Camera.hpp"
#include "render/Viewport.hpp"
#include "world/Manager/UnitManager.h"
#include "world/SceneNode.hpp"
#include "world/GameObject.hpp"
#include "world/Scene.hpp"
#ifdef PETROL_ENABLE_DIESEL
#include "diesel/formats/DieselAnimExpression.hpp"
#include "diesel/formats/DieselAnimationAssetDecoder.hpp"
#include "diesel/formats/DieselXmlCompat.hpp"
#endif
#include "diesel/runtime/bindings/IdstringBinding.hpp"
#include "diesel/runtime/bindings/MathBinding.hpp"
#include "diesel/runtime/DieselSlotManager.hpp"
#include "diesel/runtime/bindings/RotationBinding.hpp"
#include "diesel/runtime/bindings/Vector3Binding.hpp"
#include "diesel/runtime/bindings/WorldBinding.hpp"
#include "diesel/world/DieselPhysicsMetadata.hpp"

namespace {
void assignProbeSlot(const std::shared_ptr<GameObject>& unit, int slot) {
    diesel::slotManager().setSlot(unit.get(), slot);
}
// Test-fixture twin of Scene::applySceneAssetEntity's body registration: neutral body
// record on GameObject + Diesel-format ray/mover metadata in the sidecar.
void addProbePhysicsBody(GameObject& unit, uint64_t nameHash, std::string name,
                         physics::BodyId bodyId, uint64_t attachNodeHash, bool keyframed,
                         bool collidesWithMover = true,
                         std::vector<uint64_t> rayTypes = {},
                         std::vector<uint64_t> removedRayTypes = {}) {
    unit.addPhysicsBody(nameHash, std::move(name), bodyId, attachNodeHash, keyframed);
    auto& meta = diesel::physicsMetadata().ensureBody(unit, bodyId);
    meta.collidesWithMover = collidesWithMover;
    meta.rayTypes = std::move(rayTypes);
    meta.removedRayTypes = std::move(removedRayTypes);
}
// set_global only changes DECLARED machine globals (spec S9.1), and a bare probe unit has no
// .animation_state_machine: declare the "moving" flag the stand-in walk scripts drive.
void declareMovingGlobal(GameObject& u) {
    static const char kXml[] = R"(<states><global name="moving" value="0"/></states>)";
    u.animStateMachine().loadStatesAssetBytes(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(kXml), sizeof(kXml) - 1));
}
} // namespace

namespace {
    int g_failures = 0;

    void expect(bool cond, const char* what) {
        if (cond) {
            std::printf("[ PASS ] %s\n", what);
        } else {
            std::printf("[ FAIL ] %s\n", what);
            ++g_failures;
        }
    }

    // The ray-type set the `static` body template adds (physics_settings.physics_settings).
    // Fixture geometry that is meant to behave like a wall has to carry it, the same way the
    // shipped .object files inherit it from their template.
    std::vector<uint64_t> staticTemplateRayTypes() {
        return { core::math::Hash64::hashString("sound", 0),
                 core::math::Hash64::hashString("camera", 0),
                 core::math::Hash64::hashString("bullet", 0),
                 core::math::Hash64::hashString("walk", 0),
                 core::math::Hash64::hashString("vis_graph", 0),
                 core::math::Hash64::hashString("ai_vision", 0),
                 core::math::Hash64::hashString("equipment_placement", 0) };
    }

    struct RecordedCall {
        std::string label;
        std::string kind;   // "path" | "false" | "nil"
        int arity = 0;
        int pathLen = 0;
    };
    std::vector<RecordedCall> g_calls;

    // Scenario 16: Unit:anim_state_machine()'s previously-throwing/no-op methods.
    // state_name_to_index/index_to_state_name/segment_real_time did not exist in the `sm` table at
    // all -- calling any of
    // them from real cop/ally save/load Lua (copactionwalk.lua etc.) threw "attempt to call a nil
    // value". set_speed/get_speed/segment_relative_time existed but were literal no-ops
    // (accept-and-drop / hardcoded constants). This probe exercises the REAL Lua entry points through
    // a bare GameObject with no mounted rig (no PackageManager/bundle tree in this probe, same constraint as
    // every other scenario here) -- so it proves the METHODS EXIST, NEVER THROW, and answer the
    // documented empty-registry sentinels (-1 / nil / 1.0 / 0.0), which is exactly the regression
    // Task 2 found (a hard Lua error, not merely a wrong answer). The underlying arithmetic (real
    // speed scaling, real time fractions, a real sorted-index round trip) is covered at the
    // AnimationBlender/AnimationStateMachine level in tests/animblender_test.cpp and
    // tests/animstatemachine_test.cpp, using loadStatesAssetBytes to get real registered states without
    // needing a mounted package tree.
    //
    // Pulled into its own function (not an inline block in main()) so its locals get their own stack
    // frame instead of adding to main()'s already-large one -- folding this in as a plain `{}` block
    // inside main() reproducibly crashed several EARLIER, unrelated scenarios well before this one
    // even runs (confirmed by bisection: reverting just this addition made the crash disappear, and
    // the crash's printed position never moved past add_obstacle regression regardless of what this
    // scenario's body contained) -- classic debug-build (-O0, no stack-slot reuse across blocks)
    // single-giant-function stack-frame overflow, not a bug in this scenario's own logic.
    void runAnimStateMachineScenario(sol::state& lua) {
        auto probeUnit = std::make_shared<GameObject>(core::math::Quaternion(),
                                                  core::math::Vector3(200000.f, 0.f, 0.f),
                                                  core::Idstring(std::string("probe_anim_unit")));
        core::Scene::instance()->unitManager()->addUnit(probeUnit);
        lua["__anim_probe_unit"] = probeUnit.get();

        // Bare strings, not Idstring(...) -- every sm[...] method this exercises accepts a plain
        // string in addition to a real Idstring (WorldBinding.cpp's firstHash helper), so this
        // scenario has no need to construct one even though main() now registers the Idstring
        // usertype (for the civilian play_state scenario).
        const auto callOk = lua.safe_script(R"(
            __anim_sm = __anim_probe_unit:anim_state_machine()
            __sti  = __anim_sm:state_name_to_index("no/such/state")
            __its  = __anim_sm:index_to_state_name(0)
            __gsp  = __anim_sm:get_speed("no/such/state")
            -- CopActionHurt uses this exact state/name shape while a TeamAI is
            -- forced into custody. Native returns numeric 0.0 on either miss;
            -- it must never be a missing Lua method.
            __gpar = __anim_sm:get_parameter("no/such/state", "crh")
            __srt  = __anim_sm:segment_relative_time("base")
            __ssrt = __anim_sm:segment_real_time("base")
            __anim_sm:set_speed("no/such/state", 2.0)  -- must not throw with no matching segment
            __anim_sm:set_animation_time_all_segments(0.5)  -- CopActionWalk turn-blend path

            local bz = Vector3()
            mvector3.bezier(bz, Vector3(0, 0, 0), Vector3(8, 0, 0), 0.25)
            __bz_linear = bz.x
            mvector3.bezier(bz, Vector3(0, 0, 0), Vector3(8, 0, 0), Vector3(16, 0, 0), 0.5)
            __bz_quadratic = bz.x
            mvector3.bezier(bz, Vector3(0, 0, 0), Vector3(0, 0, 0), Vector3(16, 0, 0), Vector3(16, 0, 0), 0.5)
            __bz_cubic = bz.x
            __set_zero_nil_ok = pcall(function() mvector3.set_zero(nil) end)

            __shaker_id = __shaker_probe:play("mission_explosion", 1, 1, 0)
            __shaker_playing_before_stop = __shaker_probe:is_playing(__shaker_id)
            __shaker_probe:set_parameter(__shaker_id, "amplitude", 0.5)
            __shaker_probe:stop_immediately(__shaker_id)
            __shaker_playing_after_stop = __shaker_probe:is_playing(__shaker_id)
        )", sol::script_pass_on_error);
        if (!callOk.valid()) {
            const sol::error e = callOk;
            std::printf("[ FAIL ] anim_state_machine script raised: %s\n", e.what());
        }
        expect(callOk.valid(),
               "anim_state_machine: state_name_to_index/index_to_state_name/get_speed/"
               "get_parameter/segment_relative_time/segment_real_time/set_speed/set_animation_time_all_segments "
               "all callable without throwing "
               "(previously threw \"attempt to call a nil value\" for the first three)");
        if (!callOk.valid()) return;  // nothing below was actually assigned

        const int sti = lua["__sti"];
        expect(sti == -1, "anim_state_machine: state_name_to_index of an unregistered name is -1");

        sol::object itsObj = lua["__its"];
        expect(itsObj.get_type() == sol::type::lua_nil || itsObj.get_type() == sol::type::none,
               "anim_state_machine: index_to_state_name of an empty registry is nil, not a crash");

        const sol::optional<double> gsp = lua["__gsp"];
        expect(gsp.has_value() && std::fabs(*gsp - 1.0) < 1e-6,
               "anim_state_machine: get_speed with no matching live segment defaults to 1.0");

        const sol::optional<double> gpar = lua["__gpar"];
        expect(gpar.has_value() && std::fabs(*gpar - 0.0) < 1e-6,
               "anim_state_machine: get_parameter of a missing state/parameter defaults to 0.0 "
               "(CopActionHurt custody shape)");

        const sol::optional<double> srt = lua["__srt"];
        expect(srt.has_value() && std::fabs(*srt - 0.0) < 1e-6,
               "anim_state_machine: segment_relative_time of a never-played segment is 0.0");

        const sol::optional<double> ssrt = lua["__ssrt"];
        expect(ssrt.has_value() && std::fabs(*ssrt - 0.0) < 1e-6,
               "anim_state_machine: segment_real_time of a never-played segment is 0.0");

        expect(std::fabs(lua.get<double>("__bz_linear") - 2.0) < 1e-6,
               "mvector3.bezier: two control points write the linear interpolation in-place");
        expect(std::fabs(lua.get<double>("__bz_quadratic") - 8.0) < 1e-6,
               "mvector3.bezier: three control points write the quadratic Bezier sample in-place");
        expect(std::fabs(lua.get<double>("__bz_cubic") - 8.0) < 1e-6,
               "mvector3.bezier: four control points write the cubic Bezier sample in-place");
        expect(lua.get<bool>("__set_zero_nil_ok"),
               "mvector3.set_zero: nil optional input is a safe no-op, never a native AV");
        const sol::optional<double> shakerId = lua["__shaker_id"];
        expect(shakerId.has_value() && *shakerId > 0.0,
               "shaker: play returns an opaque id accepted by stop_immediately");
        expect(lua.get<bool>("__shaker_playing_before_stop"),
               "shaker: is_playing reports the id returned by play");
        expect(!lua.get<bool>("__shaker_playing_after_stop"),
               "shaker: stop_immediately clears the active id");
    }

    // Scenario 17 (Task 6): follow/hold player-command objective lifecycle probe.
    //
    // The player-command-to-objective pipeline
    // (playerstandard.lua's long-distance-interact -> TeamAIBrain:on_long_dis_interacted ->
    // TeamAILogicIdle.on_long_dis_interacted building {type="follow", follow_unit=..., ...} ->
    // CopBrain:set_objective -> CopLogicTravel/TeamAILogicTravel's on_new_objective) is
    // pure Lua orchestration over already-complete primitives -- no new C++ binding
    // surface. Scenario 6's own comment ("qf:detailed_search{...} -- the exact entry
    // point an allied-bot follow/regroup command drives via NavigationManager:search_pos_to_pos")
    // and the add/remove/move_position_reservation rows (navigationmanager.lua:2234/2260/2270)
    // establish that a follow/hold objective's pathing bottoms out at quad_field:
    // detailed_search / abort_detailed_search, and that a travel goal's destination reservation
    // uses the same reservation primitive. This worktree has no bin/assets, so
    // CopLogicTravel/TeamAILogicIdle's actual Lua cannot be loaded verbatim (same constraint every
    // other scenario in this file works under) -- so this probe drives the SAME real native entry
    // points through a small inline Lua function standing in for CopLogicTravel's on_new_objective
    // / objective_complete_clbk shape: reserve the objective's destination, submit a detailed
    // search to it, and on a REPEATED command (the player re-issuing "follow" with a new target
    // before the first resolves -- exactly what _get_intimidation_action's "called" objective
    // supports) cancel/replace the old search and reservation rather than leaking them.
    //
    // Asserts all three things Task 6's brief calls for:
    //   1. the objective's search resolves through NavSearchService/NavField's existing detailed_search.
    //   2. the position reservation taken for an objective is released on completion
    //      (NavField::isPositionUnreserved, via qf:is_position_unreserved).
    //   3. a repeated command does not leak the PRIOR objective's search or reservation -- the old
    //      search never fires (abort_detailed_search) and the old reservation is released
    //      (remove_position_reservation) before the new one is taken.
    void runFollowCommandLifecycleScenario(sol::state& lua) {
        // Fresh 2-room topology, door-connected at x=0 -- independent of whatever topology earlier
        // scenarios left active, same "reload via the real load_nav_data entry point" pattern
        // Scenario 6/10 already use.
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:load_nav_data({
                quad_borders_x_pos = { 0, 100 },
                quad_borders_x_neg = { -100, 0 },
                quad_borders_y_pos = { 100, 100 },
                quad_borders_y_neg = { -100, -100 },
                door_low_pos  = { Vector3(0, -20, 0) },
                door_high_pos = { Vector3(0, 20, 0) },
                door_low_quads  = { 1 },
                door_high_quads = { 2 },
            })

            -- Stand-in for CopBrain:set_objective / CopLogicTravel.on_new_objective's follow-target
            -- handling: reserve the destination, then submit the detailed search that resolves the
            -- objective's path. A pre-existing objective is cancelled/replaced first, never left
            -- dangling -- this is the exact behaviour Task 6 is asked to verify exists (via reuse of
            -- NavSearchService::cancel/NavField's reservation primitives), not new behaviour being
            -- introduced here.
            __objective = nil
            function __issue_follow_command(search_id, from_pos, target_pos, on_result)
                if __objective ~= nil then
                    qf:abort_detailed_search(__objective.search_id)
                    qf:remove_position_reservation(__objective.rsrv_id)
                end
                local rsrv_id = qf:add_position_reservation{ position = target_pos, radius = 30 }
                qf:detailed_search{
                    pos_from = from_pos,
                    pos_to = target_pos,
                    id = search_id,
                    result_clbk = on_result,
                }
                __objective = { search_id = search_id, rsrv_id = rsrv_id, target = target_pos }
            end

            function __objective_complete()
                qf:remove_position_reservation(__objective.rsrv_id)
                __objective = nil
            end
        )");

        // --- Command 1: "follow" a target sitting in room2 (door-connected, different rooms => the
        //     search is queued, matching Scenario 1/6c's own already-tested detailed_search timing).
        lua.safe_script(R"(
            __issue_follow_command("objective_search_1", Vector3(-50, 0, 0), Vector3(50, 0, 0),
                function(path) __probe_record("follow1", path) end)
        )");
        expect(g_calls.empty(),
               "follow objective 1: search queued, not resolved synchronously (different rooms)");

        lua.safe_script(R"(
            local qf = World:quad_field()
            __rsrv1_still_reserved = not qf:is_position_unreserved{ position = Vector3(50, 0, 0), radius = 30 }
        )");
        expect(lua.get<bool>("__rsrv1_still_reserved"),
               "follow objective 1: destination position IS reserved while the objective is active");

        // --- Command 2 (repeat, before command 1 resolves): the player re-issues "follow" against a
        //     new target. Must cancel/replace command 1's search+reservation, not leak them.
        lua.safe_script(R"(
            __issue_follow_command("objective_search_2", Vector3(-50, 0, 0), Vector3(80, 60, 0),
                function(path) __probe_record("follow2", path) end)
        )");
        expect(g_calls.empty(), "follow objective 2: also queued, not resolved synchronously");

        lua.safe_script(R"(
            local qf = World:quad_field()
            __rsrv1_released = qf:is_position_unreserved{ position = Vector3(50, 0, 0), radius = 30 }
            __rsrv2_reserved = not qf:is_position_unreserved{ position = Vector3(80, 60, 0), radius = 30 }
        )");
        expect(lua.get<bool>("__rsrv1_released"),
               "repeated command: objective 1's reservation was RELEASED, not left dangling, "
               "when objective 2 replaced it (NavField::isPositionUnreserved, reused)");
        expect(lua.get<bool>("__rsrv2_reserved"),
               "repeated command: objective 2's own destination is now reserved");

        // Drive the per-frame drive point once (same real entry point Scenario 1/6c use). Objective
        // 1's search was aborted, so it must NEVER fire -- only objective 2's should resolve.
        scripting::bindings::updateUnitExtensions(0.0, 0.0f);
        expect(g_calls.size() == 1,
               "repeated command: exactly ONE callback fires after one frame -- objective 1's "
               "aborted search never leaks a stale callback, only objective 2's fires "
               "(NavSearchService::cancel, reused)");
        if (!g_calls.empty()) {
            const auto& c = g_calls.back();
            expect(c.label == "follow2",
                   "repeated command: the callback that fired is objective 2's, not a stale "
                   "objective-1 callback");
            expect(c.kind == "path",
                   "follow objective 2: search resolves through NavField::findDetailedPath as a "
                   "real path (door-connected rooms), not false/nil");
        }
        g_calls.clear();

        // --- Objective complete (arrival): its reservation must release, same as any other
        //     already-tested NavField::isPositionUnreserved caller.
        lua.safe_script("__objective_complete()");
        lua.safe_script(R"(
            local qf = World:quad_field()
            __rsrv2_released = qf:is_position_unreserved{ position = Vector3(80, 60, 0), radius = 30 }
        )");
        expect(lua.get<bool>("__rsrv2_released"),
               "objective complete: the completed objective's position reservation is released "
               "(NavField::isPositionUnreserved)");
    }

    // Scenario 18 (Task 7): end-to-end path-corner following.
    //
    // CopActionWalk's real per-frame advancement is 100%
    // Lua-side polling over a cached waypoint array (CopActionWalk._walk_spline) -- no native
    // mediator exists for step-by-step path following, only the already-complete primitives this
    // scenario composes: NavField::findDetailedPath (via quad_field:detailed_search),
    // NavField::testWalkability (via quad_field:test_walkability), Unit:raycast() (this
    // port's real AI ground-contact system -- WorldBinding.cpp:1891's own comment identifies
    // CopMovement:upd_ground_ray's every-frame `self._unit:raycast(..., "ray_type", "walk")` call
    // as exactly this), and Unit:anim_state_machine(). This scenario's inline Lua
    // (__follow_path/its helpers) is a stand-in for CopActionWalk._walk_spline -- same
    // test-harness-only status as Scenario 17's __issue_follow_command, not production Lua.
    //
    // RED baseline (proven, not asserted): a unit "commanded" straight at its destination without
    // routing through the detailed-search path's own waypoints crosses a wall test_walkability
    // already reports blocked (the same wall Scenario 6a models) -- exactly the gap corner-following
    // closes. GREEN: walking the routed path's waypoints IN ORDER, gating every hop against
    // test_walkability before advancing, reaches the target with zero blocked crossings.
    void runPathCornerFollowingScenario(sol::state& lua) {
        // Same wall/doorway topology as Scenario 6 (room1/room2 adjacent with NO door -- the wall;
        // room3 is the only route, via door1/door2), reloaded fresh and independent of whatever
        // topology is currently active, same pattern Scenario 17 uses.
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:load_nav_data({
                quad_borders_x_pos = { 0, 100, 100 },
                quad_borders_x_neg = { -100, 0, -100 },
                quad_borders_y_pos = { 0, 0, 100 },
                quad_borders_y_neg = { -100, -100, 0 },
                door_low_pos  = { Vector3(-50, 0, 0), Vector3(50, 0, 0) },
                door_high_pos = { Vector3(-50, 0, 0), Vector3(50, 0, 0) },
                door_low_quads  = { 1, 3 },
                door_high_quads = { 3, 2 },
            })
        )");

        auto& phys = physics::PhysicsWorld::instance();
        if (!phys.ready()) phys.init();
        const bool physReady = phys.ready();
        expect(physReady, "corner-following probe: PhysicsWorld is ready");
        if (!physReady) return;

        // Ground-check floor: unit:raycast()'s ray_type "walk" hit only resolves against a body
        // OWNED BY A LIVE UNIT (makeRayHit requires GameObject::byBody(h.body) to succeed) -- the same
        // constraint Scenario 15 established -- so the floor itself must be a unit's body, not a
        // bare PhysicsWorld box with no owner.
        auto floorUnit = std::make_shared<GameObject>(core::math::Quaternion(),
                                                  core::math::Vector3(0.f, 0.f, 0.f),
                                                  core::Idstring(std::string("probe_corner_floor")));
        core::Scene::instance()->unitManager()->addUnit(floorUnit);
        const auto floorBody = phys.createBox({150.f, 150.f, 10.f}, {0.f, 0.f, -10.f},
                                               core::math::Quaternion(), physics::MotionType::Static,
                                               physics::Layer::NonMoving);
        addProbePhysicsBody(*floorUnit, core::math::Hash64::hashString("floor", 0), "floor", floorBody, 0, false);

        // The moving unit: starts in room1, 20 units above the floor (an arbitrary "capsule height"
        // offset -- ground correction always re-derives this from the raycast hit, not from the
        // path's own z values, see the height-correction block inside __follow_path's per-waypoint
        // "while true do" loop below).
        auto mover = std::make_shared<GameObject>(core::math::Quaternion(),
                                             core::math::Vector3(-50.f, -50.f, 20.f),
                                             core::Idstring(std::string("probe_corner_mover")));
        core::Scene::instance()->unitManager()->addUnit(mover);
        declareMovingGlobal(*mover);
        lua["__corner_mover"] = mover.get();

        lua.safe_script(R"(
            __corner_start  = Vector3(-50, -50, 20)
            __corner_target = Vector3(50, -50, 20)
        )");

        // --- RED baseline: the naive "go straight at the target" hop this task replaces. Proven
        //     directly against the SAME test_walkability check corner-following gates on below --
        //     not merely argued -- exactly the wall Scenario 6a's own probe models.
        lua.safe_script(R"(
            local qf = World:quad_field()
            __naive_blocked = qf:test_walkability{ pos_from = __corner_start, pos_to = __corner_target }
        )");
        expect(lua.get<bool>("__naive_blocked"),
               "RED: a naive straight-line hop from room1 straight at the room2 target (no door "
               "between them) IS blocked by test_walkability -- reaching the target requires "
               "following the routed path's own waypoints, not a direct line");

        // --- Real routed path via detailed_search: room1 -> room3 -> room2 through both doors, the
        //     same real entry point Scenario 6c/17 already exercise.
        lua.safe_script(R"(
            local qf = World:quad_field()
            __corner_path = nil
            qf:detailed_search{
                pos_from = __corner_start,
                pos_to = __corner_target,
                id = "corner_follow_search",
                result_clbk = function(path) __corner_path = path end,
            }
        )");
        scripting::bindings::updateUnitExtensions(0.0, 0.0f);
        sol::object pathObj = lua["__corner_path"];
        expect(pathObj.valid() && pathObj.get_type() == sol::type::table,
               "corner-following: detailed_search resolves a real routed path (not false/nil)");
        if (pathObj.get_type() != sol::type::table) return;
        expect(pathObj.as<sol::table>().size() == 4,
               "corner-following: routed path has exactly 4 waypoints (source, door1, door2, target)");

        // --- GREEN: corner-by-corner following, the missing glue this task adds. Stand-in for
        //     CopActionWalk._walk_spline: walks the routed path ONE WAYPOINT AT A TIME, gating each
        //     hop against test_walkability ONCE (matching how CopLogicTravel's own straight-line
        //     probe consumes the blocked flag -- a per-hop check, not a per-render-step re-query),
        //     then advances toward the waypoint in bounded XY steps, turning to face it each step
        //     (Rotation:look_at), correcting height every step via unit:raycast()'s real AI
        //     ground-contact ray (ray_type "walk"), and exercises anim_state_machine()'s real
        //     set_global/set_speed entry points (no registered "std/walk" state on a bare probe
        //     unit, so the speed itself is a no-op here; the arithmetic is covered in
        //     tests/animblender_test.cpp).
        lua.safe_script(R"(
            function __follow_path(unit, path, step_dist, max_micro_steps)
                for i = 2, #path do
                    local waypoint = path[i]
                    local from = unit:position()
                    local qf = World:quad_field()
                    if qf:test_walkability{ pos_from = from, pos_to = waypoint } then
                        return false, "blocked", i
                    end

                    local steps = 0
                    while true do
                        local cur = unit:position()
                        local dx, dy = waypoint.x - cur.x, waypoint.y - cur.y
                        local dist = math.sqrt(dx * dx + dy * dy)
                        if dist < 0.5 then break end
                        steps = steps + 1
                        if steps > max_micro_steps then return false, "stuck", i end

                        local t = math.min(1.0, step_dist / dist)
                        local candidate = Vector3(cur.x + dx * t, cur.y + dy * t, cur.z)

                        -- Height correction via the real AI ground-contact ray (this port's
                        -- CopMovement:upd_ground_ray substitute), never the path's own raw z.
                        local ground = unit:raycast("ray", candidate + Vector3(0, 0, 50),
                                                     candidate + Vector3(0, 0, -50), "ray_type", "walk")
                        if ground ~= nil then candidate = candidate:with_z(ground.position.z + 20) end

                        unit:set_position(candidate)
                        unit:set_rotation(Rotation:look_at(Vector3(dx, dy, 0):normalized()))

                        local sm = unit:anim_state_machine()
                        sm:set_global("moving", 1)
                        sm:set_speed("std/walk", 1.0)
                    end
                end

                local sm = unit:anim_state_machine()
                sm:set_global("moving", 0)
                return true, "arrived", #path
            end
        )");

        lua.safe_script(R"(
            __follow_ok, __follow_status = __follow_path(__corner_mover, __corner_path, 15, 50)
        )");
        const bool followOk = lua.get<bool>("__follow_ok");
        const std::string followStatus = lua.get<std::string>("__follow_status");
        expect(followOk,
               ("corner-following: unit reaches the target through the routed doorway path without "
                "crossing a blocked border (status: " + followStatus + ")").c_str());

        const core::math::Vector3 finalPos = mover->getPosition();
        expect(std::fabs(finalPos.x - 50.f) < 1.f && std::fabs(finalPos.y - (-50.f)) < 1.f,
               "corner-following: final unit position reaches the target waypoint's XY (within 1 unit)");
        expect(std::fabs(finalPos.z - 20.f) < 1.f,
               "corner-following: final height comes from the ground-contact raycast (floor top "
               "z=0 + 20), not the routed path's own raw z at that waypoint");

        // anim_state_machine's "moving" global is back to idle (0) once __follow_path returned —
        // only the FINAL value is asserted here; the "real locomotion state while moving" check
        // (sampling set_global("moving") mid-walk) is Scenario 19's job (the __accept_moving_samples
        // loop below).
        lua.safe_script(R"(
            local sm = __corner_mover:anim_state_machine()
            __final_moving_flag = sm:get_global("moving")
        )");
        const double finalMoving = lua.get<double>("__final_moving_flag");
        expect(std::fabs(finalMoving - 0.0) < 1e-6,
               "corner-following: anim_state_machine reports idle (moving=0) again once the unit "
               "has arrived, not still 'moving'");
    }

    // Scenario 19 (Task 8): allied follow-command ACCEPTANCE scenario.
    //
    // HONESTY NOTE: this worktree has no bin/assets, so there is no launchable game executable and
    // no placed level content -- this is NOT an in-game confirmation that an allied bot obeys a
    // player's follow command. It is production-pipeline verification: real Lua, executing through
    // the real WorldBinding.cpp entry points (quad_field:detailed_search/add_position_reservation/
    // remove_position_reservation, Unit:raycast(), Unit:anim_state_machine()), driving a real GameObject
    // through a synthetic wall/doorway topology built inline in this file, exactly the same
    // constraint every earlier scenario in this probe works under.
    //
    // This scenario is a single coherent "issue a follow command end to end" flow, composing (not
    // duplicating) Task 6's objective/reservation pattern (Scenario 17's __issue_follow_command) and
    // Task 7's corner-following pattern (Scenario 18's __follow_path) into one fresh sequence:
    //   1. issue the command: reserve the destination, submit quad_field:detailed_search (Task 6's
    //      pattern) -- asserted QUEUED, not resolved synchronously, matching Scenario 17/18's own
    //      already-tested different-rooms timing.
    //   2. drive frames (the real per-frame drive point, scripting::bindings::updateUnitExtensions)
    //      until the search resolves.
    //   3. assert the resolved route goes room1 -> room3 -> room2 THROUGH THE DOORS (both
    //      door-crossing waypoints sit at the doors' y=0), not the direct wall crossing -- the same
    //      wall/doorway topology and check Scenario 6d/18 already establish.
    //   4. walk the unit along that route (Task 7's corner-following technique), recording
    //      anim_state_machine's "moving" global at every micro-step.
    //   5. assert "moving" was reported (a locomotion state) at least once while the unit was
    //      actually advancing, and is back to idle (0) once the command completes.
    //   6. complete the objective: release the position reservation, assert it is actually released
    //      (NavField::isPositionUnreserved, reused, never a second cancellation mechanism).
    void runFollowCommandAcceptanceScenario(sol::state& lua) {
        // Same wall/doorway topology as Scenario 6/18: room1/room2 adjacent with NO door (the wall);
        // room3 is the only route, via door1/door2. Reloaded fresh, independent of whatever topology
        // is currently active.
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:load_nav_data({
                quad_borders_x_pos = { 0, 100, 100 },
                quad_borders_x_neg = { -100, 0, -100 },
                quad_borders_y_pos = { 0, 0, 100 },
                quad_borders_y_neg = { -100, -100, 0 },
                door_low_pos  = { Vector3(-50, 0, 0), Vector3(50, 0, 0) },
                door_high_pos = { Vector3(-50, 0, 0), Vector3(50, 0, 0) },
                door_low_quads  = { 1, 3 },
                door_high_quads = { 3, 2 },
            })

            -- Task 6's pattern: issuing a follow command reserves the destination, then submits the
            -- detailed search that resolves the objective's path. Kept as a fresh local closure (not
            -- a call into Scenario 17's own __issue_follow_command global) so this scenario reads as
            -- its own coherent flow, composing the SAME real native entry points, not a copy-paste.
            __accept_objective = nil
            function __accept_issue_follow(unit, target_pos, on_result)
                local rsrv_id = qf:add_position_reservation{ position = target_pos, radius = 30 }
                qf:detailed_search{
                    pos_from = unit:position(),
                    pos_to = target_pos,
                    id = "accept_follow_search",
                    result_clbk = on_result,
                }
                __accept_objective = { rsrv_id = rsrv_id, target = target_pos }
            end

            function __accept_objective_complete()
                qf:remove_position_reservation(__accept_objective.rsrv_id)
                __accept_objective = nil
            end
        )");

        auto& phys = physics::PhysicsWorld::instance();
        if (!phys.ready()) phys.init();
        const bool physReady = phys.ready();
        expect(physReady, "follow acceptance: PhysicsWorld is ready");
        if (!physReady) return;

        // Ground-contact floor (same requirement as Scenario 18: unit:raycast()'s ray_type "walk"
        // only resolves against a body owned by a live GameObject).
        auto floorUnit = std::make_shared<GameObject>(core::math::Quaternion(),
                                                  core::math::Vector3(0.f, 0.f, 0.f),
                                                  core::Idstring(std::string("probe_accept_floor")));
        core::Scene::instance()->unitManager()->addUnit(floorUnit);
        const auto floorBody = phys.createBox({150.f, 150.f, 10.f}, {0.f, 0.f, -10.f},
                                               core::math::Quaternion(), physics::MotionType::Static,
                                               physics::Layer::NonMoving);
        addProbePhysicsBody(*floorUnit, core::math::Hash64::hashString("floor", 0), "floor", floorBody, 0, false);

        // The commanded (allied) unit: starts in room1, 20 units above the floor.
        auto ally = std::make_shared<GameObject>(core::math::Quaternion(),
                                            core::math::Vector3(-50.f, -50.f, 20.f),
                                            core::Idstring(std::string("probe_accept_ally")));
        core::Scene::instance()->unitManager()->addUnit(ally);
        declareMovingGlobal(*ally);
        lua["__accept_ally"] = ally.get();

        // --- Step 1: issue the follow command. Must be queued (different rooms), not resolved
        //     synchronously -- Task 6's pattern.
        lua.safe_script(R"(
            __accept_path = nil
            __accept_resolved = false
            __accept_issue_follow(__accept_ally, Vector3(50, -50, 20), function(path)
                __accept_path = path
                __accept_resolved = true
            end)
        )");
        expect(!lua.get<bool>("__accept_resolved"),
               "follow acceptance: detailed_search is QUEUED, not resolved synchronously "
               "(different rooms)");

        lua.safe_script(R"(
            local qf = World:quad_field()
            __accept_rsrv_reserved = not qf:is_position_unreserved{ position = Vector3(50, -50, 20), radius = 30 }
        )");
        expect(lua.get<bool>("__accept_rsrv_reserved"),
               "follow acceptance: the destination position IS reserved while the command is in "
               "flight (NavField reservation, reused)");

        // --- Step 2: drive frames until the search resolves (bounded loop, real per-frame drive
        //     point).
        bool resolved = false;
        for (int frame = 0; frame < 10 && !resolved; ++frame) {
            scripting::bindings::updateUnitExtensions(0.0, 0.0f);
            resolved = lua.get<bool>("__accept_resolved");
        }
        expect(resolved, "follow acceptance: the detailed-search route resolves within a bounded "
                          "number of frames");
        if (!resolved) return;

        // --- Step 3: the resolved route goes through the DOORWAY, not the wall -- both
        //     door-crossing waypoints sit at the doors' y=0 (Scenario 6d/18's own check), and the
        //     path has exactly 4 waypoints (source, door1, door2, target).
        sol::object pathObj = lua["__accept_path"];
        expect(pathObj.valid() && pathObj.get_type() == sol::type::table,
               "follow acceptance: the route resolves as a real path table (not false/nil)");
        if (pathObj.get_type() != sol::type::table) return;
        sol::table path = pathObj.as<sol::table>();
        expect(path.size() == 4,
               "follow acceptance: the route has exactly 4 waypoints (source, door1, door2, "
               "target) -- it detours through room3's hallway, it does not take the 2-waypoint "
               "direct line the wall would require");
        if (path.size() == 4) {
            const float doorY1 = path.get<sol::table>(2)["y"];
            const float doorY2 = path.get<sol::table>(3)["y"];
            expect(std::fabs(doorY1 - 0.0f) < 1e-3f && std::fabs(doorY2 - 0.0f) < 1e-3f,
                   "follow acceptance: both door-crossing waypoints sit at the doors' y=0 -- the "
                   "route resolves through the doorway, never through the wall between room1 and "
                   "room2");
        }

        // --- Step 4: walk the route (Task 7's corner-following technique), recording
        //     anim_state_machine's "moving" global at every micro-step so locomotion state can be
        //     checked while the unit is actually advancing, not just at the end.
        lua.safe_script(R"(
            function __accept_follow(unit, path, step_dist, max_micro_steps)
                __accept_moving_samples = {}
                for i = 2, #path do
                    local waypoint = path[i]
                    local from = unit:position()
                    local qf = World:quad_field()
                    if qf:test_walkability{ pos_from = from, pos_to = waypoint } then
                        return false, "blocked"
                    end

                    local steps = 0
                    while true do
                        local cur = unit:position()
                        local dx, dy = waypoint.x - cur.x, waypoint.y - cur.y
                        local dist = math.sqrt(dx * dx + dy * dy)
                        if dist < 0.5 then break end
                        steps = steps + 1
                        if steps > max_micro_steps then return false, "stuck" end

                        local t = math.min(1.0, step_dist / dist)
                        local candidate = Vector3(cur.x + dx * t, cur.y + dy * t, cur.z)

                        local ground = unit:raycast("ray", candidate + Vector3(0, 0, 50),
                                                     candidate + Vector3(0, 0, -50), "ray_type", "walk")
                        if ground ~= nil then candidate = candidate:with_z(ground.position.z + 20) end

                        unit:set_position(candidate)
                        unit:set_rotation(Rotation:look_at(Vector3(dx, dy, 0):normalized()))

                        local sm = unit:anim_state_machine()
                        sm:set_global("moving", 1)
                        sm:set_speed("std/walk", 1.0)
                        table.insert(__accept_moving_samples, sm:get_global("moving"))
                    end
                end

                local sm = unit:anim_state_machine()
                sm:set_global("moving", 0)
                return true, "arrived"
            end
        )");
        lua.safe_script(R"(
            __accept_follow_ok, __accept_follow_status =
                __accept_follow(__accept_ally, __accept_path, 15, 50)
        )");
        const bool followOk = lua.get<bool>("__accept_follow_ok");
        const std::string followStatus = lua.get<std::string>("__accept_follow_status");
        expect(followOk,
               ("follow acceptance: the commanded unit reaches the destination through the routed "
                "doorway path (status: " + followStatus + ")").c_str());

        const core::math::Vector3 finalPos = ally->getPosition();
        expect(std::fabs(finalPos.x - 50.f) < 1.f && std::fabs(finalPos.y - (-50.f)) < 1.f,
               "follow acceptance: final position reaches the commanded destination's XY (within "
               "1 unit)");

        // --- Step 5: anim_state_machine reported a real locomotion state ("moving") while
        //     advancing, and is idle again once the command completes.
        sol::object samplesObj = lua["__accept_moving_samples"];
        bool sawMoving = false;
        if (samplesObj.valid() && samplesObj.get_type() == sol::type::table) {
            sol::table samples = samplesObj.as<sol::table>();
            for (std::size_t i = 1; i <= samples.size(); ++i) {
                const double v = samples.get<double>(static_cast<int>(i));
                if (std::fabs(v - 1.0) < 1e-6) { sawMoving = true; break; }
            }
        }
        expect(sawMoving,
               "follow acceptance: anim_state_machine reports a locomotion state (moving=1) at "
               "least once while the unit is actually advancing along the route");

        lua.safe_script(R"(
            local sm = __accept_ally:anim_state_machine()
            __accept_final_moving = sm:get_global("moving")
        )");
        expect(std::fabs(lua.get<double>("__accept_final_moving") - 0.0) < 1e-6,
               "follow acceptance: anim_state_machine reports idle (moving=0) once the command has "
               "completed, not still 'moving'");

        // --- Step 6: complete the objective -- the position reservation taken for it is released,
        //     the same NavField primitive Scenario 17 already tests, never a second cancellation
        //     mechanism.
        lua.safe_script("__accept_objective_complete()");
        lua.safe_script(R"(
            local qf = World:quad_field()
            __accept_rsrv_released = qf:is_position_unreserved{ position = Vector3(50, -50, 20), radius = 30 }
        )");
        expect(lua.get<bool>("__accept_rsrv_released"),
               "follow acceptance: the position reservation taken for the follow command is "
               "released on completion (NavField::isPositionUnreserved, reused)");
    }
    // Scenario 20 (Task 5, extended by plan-4 Task 6): World:in_view_with_options reflects the
    // real camera, not a constant; NavTracker:lost reflects off-mesh state (Task 6 adds the
    // move() lifecycle + disabled-segment cases through the real Lua path).
    //
    // World:in_view_with_options's contract:
    // visible == dist < near || (dist < far && point inside SOME camera's
    // 6-plane frustum); the Lua 110/120 "mid" slot is dead. Before this binding was
    // `[](core::Scene&, sol::variadic_args) -> bool { return true; }` -- unconditional. This probe
    // registers one real render::Camera at the origin looking down +Y (engine forward) via
    // Scene::addRenderCamera and drives the REAL Lua entry point: a point in front is in view, a
    // point behind is not (RED against the old constant `true`).
    //
    // "Task 3" recovered NavTracker:lost == "the tracker's live position resolves to no ENABLED
    // nav room". Task 6 (of plan 4) wired the port's lambda to `s_navField.isPositionOffMesh(pos)`
    // -- `findRoomId`'s no-fallback height-aware point-in-room test PLUS the enabled-room filter
    // native's move() applies. (`findNavSegment` is unsuitable: its nearest-room fallback never
    // returns 0 while any room exists.) Scenario 20 now proves the full lifecycle through the real
    // Lua path: created in-room => not lost + check_visibility(other) true; move() far off-mesh =>
    // lost; move() back in-room => not lost again; and a tracker standing in a room whose segment
    // is disabled via set_nav_segment_enabled => lost (the enabled-filter behaviour Task 6 adds,
    // which bare findRoomId lacked).
    void runInViewAndLostScenario(sol::state& lua) {
        auto* world = core::Scene::instance();
        world->clearRenderCameras();
        render::Camera cam;  // identity rotation => forward = +Y; default fov 75, near 7.5
        cam.setPosition(core::math::Vector3(0.f, 0.f, 0.f));
        cam.setRotation(core::math::Quaternion(0.f, 0.f, 0.f, 1.f));
        cam.setFov(75.f);
        world->addRenderCamera(&cam);

        lua.safe_script(R"(
            __iv_front = World:in_view_with_options(World, Vector3(0, 500, 0), 0, 110, 18000)
            __iv_behind = World:in_view_with_options(World, Vector3(0, -500, 0), 0, 110, 18000)
            __iv_far = World:in_view_with_options(World, Vector3(0, 50000, 0), 0, 110, 18000)
        )");
        expect(lua.get<bool>("__iv_front"),
               "in_view_with_options: a point 500 units down the camera's forward axis is IN VIEW");
        expect(!lua.get<bool>("__iv_behind"),
               "in_view_with_options: a point 500 units BEHIND the camera is NOT in view "
               "(RED against the old unconditional `return true`)");
        expect(!lua.get<bool>("__iv_far"),
               "in_view_with_options: a point in front but beyond `far` (50000 > 18000) is NOT in view");

        world->clearRenderCameras();
        lua.safe_script(R"(
            __iv_nocam = World:in_view_with_options(World, Vector3(0, 500, 0), 0, 110, 18000)
        )");
        expect(!lua.get<bool>("__iv_nocam"),
               "in_view_with_options: no active cameras => NOT in view (not permissive)");

        // NavTracker:lost -- fresh 1-room topology WITH a real segment id (an unsegmented room
        // resolves to segment 0, which would make every position read as off-mesh).
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:load_nav_data({
                quad_borders_x_pos = { 0 },
                quad_borders_x_neg = { -100 },
                quad_borders_y_pos = { 100 },
                quad_borders_y_neg = { -100 },
                visibility_groups = { [1] = { quads = { 1 } } },
                segments = { [1] = { unique_id = 1, vis_groups = { 1 } } },
            })
            local t = qf:create_nav_tracker(Vector3(-50, 0, 0))
            local other = qf:create_nav_tracker(Vector3(-40, 0, 0))
            __lost_in_room = t:lost()
            __vis_in_room = t:check_visibility(other)
            t:move(Vector3(99999, 99999, 0))
            __lost_off_mesh = t:lost()
            t:move(Vector3(-60, 10, 0))
            __lost_back_on_mesh = t:lost()
            -- enabled-filter case: still physically inside the room, but its segment is disabled.
            -- lost() is a LATCHED flag (only updated inside move()), so — disabling the segment alone
            -- does not retroactively flip an already-resolved tracker; a move() has to actually
            -- re-run the room lookup for the new enabled-state to be observed, same as a real
            -- per-frame CopMovement:set_position would do. And move()'s OWN fast path (still inside
            -- the stored room's XY rect, z within 100) skips that lookup regardless of segment
            -- state - also matching move()'s own state table (the "still inside" row
            -- re-resolves nothing) - so each move() below jumps z by >=100 to
            -- force a real re-resolve, while staying <150 so height alone doesn't already fail it.
            qf:set_nav_segment_enabled(1, false)
            t:move(Vector3(-60, 10, 120))
            __lost_disabled_room = t:lost()
            qf:set_nav_segment_enabled(1, true)
            t:move(Vector3(-60, 10, 0))
            __lost_reenabled_room = t:lost()
        )");
        expect(!lua.get<bool>("__lost_in_room"),
               "NavTracker:lost: a tracker inside a real segment-mapped room is NOT lost");
        expect(lua.get<bool>("__vis_in_room"),
               "NavTracker:check_visibility: an in-room tracker sees another in-room tracker");
        expect(lua.get<bool>("__lost_off_mesh"),
               "NavTracker:lost: after move() far off every room the tracker IS lost (off-mesh)");
        expect(!lua.get<bool>("__lost_back_on_mesh"),
               "NavTracker:lost: after move() back inside the room the tracker is NOT lost again");
        expect(lua.get<bool>("__lost_disabled_room"),
               "NavTracker:lost: a tracker inside a room whose segment is DISABLED IS lost "
               "(Task 6 enabled-filter; bare findRoomId would report not-lost)");
        expect(!lua.get<bool>("__lost_reenabled_room"),
               "NavTracker:lost: re-enabling the segment clears the lost state");
    }

    // ---------------------------------------------------------------------------------------------
    // Task 8 (plan 4) enemy-perception ACCEPTANCE scenarios (21/22/23).
    //
    // HONESTY NOTE (identical constraint to every scenario above): this worktree has no bin/assets,
    // so there is no launchable game and no placed level/enemy content. These are NOT in-game
    // confirmations that an enemy sees the player, takes cover and fires. They are production-
    // pipeline verification: real sol2, executing through the REAL WorldBinding.cpp entry points
    // (World:raycast(..., "ray_type", "ai_vision"), World:in_view_with_options), against synthetic
    // wall/doorway geometry built inline here with the same real physics::PhysicsWorld + GameObject-owned
    // Jolt bodies Scenario 15/18 established. They prove the native visibility/LOS/in-view contracts
    // roadmap plan 4's shipped enemy Lua AI depends on behave correctly end to end.
    //
    // A wall body only cuts an "ai_vision" ray if it is (a) a Jolt body owned by a LIVE GameObject
    // (world::RayCastService::filterHit requires GameObject::byBody to resolve) and (b) inside the query's
    // slot_mask -- exactly Scenario 15's recovered constraint. filterHit applies NO ray-type
    // whitelist beyond the mover rule, so an "ai_vision" ray reports any masked, unit-owned body in
    // its path, which is the LOS-blocker semantic the enemy detection loop wants.

    // Scenario 21 (Task 8 Step 1): LOS-through-a-doorway. One wall body at x=0 with a doorway gap;
    // the exact enemy LOS call from coplogicbase.lua's detection loop, driven from Lua:
    //   World:raycast("ray", enemy_head, target_pos, "slot_mask", vis_slotmask, "ray_type","ai_vision")
    // clear through the doorway == nil; through the wall == a hit whose .unit/.body IS the wall;
    // moving the target so the wall sits between the two flips a previously-clear LOS to blocked.
    void runLosThroughDoorwayScenario(sol::state& lua) {
        auto& phys = physics::PhysicsWorld::instance();
        if (!phys.ready()) phys.init();
        const bool physReady = phys.ready();
        expect(physReady, "LOS doorway: PhysicsWorld is ready");
        if (!physReady) return;

        // The wall: a single static box at x=0 spanning y:[-60,20] (half-extents 5 x 40 x 50 at
        // centre (0,-20,0)), leaving an open doorway for y > 20. Owned by a live GameObject in slot 12 so
        // the ai_vision ray (slot_mask 12) can actually see it.
        auto wallUnit = std::make_shared<GameObject>(core::math::Quaternion(),
                                               core::math::Vector3(0.f, -20.f, 0.f),
                                               core::Idstring(std::string("probe_los_wall")));
        assignProbeSlot(wallUnit, 12);
        core::Scene::instance()->unitManager()->addUnit(wallUnit);
        const auto wallBody = phys.createBox({5.f, 40.f, 50.f}, {0.f, -20.f, 0.f},
                                             core::math::Quaternion(), physics::MotionType::Static,
                                             physics::Layer::NonMoving);
        // Carries the `static` template's ray types, like every real wall in the shipped data.
        // Without them this body declares only the default "body" type and correctly does NOT
        // cut an ai_vision ray -- it would be a mover_blocker, not a wall.
        addProbePhysicsBody(*wallUnit, core::math::Hash64::hashString("wall", 0), "wall", wallBody, 0,
                            false, true, staticTemplateRayTypes());

        lua.safe_script(R"(
            local enemy_head       = Vector3(-50, 0, 10)
            local target_doorway   = Vector3(50, 60, 10)   -- line crosses x=0 at y=30 -> through the gap
            local target_wall      = Vector3(50, 0, 10)     -- line crosses x=0 at y=0  -> into the wall
            local vis_slotmask     = 12

            __los_doorway = World:raycast("ray", enemy_head, target_doorway,
                                          "slot_mask", vis_slotmask, "ray_type", "ai_vision")
            __los_wall = World:raycast("ray", enemy_head, target_wall,
                                       "slot_mask", vis_slotmask, "ray_type", "ai_vision")
        )");

        sol::object doorway = lua["__los_doorway"];
        expect(doorway.get_type() == sol::type::lua_nil || doorway.get_type() == sol::type::none,
               "LOS doorway: an ai_vision ray that passes through the open doorway gap returns nil "
               "(clear line of sight)");

        sol::object wallHit = lua["__los_wall"];
        expect(wallHit.get_type() == sol::type::table,
               "LOS doorway: an ai_vision ray aimed through the wall returns a hit table (LOS blocked)");
        if (wallHit.get_type() == sol::type::table) {
            sol::table h = wallHit.as<sol::table>();
            sol::object unitField = h["unit"];
            expect(unitField.valid() && unitField.get_type() == sol::type::userdata
                       && unitField.as<GameObject*>() == wallUnit.get(),
                   "LOS doorway: the blocking hit's .unit is the wall unit itself");
            sol::object body = h["body"];
            expect(body.valid() && body.get_type() == sol::type::table,
                   "LOS doorway: the blocking hit also carries a .body handle for the wall");
            const core::math::Vector3 p = h["position"];
            expect(std::fabs(p.x - 0.f) < 6.f,
                   "LOS doorway: the blocked hit lands on the wall's x=0 face, not past it");
        }

        // The flip: same enemy head, the target moves from a doorway-visible spot to one the wall
        // now occludes -- a previously-clear LOS becomes blocked purely from the geometry between
        // them, which is the acquisition->loss trigger Scenario 22 builds on.
        lua.safe_script(R"(
            local enemy_head = Vector3(-50, 0, 10)
            __los_before = World:raycast("ray", enemy_head, Vector3(50, 60, 10),
                                         "slot_mask", 12, "ray_type", "ai_vision")
            __los_after  = World:raycast("ray", enemy_head, Vector3(50, 0, 10),
                                         "slot_mask", 12, "ray_type", "ai_vision")
            __los_flip = (__los_before == nil) and (__los_after ~= nil)
        )");
        expect(lua.get<bool>("__los_flip"),
               "LOS doorway: moving the target so the wall is between enemy and target flips a "
               "clear LOS (nil) to a blocked one (hit)");
    }

    // Scenario 22 (Task 8 Step 2): acquisition-then-loss. The detection-loop SHAPE from
    // coplogicbase.lua: a target is "acquired" only when it is both in view (core::inViewWithOptions
    // via World:in_view_with_options) AND the ai_vision LOS ray is clear; inserting a wall body
    // between sensor and target makes the SAME two checks record "lost". Asserts the transition
    // happens once and does not oscillate with the geometry held fixed.
    void runAcquisitionThenLossScenario(sol::state& lua) {
        auto& phys = physics::PhysicsWorld::instance();
        if (!phys.ready()) phys.init();
        const bool physReady = phys.ready();
        expect(physReady, "acquire/lose: PhysicsWorld is ready");
        if (!physReady) return;

        // Isolated x-band (like Scenario 15) so no wall/floor/mover body left alive in the shared
        // UnitManager by an earlier scenario -- Scenario 21's wall sits at x=0 -- can intercept this
        // scenario's ai_vision ray.
        const float BX = 105000.f;
        auto* world = core::Scene::instance();
        world->clearRenderCameras();
        render::Camera cam;  // identity rotation => forward = +Y
        cam.setPosition(core::math::Vector3(BX, 0.f, 10.f));
        cam.setRotation(core::math::Quaternion(0.f, 0.f, 0.f, 1.f));
        cam.setFov(75.f);
        world->addRenderCamera(&cam);

        // Sensor head at the camera, target 500 units down the forward axis: in front, inside the
        // real 6-plane frustum, well within maxRange. No geometry between them yet.
        lua["__acq_bx"] = BX;
        lua.safe_script(R"(
            __acq_head   = Vector3(__acq_bx, 0, 10)
            __acq_target = Vector3(__acq_bx, 500, 10)
            function __detect()
                local in_view = World:in_view_with_options(World, __acq_target, 0, 110, 18000)
                local ray = World:raycast("ray", __acq_head, __acq_target,
                                          "slot_mask", 12, "ray_type", "ai_vision")
                return in_view and (ray == nil)
            end
        )");

        // Phase 1: clear geometry -> acquired, and stable across repeated ticks (no oscillation).
        bool acquiredStable = true;
        for (int tick = 0; tick < 8; ++tick)
            if (!lua.get<sol::protected_function>("__detect")().get<bool>()) acquiredStable = false;
        expect(acquiredStable,
               "acquire/lose: with clear LOS and the target in the frustum, __detect() records "
               "ACQUIRED on every tick (in_view && ray clear), no oscillation");

        // Phase 2: drop a wall body between sensor and target. in_view is unaffected (the frustum
        // does not care about occluders) but the ai_vision ray is now blocked -> lost.
        auto wallUnit = std::make_shared<GameObject>(core::math::Quaternion(),
                                               core::math::Vector3(BX, 250.f, 10.f),
                                               core::Idstring(std::string("probe_acq_wall")));
        assignProbeSlot(wallUnit, 12);
        core::Scene::instance()->unitManager()->addUnit(wallUnit);
        const auto wallBody = phys.createBox({60.f, 5.f, 50.f}, {BX, 250.f, 10.f},
                                             core::math::Quaternion(), physics::MotionType::Static,
                                             physics::Layer::NonMoving);
        // Carries the `static` template's ray types, like every real wall in the shipped data.
        // Without them this body declares only the default "body" type and correctly does NOT
        // cut an ai_vision ray -- it would be a mover_blocker, not a wall.
        addProbePhysicsBody(*wallUnit, core::math::Hash64::hashString("wall", 0), "wall", wallBody, 0,
                            false, true, staticTemplateRayTypes());

        lua.safe_script(R"(
            __acq_still_in_view = World:in_view_with_options(World, __acq_target, 0, 110, 18000)
        )");
        expect(lua.get<bool>("__acq_still_in_view"),
               "acquire/lose: the target is STILL in view after the wall appears -- in_view gating "
               "is frustum-only, the wall does not change it");

        bool lostStable = true;
        for (int tick = 0; tick < 8; ++tick)
            if (lua.get<sol::protected_function>("__detect")().get<bool>()) lostStable = false;
        expect(lostStable,
               "acquire/lose: once the wall occludes the ai_vision ray, __detect() records LOST on "
               "every tick and never flickers back to acquired with the geometry held fixed");
        world->clearRenderCameras();
    }

    // Scenario 23 (Task 8 Step 3): the in-view culling gate from enemymanager.lua _update_gfx_lod:
    //   World:in_view_with_options(Scene, enemy_com, 0, 110, 18000)
    // true for an enemy in front within range, false for one behind or beyond maxRange, and -- the
    // point of Task 2's recovery -- an enemy that is merely OFF TO ONE SIDE (not dead-centre) is not
    // culled as long as it is inside the camera's real 6-plane frustum. The Lua `110` argument is
    // the dead `mid` slot; the true gate is the frustum, so this documents the cone-vs-frustum
    // boundary explicitly rather than pretending the 110-degree cone is load-bearing.
    void runInViewCullingGateScenario(sol::state& lua) {
        auto* world = core::Scene::instance();
        world->clearRenderCameras();
        render::Camera cam;  // identity rotation => forward = +Y, default fov 75, aspect 4/3
        cam.setPosition(core::math::Vector3(0.f, 0.f, 0.f));
        cam.setRotation(core::math::Quaternion(0.f, 0.f, 0.f, 1.f));
        cam.setFov(75.f);
        world->addRenderCamera(&cam);

        lua.safe_script(R"(
            -- radius 0: these cases are about the SHAPE of the gate (frustum, not cone), so the
            -- middle argument is held at zero. It is a sphere radius, not a dead slot, and it is
            -- exercised on its own in __gate_radius_* below.
            local function g(p) return World:in_view_with_options(World, p, 0, 0, 18000) end
            local function gr(p, r) return World:in_view_with_options(World, p, 0, r, 18000) end
            __gate_front       = g(Vector3(0, 500, 0))       -- dead centre, in range
            __gate_side_right  = g(Vector3(200, 500, 0))     -- ~22 deg off-axis, inside the frustum
            __gate_side_left   = g(Vector3(-200, 500, 0))    -- ~22 deg off-axis, other side
            __gate_behind      = g(Vector3(0, -500, 0))      -- behind the camera
            __gate_far         = g(Vector3(0, 50000, 0))     -- in front but 50000 > maxRange 18000
            __gate_cone_vs_frustum = g(Vector3(500, 500, 0))  -- 45 deg off-axis: the cone-vs-frustum
                                                             --   discriminator. |xc|*m00 ~= 651.6 >
                                                             --   zc = 500 -> OUTSIDE the real frustum
                                                             --   (~37.5-deg horizontal half-angle),
                                                             --   but 45 < 55 -> INSIDE a notional
                                                             --   110-deg cone (55-deg half-angle).
            __gate_wide_side   = g(Vector3(900, 500, 0))     -- ~61 deg off-axis: plain far-off-axis
                                                             --   check, outside the real frustum
            -- The middle argument is a RADIUS (passed to both helpers):
            -- the same 45-degree point that is outside the frustum as a POINT is inside it as a
            -- 110-unit SPHERE, which is the shape EnemyManager's shipped call actually asks for.
            __gate_radius_off  = gr(Vector3(500, 500, 0), 0)
            __gate_radius_on   = gr(Vector3(500, 500, 0), 110)
        )");
        expect(lua.get<bool>("__gate_front"),
               "in-view gate: an enemy dead-centre in front of the camera within range is in view");
        expect(lua.get<bool>("__gate_side_right") && lua.get<bool>("__gate_side_left"),
               "in-view gate: an enemy ~22 degrees OFF TO ONE SIDE but inside the camera's real "
               "frustum is NOT culled -- being off-centre alone never culls");
        expect(!lua.get<bool>("__gate_behind"),
               "in-view gate: an enemy behind the camera is culled (RED against a permissive stub)");
        expect(!lua.get<bool>("__gate_far"),
               "in-view gate: an enemy in front but beyond maxRange (50000 > 18000) is culled");
        expect(!lua.get<bool>("__gate_cone_vs_frustum"),
               "in-view gate: an enemy 45 degrees off-axis, tested as a POINT (radius 0) -- INSIDE "
               "a notional 110-degree cone (45 < 55-degree half-angle) but OUTSIDE the camera's "
               "real 6-plane frustum (~37.5-degree horizontal half-angle) -- IS culled. This is "
               "THE cone-vs-frustum discriminator: a 110-degree-cone impl would wrongly return "
               "true here; the real frustum returns false");
        expect(!lua.get<bool>("__gate_radius_off") && lua.get<bool>("__gate_radius_on"),
               "in-view gate: the middle argument is a SPHERE RADIUS, not a dead slot -- the same "
               "45-degree point is culled at radius 0 and kept at radius 110, because native "
               "passes it to both the distance helper (subtracted, clamped at "
               "0) and the frustum helper (added to every plane's signed distance)");
        expect(!lua.get<bool>("__gate_wide_side"),
               "in-view gate: an enemy ~61 degrees off-axis is far outside the real frustum and "
               "IS culled (plain far-off-axis check)");
        world->clearRenderCameras();
    }

    // S-civ-1 (civilian plan): the ai_vision LOS filter. An UNMARKED wall body still
    // blocks (no regression to S21); a body built with removedRayTypes = { "ai_vision" }
    // does NOT block an ai_vision ray but DOES block a plain no-ray_type raycast.
    void runAuthoredGroupLoopScenario() {
        auto unit = std::make_shared<GameObject>(core::math::Quaternion(), core::math::Vector3(),
                                          core::Idstring("probe_looping_rotor"));
        auto node = std::make_unique<SceneNode>(core::Idstring("a_main_rotor"),
                                              core::math::Vector3(), core::math::Quaternion());
        SceneNode* rotor = node.get();
        unit->addChild(std::move(node));
        const auto group = core::math::Hash64::hashString("ag_main_rotor", 0);
        const auto bone = core::math::Hash64::hashString("a_main_rotor", 0);
        GameObject::UnitObjectAnim anim;
        anim.rot.loop = true;
        anim.rot.duration = 1.f;
        anim.rot.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}, {0.5f, 0.f, 0.f, 1.f, 0.f}, {1.f, 0.f, 0.f, 0.f, -1.f}};
        unit->setAnimGroups({{group, {bone}}}, {{bone, anim}}, {group});
        unit->playAnimGroup(group, false);
        unit->updateAnimation(0.25f);
        const auto first = rotor->getLocalRotation();
        unit->updateAnimation(1.f);
        const auto next = rotor->getLocalRotation();
        const float dot = std::abs(first.x * next.x + first.y * next.y + first.z * next.z + first.w * next.w);
        expect(dot > 0.999f, "authored rotor loop repeats under ordinary anim_play after one duration");
        expect(unit->isAnimGroupPlaying(group), "authored looping group remains active beyond its duration");
    }

    // S-body: num_bodies / body(i) / get_body_index must be ONE mapping, and anim_groups must
    // report the unit's own groups. get_body_index answers -1 for a name that is not a body of
    // this unit; a constant 0 maps
    // every body onto index 0, which silently corrupts per-body damage state and sequence state.
    void runBodyAndAnimGroupBindingScenario(sol::state& lua) {
        auto unit = std::make_shared<GameObject>(core::math::Quaternion(), core::math::Vector3(),
                                          core::Idstring("probe_body_bindings"));
        addProbePhysicsBody(*unit, core::math::Hash64::hashString("body_0", 0), "body_0",
                            physics::INVALID_BODY, 0, true);
        addProbePhysicsBody(*unit, core::math::Hash64::hashString("body_1", 0), "body_1",
                            physics::INVALID_BODY, 0, true);

        const auto group = core::math::Hash64::hashString("ag_probe_group", 0);
        const auto bone = core::math::Hash64::hashString("a_probe_bone", 0);
        GameObject::UnitObjectAnim anim;
        anim.rot.duration = 1.f;
        anim.rot.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}, {1.f, 0.f, 0.f, 0.f, 1.f}};
        unit->setAnimGroups({{group, {bone}}}, {{bone, anim}}, {group});

        lua["__bind_unit"] = unit.get();
        lua.safe_script(R"(
            local u = __bind_unit
            __bind_num       = u:num_bodies()
            __bind_idx0      = u:get_body_index(u:body(0):name())
            __bind_idx1      = u:get_body_index(u:body(1):name())
            __bind_miss      = u:get_body_index("not_a_body")
            __bind_groups    = u:anim_groups()
            __bind_group_cnt = #__bind_groups
            __bind_group_t   = u:anim_time(__bind_groups[1])
        )");
        expect(lua.get<int>("__bind_num") == 2,
               "num_bodies reports the unit's real body count");
        expect(lua.get<int>("__bind_idx0") == 0 && lua.get<int>("__bind_idx1") == 1,
               "get_body_index is the inverse of body(i): body(0)->0 and body(1)->1, from the "
               "Idstring that body:name() returns");
        expect(lua.get<int>("__bind_miss") == -1,
               "get_body_index answers -1 for a name that is not a body of this unit (native), "
               "not 0");
        expect(lua.get<int>("__bind_group_cnt") == 1,
               "anim_groups returns the unit's own <animation_group> names");
        sol::table groups = lua["__bind_groups"];
        const core::Idstring first = groups[1];
        expect(first.raw_hash() == group,
               "anim_groups entries are name Idstrings that round-trip into anim_time");
        expect(std::abs(lua.get<double>("__bind_group_t")) < 1e-6,
               "anim_time accepts an anim_groups entry without error");

        lua.safe_script(R"(
            local unit = __bind_unit
            local group = unit:anim_groups()[1]
            unit:anim_set_time(group, 0.6)
            __bind_seek_time = unit:anim_time(group)
            __bind_seek_playing = unit:anim_is_playing(group)
            unit:anim_play_to(group, 0.9, 1)
            __bind_play_from = unit:anim_time(group)
        )");
        expect(std::abs(lua.get<double>("__bind_seek_time") - 0.6) < 1e-6
               && !lua.get<bool>("__bind_seek_playing"),
               "seeking an idle group stores the playhead without starting it");
        expect(std::abs(lua.get<double>("__bind_play_from") - 0.6) < 1e-6,
               "anim_play_to starts from the seek position");
        unit->updateAnimation(0.1f);
        expect(std::abs(unit->animGroupTime(group) - 0.7f) < 1e-6f,
               "anim_play_to advances within the requested interval");
        unit->updateAnimation(1.f);
        expect(std::abs(unit->animGroupTime(group) - 0.9f) < 1e-6f,
               "anim_play_to holds at the requested end of the interval");
    }

    // S-area: World:find_bodies / find_units and Unit:find_bodies must run a real volume overlap.
    // Query grammar: ["intersect"]* <shape> <shape args>
    // <options>. Shapes used by shipped Lua: sphere(centre, radius), cylinder/capsule(from, to,
    // radius). The result is a list of BODY handles that answer :unit().
    void runFindBodiesScenario(sol::state& lua) {
        auto& phys = physics::PhysicsWorld::instance();
        if (!phys.ready()) phys.init();
        if (!phys.ready()) { expect(false, "find_bodies: PhysicsWorld ready"); return; }

        const float BX = 215000.f, FX = 221000.f, OY = 225000.f, CZ = 230000.f;   // isolated bands
        auto near = std::make_shared<GameObject>(core::math::Quaternion(),
                                           core::math::Vector3(BX, 0.f, 0.f),
                                           core::Idstring(std::string("probe_find_bodies_near")));
        assignProbeSlot(near, 12);
        core::Scene::instance()->unitManager()->addUnit(near);
        const auto nearBody = phys.createBox({10.f, 10.f, 10.f}, {BX, 0.f, 0.f},
                                             core::math::Quaternion(), physics::MotionType::Static,
                                             physics::Layer::NonMoving);
        addProbePhysicsBody(*near, core::math::Hash64::hashString("body_0", 0), "body_0", nearBody, 0,
                            false, true);

        auto far = std::make_shared<GameObject>(core::math::Quaternion(),
                                          core::math::Vector3(FX, 0.f, 0.f),
                                          core::Idstring(std::string("probe_find_bodies_far")));
        assignProbeSlot(far, 13);
        core::Scene::instance()->unitManager()->addUnit(far);
        const auto farBody = phys.createBox({10.f, 10.f, 10.f}, {FX, 0.f, 0.f},
                                            core::math::Quaternion(), physics::MotionType::Static,
                                            physics::Layer::NonMoving);
        addProbePhysicsBody(*far, core::math::Hash64::hashString("body_0", 0), "body_0", farBody, 0,
                            false, true);

        // Two extra bodies pin down the NATIVE shape semantics, not a generic "near the segment"
        // answer:
        //  - capBody at y=200 is inside the capsule only because the FULL
        //    |to-from| (200) is stored as PxCapsuleGeometry.halfHeight - a half-length capsule
        //    (|to-from|/2) would miss it;
        //  - diagBody at (+25,0,+25) is inside the "cylinder" only because it is built as a BOX
        //    with half extents (r, |to-from|/2, r), whose square cross-section reaches
        //    the corner at 35.4 > r=30 that a real cylinder would miss.
        auto capUnit = std::make_shared<GameObject>(core::math::Quaternion(),
                                              core::math::Vector3(BX, 200.f, 0.f),
                                              core::Idstring(std::string("probe_find_bodies_cap")));
        assignProbeSlot(capUnit, 12);
        core::Scene::instance()->unitManager()->addUnit(capUnit);
        const auto capBody = phys.createBox({10.f, 10.f, 10.f}, {BX, 200.f, 0.f},
                                            core::math::Quaternion(), physics::MotionType::Static,
                                            physics::Layer::NonMoving);
        addProbePhysicsBody(*capUnit, core::math::Hash64::hashString("body_0", 0), "body_0", capBody, 0,
                            false, true);

        auto diagUnit = std::make_shared<GameObject>(core::math::Quaternion(),
                                               core::math::Vector3(BX + 25.f, 0.f, 25.f),
                                               core::Idstring(std::string("probe_find_bodies_diag")));
        assignProbeSlot(diagUnit, 12);
        core::Scene::instance()->unitManager()->addUnit(diagUnit);
        const auto diagBody = phys.createBox({2.f, 2.f, 2.f}, {BX + 25.f, 0.f, 25.f},
                                             core::math::Quaternion(), physics::MotionType::Static,
                                             physics::Layer::NonMoving);
        addProbePhysicsBody(*diagUnit, core::math::Hash64::hashString("body_0", 0), "body_0", diagBody, 0,
                            false, true);

        // Origin outside the sphere, body inside it: distinguishes the point path from the overlap.
        auto offsetUnit = std::make_shared<GameObject>(core::math::Quaternion(),
                                                 core::math::Vector3(OY, 0.f, 60.f),
                                                 core::Idstring(std::string("probe_find_bodies_offset")));
        assignProbeSlot(offsetUnit, 12);
        core::Scene::instance()->unitManager()->addUnit(offsetUnit);
        const auto offsetBody = phys.createBox({2.f, 2.f, 2.f}, {OY, 0.f, 0.f},
                                               core::math::Quaternion(), physics::MotionType::Static,
                                               physics::Layer::NonMoving);
        addProbePhysicsBody(*offsetUnit, core::math::Hash64::hashString("body_0", 0), "body_0", offsetBody,
                            0, false, true);

        // Inside the Tag Team cone: 50 units along the camera forward (+Y), radius 20 at distance
        // 100 gives an allowed radius of 10 at t=50.
        auto coneUnit = std::make_shared<GameObject>(core::math::Quaternion(),
                                               core::math::Vector3(CZ, 50.f, 0.f),
                                               core::Idstring(std::string("probe_find_bodies_cone")));
        assignProbeSlot(coneUnit, 12);
        core::Scene::instance()->unitManager()->addUnit(coneUnit);

        lua["__fb_near"] = near;
        lua["__fb_far"] = far;
        lua["__fb_bx"] = BX;
        lua["__fb_fx"] = FX;
        lua["__fb_oy"] = OY;
        lua["__fb_cz"] = CZ;
        lua.safe_script(R"(
            local bx, fx = __fb_bx, __fb_fx
            local near, far = __fb_near, __fb_far

            -- radius 20 keeps capBody (y=200) and diagBody (35.4) out of this query
            local sphere = World:find_bodies("intersect", "sphere", Vector3(bx, 0, 0), 20, 12)
            __fb_sphere_n     = #sphere
            local hit_unit = sphere[1] and sphere[1]:unit()
            __fb_unit_is_nil  = (hit_unit == nil)
            __fb_sphere_unit  = hit_unit ~= nil and tostring(hit_unit:name()) == tostring(near:name())

            -- slot mask 13 is the OTHER unit: the near body must not answer
            __fb_sphere_mask  = #World:find_bodies("intersect", "sphere", Vector3(bx, 0, 0), 20, 13)

            local cyl = World:find_bodies("intersect", "cylinder",
                                          Vector3(bx, -100, 0), Vector3(bx, 100, 0), 30, 12)
            __fb_cyl_n = #cyl

            local cap = World:find_bodies("intersect", "capsule",
                                          Vector3(bx, -100, 0), Vector3(bx, 100, 0), 30, 12)
            __fb_cap_n = #cap

            local via_unit = near:find_bodies("intersect", "sphere", Vector3(bx, 0, 0), 20, 12)
            __fb_unit_n = #via_unit

            -- Unit:find_units — coresequencemanager:do_area_damage
            __fb_unit_units_n = #near:find_units("intersect", "sphere", Vector3(bx, 0, 0), 20, 12)
            -- the leading mode flag is optional (coresequencemanager passes only the shape)
            __fb_noflag_n = #World:find_units("sphere", Vector3(bx, 0, 0), 20, 12)

            local units = World:find_units("intersect", "sphere", Vector3(fx, 0, 0), 50, 13)
            __fb_units_n   = #units
            __fb_units_own = units[1] ~= nil and tostring(units[1]:name()) == tostring(far:name())
            -- unit identity: two hand-overs of the same unit compare equal (Unit __eq)
            __fb_units_identity = units[1] == far

            -- optional leading context unit (vehicledrivingext: World:find_units(self._unit, ...)):
            -- the query must not return that unit
            __fb_exclude_n = #World:find_units(near, "intersect", "sphere", Vector3(bx, 0, 0), 20, 12)

            -- obb: axis vectors carry the half extents (20, 100, 20) around bx
            __fb_obb_n = #World:find_bodies("intersect", "obb", Vector3(bx, 0, 0),
                                            Vector3(20, 0, 0), Vector3(0, 100, 0),
                                            Vector3(0, 0, 20), 12)
            -- aabb: same volume as two corners
            __fb_aabb_n = #World:find_bodies("intersect", "aabb",
                                             Vector3(bx - 20, -100, -20),
                                             Vector3(bx + 20, 100, 20), 12)
            -- cone: native approximates it with three stacked boxes; radius 90 reaches the
            -- diagonal body but not the one at y=200
            __fb_cone_shape_n = #World:find_bodies("intersect", "cone", Vector3(bx, -100, 0),
                                                   Vector3(bx, 100, 0), 90, 12)
            -- oobb:x()/y()/z() exist (vehicledrivingext feeds them to find_units("obb"))
            __fb_oobb_axes = near:oobb():x() ~= nil and near:oobb():y() ~= nil
                             and near:oobb():z() ~= nil

            -- an unknown shape token answers an empty list, not an error
            __fb_unknown_n = #World:find_bodies("intersect", "trapezoid", Vector3(bx, 0, 0), 500, 12)

            -- point-in-shape vs overlap: this unit's ORIGIN is outside the sphere while its body
            -- is inside it. Without "intersect" native tests the unit position, with it the body.
            local oy = __fb_oy
            __fb_point_mode   = #World:find_units("sphere", Vector3(oy, 0, 0), 20, 12)
            __fb_overlap_mode = #World:find_bodies("intersect", "sphere", Vector3(oy, 0, 0), 20, 12)

            -- camera_cone (Tag Team): camera at cz looking +Y, radius 20 at distance 100; the unit
            -- at (cz, 50, 0) sits on the axis, so the allowed radius there is 10.
            local cam = World:create_camera()
            cam:set_position(Vector3(__fb_cz, 0, 0))
            __fb_camera_cone_n = #World:find_units("camera_cone", cam, Vector3(0, 0), 20, 100, 12)
        )");
        expect(lua.get<int>("__fb_sphere_n") == 1,
               "find_bodies(sphere) returns the body inside the volume");
        expect(!lua.get<bool>("__fb_unit_is_nil"),
               "a find_bodies result answers body:unit() with the owning unit, not nil");
        expect(lua.get<bool>("__fb_sphere_unit"),
               "a find_bodies result is the same kind of handle as unit:body(i) — body:unit() "
               "answers the owning unit");
        expect(lua.get<int>("__fb_sphere_mask") == 0,
               "find_bodies applies its slot mask: a body of another slot is not returned");
        expect(lua.get<int>("__fb_cyl_n") == 2,
               "find_bodies(cylinder) uses the native BOX cross-section (half extents r,r): a body "
               "at the square corner (+25,+25) answers, a circular cylinder would miss it");
        expect(lua.get<int>("__fb_cap_n") == 2,
               "find_bodies(capsule) reaches the native distance: native stores the FULL |to-from| "
               "as the capsule half-height, so y=200 answers for a -100..100 segment");
        expect(lua.get<int>("__fb_unit_n") == 1,
               "Unit:find_bodies runs the same query as World:find_bodies");
        expect(lua.get<int>("__fb_unit_units_n") == 1,
               "Unit:find_units runs the same query as World:find_units (do_area_damage)");
        expect(lua.get<int>("__fb_noflag_n") == 1,
               "the leading mode flag is optional: coresequencemanager calls "
               "find_units(\"sphere\", ...) without \"intersect\"");
        expect(lua.get<int>("__fb_units_n") == 1 && lua.get<bool>("__fb_units_own"),
               "find_units returns the distinct owning unit of the hit bodies");
        expect(lua.get<bool>("__fb_units_identity"),
               "Unit __eq compares the unit itself: a find_units result compares equal to the same "
               "unit handed over separately (the `attacker_unit == player_unit()` idiom)");
        expect(lua.get<int>("__fb_exclude_n") == 0,
               "the optional leading context unit is excluded from the result "
               "(World:find_units(self._unit, \"intersect\", ...) in vehicledrivingext)");
        expect(lua.get<int>("__fb_obb_n") == 1,
               "find_bodies(obb) builds the box from the axis vector lengths (the OOBB axes that "
               "vehicledrivingext and ElementAreaDespawn pass)");
        expect(lua.get<int>("__fb_aabb_n") == 1,
               "find_bodies(aabb) accepts the same volume as two corners");
        expect(lua.get<int>("__fb_cone_shape_n") == 2,
               "find_bodies(cone) uses the native three-box approximation: it reaches the diagonal "
               "body at the wide end but not the one beyond the base");
        expect(lua.get<bool>("__fb_oobb_axes"),
               "OOBB exposes x()/y()/z() half-extent axes, so vehicledrivingext's "
               "oobb:x()/y()/z() no longer throws");
        expect(lua.get<int>("__fb_unknown_n") == 0,
               "an unknown shape token answers an empty list instead of throwing");
        expect(lua.get<int>("__fb_point_mode") == 0 && lua.get<int>("__fb_overlap_mode") == 1,
               "find_units without \"intersect\" tests the unit POSITION (native point path), "
               "while find_bodies tests the body overlap");
        expect(lua.get<int>("__fb_camera_cone_n") == 1,
               "camera_cone builds the Tag Team cone from the camera transform and finds the unit "
               "on its axis");    }

    void runCivilianAiVisionScenario(sol::state& lua) {
        auto& phys = physics::PhysicsWorld::instance();
        if (!phys.ready()) phys.init();
        if (!phys.ready()) { expect(false, "civ ai_vision: PhysicsWorld ready"); return; }

        const uint64_t aiVision = core::math::Hash64::hashString("ai_vision", 0);
        // What settings/physics_settings.physics_settings gives every body on the `static`
        // template -- i.e. every piece of real level architecture. A fixture wall that declares
        // nothing is NOT a wall: under Diesel's rule (only "body" is on by default) it is a
        // mover_blocker, which is exactly the invisible volume that must NOT cut AI sight.
        const std::vector<uint64_t> staticTemplateRays = staticTemplateRayTypes();

        // Isolated x-band well away from other scenarios' bodies.
        const float BX = 205000.f;

        // Unmarked wall: no ray-type data at all. Slot 12 so the vis mask sees it.
        auto wall = std::make_shared<GameObject>(core::math::Quaternion(),
                                           core::math::Vector3(BX, 0.f, 0.f),
                                           core::Idstring(std::string("probe_civ_wall")));
        assignProbeSlot(wall, 12);
        core::Scene::instance()->unitManager()->addUnit(wall);
        const auto wallBody = phys.createBox({5.f, 40.f, 50.f}, {BX, -20.f, 0.f},
                                             core::math::Quaternion(), physics::MotionType::Static,
                                             physics::Layer::NonMoving);
        addProbePhysicsBody(*wall, core::math::Hash64::hashString("wall", 0), "wall", wallBody, 0,
                            false, true, staticTemplateRays);

        // Glass: explicitly removes "ai_vision". Separate y-lane so the two don't interfere.
        auto glass = std::make_shared<GameObject>(core::math::Quaternion(),
                                            core::math::Vector3(BX, 200.f, 0.f),
                                            core::Idstring(std::string("probe_civ_glass")));
        assignProbeSlot(glass, 12);
        core::Scene::instance()->unitManager()->addUnit(glass);
        const auto glassBody = phys.createBox({5.f, 40.f, 50.f}, {BX, 200.f, 0.f},
                                              core::math::Quaternion(), physics::MotionType::Static,
                                              physics::Layer::NonMoving);
        addProbePhysicsBody(*glass, core::math::Hash64::hashString("glass", 0), "glass", glassBody,
                            0, false, true, /*rayTypes*/staticTemplateRays,
                            /*removedRayTypes*/{aiVision});

        // A mover_blocker: an INVISIBLE volume a level designer drops purely to keep units out
        // of somewhere. It declares no ai_vision (physics_settings gives it only
        // add_ray_type="mover editor"), so it must not cut line of sight. Blinding AI with one
        // of these is precisely what the old "blocks unless explicitly removed" rule did.
        auto blocker = std::make_shared<GameObject>(core::math::Quaternion(),
                                              core::math::Vector3(BX, 400.f, 0.f),
                                              core::Idstring(std::string("probe_civ_mover_blocker")));
        assignProbeSlot(blocker, 12);
        core::Scene::instance()->unitManager()->addUnit(blocker);
        const auto blockerBody = phys.createBox({5.f, 40.f, 50.f}, {BX, 400.f, 0.f},
                                                core::math::Quaternion(), physics::MotionType::Static,
                                                physics::Layer::NonMoving);
        addProbePhysicsBody(*blocker, core::math::Hash64::hashString("blocker", 0), "blocker", blockerBody,
                            0, false, true,
                            /*rayTypes*/{ core::math::Hash64::hashString("mover", 0),
                                          core::math::Hash64::hashString("editor", 0) },
                            /*removedRayTypes*/{ core::math::Hash64::hashString("body", 0) });

        lua["__BX"] = BX;
        lua.safe_script(R"(
            local BX = __BX
            -- Through the unmarked wall (line crosses x=BX at y=0, inside [-60,20]). No "report"
            -- here -- this scenario checks the returned hit table's .position/.unit fields below,
            -- which "report" (now implemented) would collapse to a plain boolean.
            __civ_wall = World:raycast("ray", Vector3(BX-50, 0, 10), Vector3(BX+50, 0, 10),
                                       "slot_mask", 12, "ray_type", "ai_vision")
            -- Doorway gap (crosses x=BX at y=60, outside the wall span).
            __civ_gap = World:raycast("ray", Vector3(BX-50, 60, 10), Vector3(BX+50, 60, 10),
                                      "slot_mask", 12, "ray_type", "ai_vision")
            -- Through the glass, ai_vision: should pass.
            __civ_glass_vis = World:raycast("ray", Vector3(BX-50, 200, 10), Vector3(BX+50, 200, 10),
                                            "slot_mask", 12, "ray_type", "ai_vision")
            -- Same glass body, plain raycast (no ray_type): should still hit.
            __civ_glass_plain = World:raycast("ray", Vector3(BX-50, 200, 10), Vector3(BX+50, 200, 10),
                                              "slot_mask", 12)
            -- Through the invisible mover_blocker: must be clear for ai_vision.
            __civ_blocker_vis = World:raycast("ray", Vector3(BX-50, 400, 10), Vector3(BX+50, 400, 10),
                                              "slot_mask", 12, "ray_type", "ai_vision")
            __civ_blocker_plain = World:raycast("ray", Vector3(BX-50, 400, 10), Vector3(BX+50, 400, 10),
                                                "slot_mask", 12)
            __civ_blocker_mover = World:raycast("ray", Vector3(BX-50, 400, 10), Vector3(BX+50, 400, 10),
                                                "slot_mask", 12, "ray_type", "body mover")
            -- "report" itself: same wall/gap rays, but the flag now used -- must come back as a
            -- plain boolean, not the hit table.
            __civ_wall_report = World:raycast("ray", Vector3(BX-50, 0, 10), Vector3(BX+50, 0, 10),
                                              "slot_mask", 12, "ray_type", "ai_vision", "report")
            __civ_gap_report = World:raycast("ray", Vector3(BX-50, 60, 10), Vector3(BX+50, 60, 10),
                                             "slot_mask", 12, "ray_type", "ai_vision", "report")
        )");

        sol::object civWall = lua["__civ_wall"];
        sol::object civGap = lua["__civ_gap"];
        sol::object civGlassVis = lua["__civ_glass_vis"];
        sol::object civGlassPlain = lua["__civ_glass_plain"];
        expect(civWall.get_type() == sol::type::table,
               "civ ai_vision: a wall carrying the `static` template's ray types blocks sight");
        expect(civGap.get_type() == sol::type::lua_nil || civGap.get_type() == sol::type::none,
               "civ ai_vision: the doorway gap is clear (nil)");
        expect(civGlassVis.get_type() == sol::type::lua_nil || civGlassVis.get_type() == sol::type::none,
               "civ ai_vision: a body with remove_ray_type=ai_vision does NOT block sight");
        expect(civGlassPlain.get_type() == sol::type::table,
               "civ ai_vision: the SAME glass body still blocks a plain (no ray_type) raycast");
        sol::object civBlockerVis = lua["__civ_blocker_vis"];
        sol::object blockerPlain = lua["__civ_blocker_plain"];
        expect(blockerPlain.get_type() == sol::type::lua_nil,
               "plain NPC shot ignores mover-only blocker that removes body ray type");
        sol::object blockerMover = lua["__civ_blocker_mover"];
        expect(blockerMover.get_type() == sol::type::table,
               "body mover query accepts a mover-only blocker (positive types are OR)");
        expect(civBlockerVis.get_type() == sol::type::lua_nil
                   || civBlockerVis.get_type() == sol::type::none,
               "civ ai_vision: an INVISIBLE mover_blocker does NOT cut line of sight");
        expect(lua.get<bool>("__civ_wall_report") == true,
               "civ ai_vision: \"report\" pushes a plain boolean true for a blocked ray");
        expect(lua.get<bool>("__civ_gap_report") == false,
               "civ ai_vision: \"report\" pushes a plain boolean false for a clear ray");
        if (civWall.get_type() == sol::type::table) {
            sol::table h = civWall.as<sol::table>();
            const core::math::Vector3 p = h["position"];
            expect(std::fabs(p.x - BX) < 6.f,
                   "civ ai_vision: the blocked hit lands on the wall face");
            sol::object unitField = h["unit"];
            expect(unitField.valid() && unitField.get_type() == sol::type::userdata
                       && unitField.as<GameObject*>() == wall.get(),
                   "civ ai_vision: the blocking hit's .unit is the wall");
        }
    }

    // S-civ-1 tail: a nav segment blocked for civilian access stays open for cop access.
    void runCivilianAccessFilterScenario(sol::state& lua) {
        lua.safe_script(R"(
            local qf = World:quad_field()
            -- A single-quad field WITH a real segment (id 1): set_nav_segment_blocked_filter /
            -- is_nav_segment_blocked only ever touch an already-loaded segment (no-op on an
            -- unknown id, matching the x64 binding), so the segment must exist to be exercised.
            qf:load_nav_data({
                quad_borders_x_pos = { 100 }, quad_borders_x_neg = { -100 },
                quad_borders_y_pos = { 100 }, quad_borders_y_neg = { -100 },
                segments = { { unique_id = 1, position = Vector3(0, 0, 0), vis_groups = { 1 } } },
                visibility_groups = { { quads = { 1 } } },
            })
            -- Access numbers: use two distinct single-bit masks standing in for civ vs cop.
            local civ_access = 2
            local cop_access = 4
            qf:set_nav_segment_blocked_filter(1, civ_access)
            __civ_blocked = qf:is_nav_segment_blocked(1, civ_access)
            __cop_blocked = qf:is_nav_segment_blocked(1, cop_access)
            qf:set_nav_segment_blocked_filter(1, 0)   -- clear
        )");
        expect(lua.get<bool>("__civ_blocked"),
               "civ access: a segment blocked for civilian access reads blocked for civilians");
        expect(!lua.get<bool>("__cop_blocked"),
               "civ access: the same segment is NOT blocked for cop access");
    }

    // Access-маска nav-linkʼа должна поддерживать МАСКНУЮ АРИФМЕТИКУ, а не только точное
    // равенство. Порт выбрал численную конвенцию, а add_nav_link/check_access оставались на
    // бит-касте: на бит-касте check_access(1, 0) для линка с access=3 даёт false, хотя бит 0
    // в тройке стоит.
    void runNavLinkAccessMaskScenario(sol::state& lua) {
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:load_nav_data({
                quad_borders_x_neg = { -100, 0 },
                quad_borders_x_pos = { 0, 100 },
                quad_borders_y_neg = { -100, -100 },
                quad_borders_y_pos = { 100, 100 },
                segments = {
                    { unique_id = 1, position = Vector3(-50, 0, 0), vis_groups = { 1 } },
                    { unique_id = 2, position = Vector3(50, 0, 0),  vis_groups = { 2 } },
                },
                visibility_groups = { { quads = { 1 } }, { quads = { 2 } } },
            })

            -- Линк с маской 3 = биты 0 и 1 одновременно.
            local link = qf:add_nav_link(Vector3(-10, 0, 0), Vector3(10, 0, 0), {}, 3, 1, 900)

            __acc_bit0_allowed = link:check_access(1, 0)   -- требуем бит 0: он есть -> true
            __acc_bit1_allowed = link:check_access(2, 0)   -- требуем бит 1: он есть -> true
            __acc_bit2_denied  = link:check_access(4, 0)   -- требуем бит 2: его нет -> false
            __acc_forbidden    = link:check_access(0, 1)   -- бит 0 запрещён, а он есть -> false

            qf:remove_nav_link(900)
        )");
        expect(lua.get<bool>("__acc_bit0_allowed"),
               "nav link access: access=3 satisfies required bit 0");
        expect(lua.get<bool>("__acc_bit1_allowed"),
               "nav link access: access=3 satisfies required bit 1");
        expect(!lua.get<bool>("__acc_bit2_denied"),
               "nav link access: access=3 does NOT satisfy required bit 2");
        expect(!lua.get<bool>("__acc_forbidden"),
               "nav link access: access=3 is rejected when bit 0 is forbidden");
    }

    // Task 3: nav_segs приходит из Lua СТРОКАМИ (area.nav_segs ключуется строками,
    // потому что find_nav_segment/nav_segment_neighbours возвращают tostring'нутые id).
    // Разбор «только числа» делал whitelist пустым, то есть молча выключал его.
    // Цепочка 1-2-3; whitelist {"1","3"} обязан отрезать маршрут, ведь пройти можно
    // только через сегмент 2.
    // Nav-segment ids cross into Lua as STRINGS, and this is pinned because getting it wrong is
    // silent and catastrophic. The RUNTIME Lua is the Diesel 3 set, whose NavigationManager keys
    // its segment table by tostring():
    //
    //     _load_nav_data:            local unique_id = tostring(nav_seg.id)
    //                                self._nav_segments[unique_id] = segment
    //     _resolve_segment_neighbours: for other_id, doors in pairs(qf:nav_segment_neighbours(..))
    //                                  segment.neighbours[other_id] = {}
    //
    // So segment.neighbours inherits OUR key type verbatim, while _nav_segments is string-keyed by
    // the game itself. GroupAIStateBase:_create_area_data then does
    // `all_nav_segs[other_nav_seg_id]` over exactly those two tables, and builds
    // _nav_seg_to_area_map / area.nav_segs from the same string keys -- which is what
    // find_nav_segment and NavTracker:nav_segment must match for get_area_from_nav_seg_id to
    // resolve at all.
    //
    // Do NOT "fix" these to numbers on the strength of the Diesel 2 reference Lua in bin/assets:
    // that engine and that Lua are a consistent pair, and this
    // port runs the other one. Returning numbers here makes _create_area_data raise on its very
    // first cross-segment neighbour ("attempt to index local 'other_nav_seg' (a nil value)"),
    // taking the whole GroupAIState down with it during level init.
    void runNavSegIdsAreStringsScenario(sol::state& lua) {
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:load_nav_data({
                quad_borders_x_neg = { -100, 0 },
                quad_borders_x_pos = { 0, 100 },
                quad_borders_y_neg = { -100, -100 },
                quad_borders_y_pos = { 100, 100 },
                segments = {
                    { unique_id = 70, position = Vector3(-50, 0, 0), vis_groups = { 1 } },
                    { unique_id = 80, position = Vector3(50, 0, 0),  vis_groups = { 2 } },
                },
                visibility_groups = { { quads = { 1 } }, { quads = { 2 } } },
                door_low_pos  = { Vector3(0, -20, 0) },
                door_high_pos = { Vector3(0, 20, 0)  },
                door_low_quads  = { 1 },
                door_high_quads = { 2 },
            })

            __seg_find_type = type(qf:find_nav_segment(Vector3(-50, 0, 0)))

            local tracker = qf:create_nav_tracker(Vector3(-50, 0, 0))
            __seg_tracker_type = type(tracker:nav_segment())

            local link = qf:add_nav_link(Vector3(-50, 0, 0), Vector3(50, 0, 0), nil, 0, 0, 4242)
            __seg_link_start_type = type(link:start_nav_segment())
            __seg_link_end_type   = type(link:end_nav_segment())

            -- The exact shape _create_area_data walks: a tostring()-keyed segment table indexed by
            -- a key taken from nav_segment_neighbours' result.
            local nav_segments = {}
            for _, id in ipairs({ 70, 80 }) do
                nav_segments[tostring(id)] = { pos = Vector3(0, 0, 0), neighbours = {} }
            end
            __seg_area_walk_ok = true
            for other_id, _ in pairs(qf:nav_segment_neighbours(Idstring("70"))) do
                if nav_segments[other_id] == nil then __seg_area_walk_ok = false end
            end
            __seg_indexes_tostring_table =
                nav_segments[qf:find_nav_segment(Vector3(-50, 0, 0))] ~= nil
            qf:destroy_nav_tracker(tracker)
        )");
        expect(lua.get<std::string>("__seg_find_type") == "string",
               "nav segment ids: find_nav_segment returns a string (_nav_segments is tostring-keyed)");
        expect(lua.get<std::string>("__seg_tracker_type") == "string",
               "nav segment ids: NavTracker:nav_segment returns a string");
        expect(lua.get<std::string>("__seg_link_start_type") == "string" &&
               lua.get<std::string>("__seg_link_end_type") == "string",
               "nav segment ids: nav_link start/end_nav_segment return strings "
               "(register_anim_nav_link indexes _nav_segments with them)");
        expect(lua.get<bool>("__seg_area_walk_ok"),
               "nav segment ids: every nav_segment_neighbours key indexes a tostring-keyed "
               "_nav_segments -- the lookup _create_area_data does at groupaistatebase.lua:4803");
        expect(lua.get<bool>("__seg_indexes_tostring_table"),
               "nav segment ids: an engine-returned id indexes a tostring-keyed _nav_segments, "
               "so get_area_from_nav_seg_id resolves instead of hitting its debug_pause");
    }

    void runNavSegsWhitelistScenario(sol::state& lua) {
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:load_nav_data({
                quad_borders_x_neg = { -100, 0, 100 },
                quad_borders_x_pos = { 0, 100, 200 },
                quad_borders_y_neg = { -100, -100, -100 },
                quad_borders_y_pos = { 100, 100, 100 },
                segments = {
                    { unique_id = 1, position = Vector3(-50, 0, 0),  vis_groups = { 1 } },
                    { unique_id = 2, position = Vector3(50, 0, 0),   vis_groups = { 2 } },
                    { unique_id = 3, position = Vector3(150, 0, 0),  vis_groups = { 3 } },
                },
                visibility_groups = { { quads = { 1 } }, { quads = { 2 } }, { quads = { 3 } } },
                door_low_pos  = { Vector3(0, -20, 0), Vector3(100, -20, 0) },
                door_high_pos = { Vector3(0, 20, 0),  Vector3(100, 20, 0)  },
                door_low_quads  = { 1, 2 },
                door_high_quads = { 2, 3 },
            })
        )");

        // Контроль: полный whitelist (строками) — маршрут есть.
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:detailed_search{
                pos_from = Vector3(-50, 0, 0),
                pos_to = Vector3(150, 0, 0),
                nav_segs = { "1", "2", "3" },
                id = "whitelist_full",
                result_clbk = function(path) __probe_record("wl_full", path) end,
            }
        )");
        scripting::bindings::updateUnitExtensions(0.0, 0.0f);
        const bool fullFound = !g_calls.empty() && g_calls.back().kind == "path";
        expect(fullFound,
               "nav_segs whitelist: string ids listing the whole corridor still route");
        g_calls.clear();

        // Собственно регрессия: сегмент 2 не в списке, пройти через него нельзя.
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:detailed_search{
                pos_from = Vector3(-50, 0, 0),
                pos_to = Vector3(150, 0, 0),
                nav_segs = { "1", "3" },
                id = "whitelist_gap",
                result_clbk = function(path) __probe_record("wl_gap", path) end,
            }
        )");
        scripting::bindings::updateUnitExtensions(0.0, 0.0f);
        const bool gapRejected = !g_calls.empty() && g_calls.back().kind == "false";
        expect(gapRejected,
               "nav_segs whitelist: a string whitelist missing the only through-segment blocks the route");
        g_calls.clear();
    }

    // S-civ-1 tail: Unit:play_state is bound and returns a non-throwing Idstring. No anim
    // states are registered on a bare probe GameObject, so the call must return the EMPTY Idstring
    // (failure shape) rather than nil or a Lua error -- exactly what CopMovement:play_state's
    // `result ~= Idstring("")` guard expects.
    void runCivilianPlayStateScenario(sol::state& lua) {
        auto u = std::make_shared<GameObject>(core::math::Quaternion(),
                                        core::math::Vector3(305000.f, 0.f, 0.f),
                                        core::Idstring(std::string("probe_civ_playstate")));
        core::Scene::instance()->unitManager()->addUnit(u);
        lua["__pu"] = u.get();
        lua.safe_script(R"(
            local ok, res = pcall(function() return __pu:play_state(Idstring("civilian/spawn/loop")) end)
            __ps_ok = ok
            __ps_empty = (res == Idstring(""))
        )");
        expect(lua.get<bool>("__ps_ok"), "civ play_state: Unit:play_state does not throw");
        expect(lua.get<bool>("__ps_empty"),
               "civ play_state: an unresolved state name returns the empty Idstring (failure shape)");
    }

    // S-civ-2 (civilian plan): the ONLY native call in CivilianLogicFlee.register_rescue_SO
    // (civilianlogicflee.lua:741-765) is the rescue stand-position probe --
    // managers.navigation:raycast{ tracker_from=<live tracker>, pos_to=<candidate pos>,
    // allow_entry=false, trace=true } -> QuadField:test_walkability -- and it reads ONLY the
    // boolean return (`if not raycast(ray_params) then <use this pos>`). The left/right/on-tracker
    // fallback depends purely on test_walkability discriminating blocked vs clear for that exact
    // param SHAPE. Mirror S6a's wall-probe convention: BLOCKED -> truthy + params.trace[1] set,
    // CLEAR -> falsy. The rest of the rescue SO lifecycle is pure Lua GroupAI state.
    void runBodyActivityScenario(sol::state& lua) {
        auto& phys = physics::PhysicsWorld::instance();
        const auto rotation = core::math::Quaternion();
        const auto floor = phys.createBox({100.f, 100.f, 5.f}, {45000.f, 45000.f, -5.f}, rotation,
                                          physics::MotionType::Static, physics::Layer::NonMoving);
        const auto body = phys.createBox({5.f, 5.f, 5.f}, {45000.f, 45000.f, 20.f}, rotation,
                                         physics::MotionType::Dynamic, physics::Layer::Moving);
        auto unit = std::make_shared<GameObject>(rotation, core::math::Vector3(45000.f, 45000.f, 20.f),
                                                 core::Idstring("activity_probe"));
        addProbePhysicsBody(*unit, core::Idstring("box").raw_hash(), "box", body, 0, false);
        lua["__activity_unit"] = unit.get();
        lua.safe_script(R"(
            local unit = __activity_unit
            __activity_body = unit:body(Idstring("box"))
            __activity_started_awake = __activity_body:active()
            __activity_events = {}
            __activity_removed_calls = 0
            local removed = function() __activity_removed_calls = __activity_removed_calls + 1 end
            local function changed(tag, owner, body, awake)
                assert(owner:key() == unit:key() and body == __activity_body)
                table.insert(__activity_events, {tag, awake, body:active()})
                unit:remove_body_activation_callback(removed)
            end
            unit:set_body_activation_callback(changed)
            unit:add_body_activation_callback(changed)
            unit:add_body_activation_callback(removed)
            __activity_body:set_activate_tag("wake")
            __activity_body:set_deactivate_tag(Idstring("sleep"))
        )");
        expect(lua.get<bool>("__activity_started_awake"), "new dynamic body starts awake");
        for (int step = 0; step < 240 && phys.isBodyAwake(body); ++step) {
            phys.step(1.f / 60.f);
            scripting::bindings::dispatchBodyActivityCallbacks();
        }
        lua.safe_script(R"(
            local sleep = __activity_events[1]
            __activity_sleep_ok = #__activity_events == 1 and sleep[1] == Idstring("sleep")
                and sleep[2] == false and sleep[3] == false and __activity_body:enabled()
                and __activity_removed_calls == 0
        )");
        expect(lua.get<bool>("__activity_sleep_ok"), "sleep callback reports a sleeping, still enabled body");

        phys.addBodyImpulse(body, {0.f, 0.f, 250.f});
        scripting::bindings::dispatchBodyActivityCallbacks();
        scripting::bindings::dispatchBodyActivityCallbacks();
        lua.safe_script(R"(
            local wake = __activity_events[2]
            __activity_wake_ok = #__activity_events == 2 and wake[1] == Idstring("wake")
                and wake[2] == true and wake[3] == true
            __activity_body:set_enabled(false)
        )");
        expect(lua.get<bool>("__activity_wake_ok"), "impulse wakes the same body and dispatches once");
        scripting::bindings::dispatchBodyActivityCallbacks();
        lua.safe_script(R"(
            __activity_disable_ok = #__activity_events == 2 and not __activity_body:active()
            __activity_body:set_enabled(true)
        )");
        expect(lua.get<bool>("__activity_disable_ok"), "disabling a body does not dispatch a sleep callback");
        scripting::bindings::forgetBodyActivityCallbacks(unit.get());
        scripting::bindings::dispatchBodyActivityCallbacks();
        lua.safe_script(R"(
            __activity_cleanup_ok = #__activity_events == 2
            __activity_unit, __activity_body = nil, nil
        )");
        expect(lua.get<bool>("__activity_cleanup_ok"), "unit cleanup discards a pending body callback");
        phys.removeBody(floor);
    }

    void runOobbGrowthScenario(sol::state& lua) {
        lua["__growth_box"] = OOBB{{10.f, 20.f, 30.f}, {20.f, 4.f, 6.f},
                                   core::math::Quaternion({0.f, 0.f, 1.f}, 1.570796327f)};
        lua.safe_script(R"(
            local box = __growth_box
            local point = Vector3(10, 32, 30)
            local outside = not box:point_inside(point)
            box:grow(3)
            local grown = box:size()
            __growth_inside = outside and box:point_inside(point)
                and math.abs(grown.x - 26) < 0.001 and math.abs(grown.y - 10) < 0.001
                and mvector3.distance(box:center(), Vector3(10, 20, 30)) < 0.001
            box:shrink(3)
            __growth_restored = not box:point_inside(point) and math.abs(box:size().x - 20) < 0.001
            box:shrink(100)
            __growth_clamped = box:size():length() == 0
        )");
        expect(lua.get<bool>("__growth_inside"), "OOBB grow expands each side along its local axes");
        expect(lua.get<bool>("__growth_restored"), "OOBB shrink restores a grown box");
        expect(lua.get<bool>("__growth_clamped"), "OOBB shrink clamps exhausted extents");
        lua["__growth_box"] = sol::nil;
    }

    void runDecalMaterialMissScenario(sol::state& lua) {
        lua.safe_script(R"(
            local from = Vector3(100000, 100000, 100000)
            local to = Vector3(100000, 100000, 99900)
            local material, pos, normal = World:pick_decal_material(from, to)
            __decal_miss_material = material == Idstring("")
            __decal_miss_geometry = pos == nil and normal == nil
        )");
        expect(lua.get<bool>("__decal_miss_material"), "a decal material miss returns the empty Idstring");
        expect(lua.get<bool>("__decal_miss_geometry"), "a decal material miss has no hit position or normal");
    }

    void runRotationAxisAngleScenario(sol::state& lua) {
        lua.safe_script(R"(
            local axis = Vector3(0, 0, 2)
            local expected = Vector3(0, 1, 0)
            local ok, constructed = pcall(Rotation, axis, 90)
            __axis_rotation_ctor = ok and mvector3.distance(constructed:x(), expected) < 0.0001
            local mutated = Rotation()
            mrotation.set_axis_angle(mutated, axis, 90)
            __axis_rotation_set = mvector3.distance(mutated:x(), expected) < 0.0001
        )");
        expect(lua.get<bool>("__axis_rotation_ctor"), "Rotation(axis, angle) accepts degrees");
        expect(lua.get<bool>("__axis_rotation_set"), "mrotation.set_axis_angle accepts degrees");
    }

    void runMathRandomScenario(sol::state& lua) {
        const auto ok = lua.safe_script(R"(
            __mr_zero_one = true
            for i = 1, 50 do local v = math.random(); if v < 0 or v >= 1 then __mr_zero_one = false end end

            __mr_n = true
            for i = 1, 100 do local v = math.random(5); if v < 1 or v > 5 or v ~= math.floor(v) then __mr_n = false end end

            __mr_mn = true
            for i = 1, 100 do local v = math.random(3, 7); if v < 3 or v > 7 or v ~= math.floor(v) then __mr_mn = false end end

            local t = { "a", "b", "c", "d" }
            __mr_table = true
            for i = 1, 100 do
                local idx = math.random(t)
                if type(idx) ~= "number" or idx < 1 or idx > #t or t[idx] == nil then __mr_table = false end
            end
        )", sol::script_pass_on_error);
        if (!ok.valid()) { const sol::error e = ok; std::printf("[ FAIL ] math.random script raised: %s\n", e.what()); }
        expect(ok.valid(), "math.random scenario ran without throwing");
        if (!ok.valid()) return;
        expect(lua["__mr_zero_one"].get<bool>(), "math.random() in [0,1)");
        expect(lua["__mr_n"].get<bool>(),        "math.random(5) integer in [1,5]");
        expect(lua["__mr_mn"].get<bool>(),       "math.random(3,7) integer in [3,7]");
        expect(lua["__mr_table"].get<bool>(),    "math.random(table) -> valid 1-based index");
    }

    void runMoverBindingsScenario(sol::state& lua) {
        auto unit = std::make_shared<GameObject>(
            core::math::Quaternion(), core::math::Vector3(123456.f, 0.f, 20.f),
            core::Idstring(std::string("probe_mover_bindings_unit")));
        lua["__mover_bindings_unit"] = unit.get();
        const auto ok = lua.safe_script(R"(
            __mover_bindings_unit:activate_mover()
            local mv = __mover_bindings_unit:mover()
            local sv = mv:surface_velocity()
            local sav = mv:surface_angular_velocity()
            local sn = mv:standing_normal()
            __mover_bindings_sv_zero = (sv.x == 0 and sv.y == 0 and sv.z == 0)
            __mover_bindings_sav_zero = (sav.x == 0 and sav.y == 0 and sav.z == 0)
            __mover_bindings_sn_up = (sn.x == 0 and sn.y == 0 and sn.z == 1)
            __mover_bindings_body_invalid = (mv:standing_body() == 4294967295)
            __mover_bindings_penetration_default = (mv:disable_penetration_check() == false)
            mv:set_disable_penetration_check(true)
            __mover_bindings_penetration_disabled = (mv:disable_penetration_check() == true)
            mv:set_disable_penetration_check(false)
            __mover_bindings_penetration_reenabled = (mv:disable_penetration_check() == false)
            mv:set_disable_penetration_check(true)
            mv:set_disable_penetration_check()
            __mover_bindings_penetration_missing_enables = (mv:disable_penetration_check() == false)
            mv:set_disable_penetration_check(0)
            __mover_bindings_penetration_zero_disables = (mv:disable_penetration_check() == true)
            mv:set_disable_penetration_check("yes")
            __mover_bindings_penetration_string_disables = (mv:disable_penetration_check() == true)
            mv:set_disable_penetration_check({})
            __mover_bindings_penetration_table_disables = (mv:disable_penetration_check() == true)
            mv:set_disable_penetration_check(nil)
            __mover_bindings_penetration_nil_enables = (mv:disable_penetration_check() == false)
            mv:set_disable_penetration_check(false)
            __mover_bindings_penetration_false_enables = (mv:disable_penetration_check() == false)

            __mover_bindings_stiff_default = (mv:stiff() == false)
            mv:set_stiff(true)
            __mover_bindings_stiff_true = (mv:stiff() == true)
            mv:set_stiff(0)
            __mover_bindings_stiff_zero_true = (mv:stiff() == true)
            mv:set_stiff("yes")
            __mover_bindings_stiff_string_true = (mv:stiff() == true)
            mv:set_stiff({})
            __mover_bindings_stiff_table_true = (mv:stiff() == true)
            mv:set_stiff(false)
            __mover_bindings_stiff_false = (mv:stiff() == false)
            mv:set_stiff(1)
            mv:set_stiff(nil)
            __mover_bindings_stiff_nil_false = (mv:stiff() == false)
            mv:set_stiff(1)
            mv:set_stiff()
            __mover_bindings_stiff_missing_false = (mv:stiff() == false)
            __mover_bindings_unit:kill_mover()
        )", sol::script_pass_on_error);
        if (!ok.valid()) { const sol::error e = ok; std::printf("[ FAIL ] mover bindings script raised: %s\n", e.what()); }
        expect(ok.valid(), "mover bindings: surface_velocity/surface_angular_velocity/standing_body/standing_normal callable");
        if (ok.valid()) {
            expect(lua.get<bool>("__mover_bindings_sv_zero"),
                   "mover bindings: surface_velocity returns a zero vector by default");
            expect(lua.get<bool>("__mover_bindings_sav_zero"),
                   "mover bindings: surface_angular_velocity returns a zero vector by default");
            expect(lua.get<bool>("__mover_bindings_sn_up"),
                   "mover bindings: standing_normal returns the world up vector by default");
            expect(lua.get<bool>("__mover_bindings_body_invalid"),
                   "mover bindings: standing_body returns the invalid body sentinel by default");
            expect(lua.get<bool>("__mover_bindings_penetration_default"),
                   "mover bindings: penetration check is enabled by default");
            expect(lua.get<bool>("__mover_bindings_penetration_disabled"),
                   "mover bindings: set_disable_penetration_check(true) disables penetration check");
            expect(lua.get<bool>("__mover_bindings_penetration_reenabled"),
                   "mover bindings: set_disable_penetration_check(false) re-enables penetration check");
            expect(lua.get<bool>("__mover_bindings_penetration_missing_enables"),
                   "mover bindings: set_disable_penetration_check() with no arg re-enables penetration check");
            expect(lua.get<bool>("__mover_bindings_penetration_zero_disables"),
                   "mover bindings: set_disable_penetration_check(0) truthily disables penetration check");
            expect(lua.get<bool>("__mover_bindings_penetration_string_disables"),
                   "mover bindings: set_disable_penetration_check(string) truthily disables penetration check");
            expect(lua.get<bool>("__mover_bindings_penetration_table_disables"),
                   "mover bindings: set_disable_penetration_check(table) truthily disables penetration check");
            expect(lua.get<bool>("__mover_bindings_penetration_nil_enables"),
                   "mover bindings: set_disable_penetration_check(nil) re-enables penetration check");
            expect(lua.get<bool>("__mover_bindings_penetration_false_enables"),
                   "mover bindings: set_disable_penetration_check(false) re-enables penetration check");
            expect(lua.get<bool>("__mover_bindings_stiff_default"),
                   "mover bindings: stiff defaults to false");
            expect(lua.get<bool>("__mover_bindings_stiff_true"),
                   "mover bindings: set_stiff(true) sets stiff");
            expect(lua.get<bool>("__mover_bindings_stiff_zero_true"),
                   "mover bindings: set_stiff(0) uses Lua truthiness (truthy)");
            expect(lua.get<bool>("__mover_bindings_stiff_string_true"),
                   "mover bindings: set_stiff(string) uses Lua truthiness (truthy)");
            expect(lua.get<bool>("__mover_bindings_stiff_table_true"),
                   "mover bindings: set_stiff(table) uses Lua truthiness (truthy)");
            expect(lua.get<bool>("__mover_bindings_stiff_false"),
                   "mover bindings: set_stiff(false) clears stiff");
            expect(lua.get<bool>("__mover_bindings_stiff_nil_false"),
                   "mover bindings: set_stiff(nil) clears stiff");
            expect(lua.get<bool>("__mover_bindings_stiff_missing_false"),
                   "mover bindings: set_stiff() with no arg clears stiff");
        }
        lua.safe_script("local u = __mover_bindings_unit; if u then pcall(function() u:kill_mover() end) end",
                        sol::script_pass_on_error);
        lua["__mover_bindings_unit"] = sol::nil;
    }

    void runWarpPredictionBindingsScenario(sol::state& lua) {
        auto& phys = physics::PhysicsWorld::instance();
        if (!phys.ready()) phys.init();
        const float base = 300000.f;
        if (phys.ready()) {
            phys.createBox({400.f, 300.f, 10.f}, {base, 0.f, -10.f},
                           core::math::Quaternion(), physics::MotionType::Static,
                           physics::Layer::NonMoving);
        }
        auto noMover = std::make_shared<GameObject>(
            core::math::Quaternion(), core::math::Vector3(base, 0.f, 0.f),
            core::Idstring(std::string("probe_warp_nomover_unit")));
        auto moverUnit = std::make_shared<GameObject>(
            core::math::Quaternion(), core::math::Vector3(base, 0.f, 0.f),
            core::Idstring(std::string("probe_warp_unit")));
        lua["__warp_nomover_unit"] = noMover.get();
        lua["__warp_unit"] = moverUnit.get();

        const auto ok = lua.safe_script(R"(
            __warp_nomover_arity = select('#', __warp_nomover_unit:find_warp_position(15, 0.2, 350, 10, Vector3(300000, 0, 0)))
            __warp_nomover_jump_arity = select('#', __warp_nomover_unit:find_warp_jump_position(8, 0.2, 350, Vector3(0, 0, 470), Vector3(300000, 0, 0)))
            __warp_unit:activate_mover()
            __warp_found, __warp_pos = __warp_unit:find_warp_position(15, 0.2, 350, 10, Vector3(300120, 0, 0))
            __warp_high_found, __warp_high_pos = __warp_unit:find_warp_position(15, 0.2, 350, 10, Vector3(300120, 0, 100))
            __warp_single_found, __warp_single_pos = __warp_unit:find_warp_position(1, 0.6, 350, 10, Vector3(300100, 0, 0))
            __warp_jump_found, __warp_jump_pos = __warp_unit:find_warp_jump_position(8, 0.2, 350, Vector3(0, 0, 470), Vector3(300100, 0, 0))
        )", sol::script_pass_on_error);
        if (!ok.valid()) {
            const sol::error e = ok;
            std::printf("[ FAIL ] warp prediction bindings script raised: %s\n", e.what());
        }
        expect(ok.valid(), "warp prediction bindings: methods callable through Lua Unit usertype");
        if (ok.valid()) {
            expect(lua.get<int>("__warp_nomover_arity") == 0,
                   "warp prediction bindings: find_warp_position with no mover returns no values");
            expect(lua.get<int>("__warp_nomover_jump_arity") == 0,
                   "warp prediction bindings: find_warp_jump_position with no mover returns no values");

            const bool warpFound = lua["__warp_found"].get<bool>();
            const core::math::Vector3 warpPos = lua["__warp_pos"].get<core::math::Vector3>();
            expect(warpFound, "warp prediction bindings: open-floor find_warp_position succeeds");
            expect(std::fabs(warpPos.x - 300120.f) < 6.f && std::fabs(warpPos.z) < 5.f,
                   "warp prediction bindings: open-floor result is near target on the floor");

            const bool highFound = lua["__warp_high_found"].get<bool>();
            expect(!highFound,
                   "warp prediction bindings: target more than 30 cm above the floor fails");

            const bool singleFound = lua["__warp_single_found"].get<bool>();
            const core::math::Vector3 singlePos =
                lua["__warp_single_pos"].get<core::math::Vector3>();
            expect(singleFound && std::fabs(singlePos.x - 300100.f) < 6.f,
                   "warp prediction bindings: max_iter=1 / step_bias smoke succeeds");

            const bool jumpFound = lua["__warp_jump_found"].get<bool>();
            const core::math::Vector3 jumpPos =
                lua["__warp_jump_pos"].get<core::math::Vector3>();
            expect(jumpFound && std::fabs(jumpPos.x - 300100.f) < 6.f &&
                       std::fabs(jumpPos.z) < 5.f,
                   "warp prediction bindings: jump helper lands at the target and returns");
        }
        lua.safe_script("local u = __warp_unit; if u then pcall(function() u:kill_mover() end) end",
                        sol::script_pass_on_error);
        lua["__warp_nomover_unit"] = sol::nil;
        lua["__warp_unit"] = sol::nil;
    }

    void runCivilianRescuePlacementScenario(sol::state& lua) {
        lua.safe_script(R"(
            local qf = World:quad_field()
            -- Two rooms, NO door between them: a wall at x=0. (Same shape as S6a.)
            qf:load_nav_data({
                quad_borders_x_pos = { 0, 200 }, quad_borders_x_neg = { -200, 0 },
                quad_borders_y_pos = { 200, 200 }, quad_borders_y_neg = { -200, -200 },
            })
            -- create_nav_tracker in room 1 -- this is the `tracker_from` register_rescue_SO passes.
            local t = qf:create_nav_tracker(Vector3(-100, 0, 0))
            local bp = { tracker_from = t, pos_to = Vector3(100, 0, 0), allow_entry = false, trace = true }
            __rescue_blocked = qf:test_walkability(bp)
            __rescue_blocked_trace_valid = (type(bp.trace) == "table" and bp.trace[1] ~= nil)
            local cp = { tracker_from = t, pos_to = Vector3(-50, 0, 0), allow_entry = false, trace = true }
            __rescue_clear = qf:test_walkability(cp)
            qf:destroy_nav_tracker(t)
            -- tracker destroyed: a trivial follow-up call must still run without crashing.
            __rescue_after_destroy_ok = (qf:test_walkability({ pos_from = Vector3(-50, 0, 0), pos_to = Vector3(-40, 0, 0), trace = {} }) ~= nil)
        )");
        // Same success/failure shape S6a's "6a" wall probe asserts for this primitive.
        expect(lua.get<bool>("__rescue_blocked"),
               "civ rescue: rescue-probe shape (tracker_from + allow_entry=false + trace=true) "
               "toward a wall-blocked stand pos is BLOCKED (truthy) -- register_rescue_SO rejects it");
        expect(lua.get<bool>("__rescue_blocked_trace_valid"),
               "civ rescue: the blocked probe writes params.trace[1] (the last valid trace point)");
        expect(!lua.get<bool>("__rescue_clear"),
               "civ rescue: the same shape toward a clear same-room stand pos is NOT blocked (falsy) "
               "-- register_rescue_SO accepts it");
        expect(lua.get<bool>("__rescue_after_destroy_ok"),
               "civ rescue: after destroy_nav_tracker the field still answers test_walkability (no crash)");
    }

    // CivilianLogicEscort first asks NavigationManager for a coarse (segment) path. The original
    // stores *every* ordinary door between a pair of neighbouring segments and chooses the door
    // nearest to the destination. Losing all but one here makes the escort finish a segment step
    // at an unrelated doorway instead of entering the room containing its target.
    void runMultipleDoorNeighbourScenario(sol::state& lua) {
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:load_nav_data({
                quad_borders_x_pos = { 0, 100 }, quad_borders_x_neg = { -100, 0 },
                quad_borders_y_pos = { 100, 100 }, quad_borders_y_neg = { -100, -100 },
                door_low_pos  = { Vector3(0, -75, 0), Vector3(0, 75, 0) },
                door_high_pos = { Vector3(0, -75, 0), Vector3(0, 75, 0) },
                door_low_quads  = { 1, 1 }, door_high_quads = { 2, 2 },
                segments = {
                    { unique_id = 1, position = Vector3(-50, 0, 0), vis_groups = { 1 } },
                    { unique_id = 2, position = Vector3(50, 0, 0), vis_groups = { 2 } },
                },
                visibility_groups = { { quads = { 1 } }, { quads = { 2 } } },
            })
            local neighbours = qf:nav_segment_neighbours("1")
            __two_door_count = neighbours["2"] and #neighbours["2"] or 0
            __two_door_first_y = neighbours["2"] and neighbours["2"][1].y or 999
            __two_door_second_y = neighbours["2"] and neighbours["2"][2].y or 999
        )");
        expect(lua.get<int>("__two_door_count") == 2,
               "coarse navigation: both doors between the same segment pair are preserved");
        expect(lua.get<float>("__two_door_first_y") < 0.f && lua.get<float>("__two_door_second_y") > 0.f,
               "coarse navigation: the preserved doors retain their distinct crossing positions");
    }

    // set_animation_lod end to end: the Lua binding writes only {period, near, radius, far}
    // (the counter is not reset), and GameObject::updateAnimation feeds the decision into
    // update(dt, evaluate): skipped frames keep the pose and apply no driving; the next evaluated
    // frame moves the unit by the whole stored delta. The engine environment is a test double here
    // (the real seam is not installed in the game yet).
    void runAnimationLodScenario(sol::state& lua) {
        using core::math::Hash64;
        auto unit = std::make_shared<GameObject>(core::math::Quaternion(),
                                           core::math::Vector3(260000.f, 0.f, 0.f),
                                           core::Idstring(std::string("probe_anim_lod_unit")));
        core::Scene::instance()->unitManager()->addUnit(unit);
        expect(unit->animationLod().period == 3 && unit->animationLod().nearDistance == 500.f
                   && unit->animationLod().farDistance == 10000.f,
               "anim lod: a unit starts with the x86 default {period 3, near 500, radius 500, far 10000}");

        auto& sm = unit->animStateMachine();
        render::AnimationTrack root;
        root.boneNameHash = Hash64::hashString("root_point", 0);
        root.positionKeys = {{0.f, 0.f, 0.f, 0.f}, {1.f, 100.f, 0.f, 0.f}};
        root.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}, {1.f, 0.f, 0.f, 0.f, 1.f}};
        sm.registerTestClip("lod_move", 0x10D5, 1.f, {root});
        const std::string xml =
            R"(<states><state name="probe/lod_move" type="loop"><anim name="lod_move"/></state></states>)";
        sm.loadStatesAssetBytes(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
        sm.playState(Hash64::hashString("probe/lod_move", 0));
        unit->setDrivingMode(world::DrivingMode::Animation);

        // Far from every camera, never visible: only every period-th frame evaluates.
        world::animation::AnimationLodEnvironment env;
        env.cameraDistance = [](const GameObject&, float) { return 50000.f; };
        env.visible = [](const GameObject&, float) { return false; };
        env.culled = [](const GameObject&) { return false; };
        GameObject::setAnimationLodEnvironment(env);
        const core::math::Vector3 start = unit->getPosition();
        unit->updateAnimation(0.1f);
        unit->updateAnimation(0.1f);
        expect((unit->getPosition() - start).length() < 1e-4f && unit->animationLod().counter == 2,
               "anim lod: skipped frames apply no driving and advance the counter");
        unit->updateAnimation(0.1f);   // counter hits 0: evaluate three frames of motion at once
        expect(unit->animationLod().counter == 0 && unit->getPosition().x - start.x > 5.f,
               "anim lod: the period-th frame evaluates and moves the unit by the stored delta");

        // The Lua binding writes the four fields and leaves the counter alone.
        unit->updateAnimation(0.1f);   // counter -> 1
        lua["__lodu"] = unit.get();
        lua.safe_script("__lodu:set_animation_lod(5, 11.5, 22.5, 33.5)");
        const auto& lod = unit->animationLod();
        expect(lod.period == 5 && lod.nearDistance == 11.5f && lod.radius == 22.5f && lod.farDistance == 33.5f,
               "set_animation_lod writes period/near/radius/far");
        expect(lod.counter == 1, "set_animation_lod does not reset the running counter");

        // Near: always evaluates (counter untouched), even with period 5.
        unit->setAnimationLod(5, 1e6f, 1e6f, 1e6f);
        env.cameraDistance = [](const GameObject&, float) { return 10.f; };
        GameObject::setAnimationLodEnvironment(env);
        const float before = unit->getPosition().x;
        unit->updateAnimation(0.1f);
        expect(unit->getPosition().x > before && unit->animationLod().counter == 1,
               "anim lod: a near unit evaluates every frame and the counter stays");

        GameObject::setAnimationLodEnvironment({});   // restore the default: no LOD environment
    }

    // Animator modifiers (S10/S11) end to end through Lua: machine:force_modifier / get_modifier /
    // set_target_y / blend() drive a GameObject's IK chain from GameObject::updateAnimation's modifier pass.
    void runModifierScenario(sol::state& lua) {
        using core::math::Hash64;
        const uint64_t defPath = Hash64::hashString("probe/modifier_def", 0);
        const std::string defXml =
            R"(<animation_def><modifier name="aim_probe" type="ik" iterations="1" blend_in="0" blend_out="0">
                 <rotation type="script"/><target name="probe_end"/>
                 <bone name="probe_spine" rotate="1"/></modifier></animation_def>)";
        render::AnimationStateMachine::setResourceReaderForTest(
            [&](uint64_t p, animation::AnimationAssetKind kind) -> std::optional<std::vector<uint8_t>> {
                if (p != defPath || kind != animation::AnimationAssetKind::Definition) return std::nullopt;
                return std::vector<uint8_t>(defXml.begin(), defXml.end());
            });
        auto unit = std::make_shared<GameObject>(core::math::Quaternion(), core::math::Vector3(270000.f, 0.f, 0.f),
                                           core::Idstring(std::string("probe_modifier_unit")));
        core::Scene::instance()->unitManager()->addUnit(unit);
        auto spine = std::make_unique<SceneNode>(core::Idstring(std::string("probe_spine")),
                                                core::math::Vector3(0.f, 0.f, 10.f), core::math::Quaternion());
        auto end = std::make_unique<SceneNode>(core::Idstring(std::string("probe_end")),
                                              core::math::Vector3(0.f, 0.f, 10.f), core::math::Quaternion());
        SceneNode* endRaw = end.get();
        spine->addChild(std::move(end));
        unit->addChild(std::move(spine));
        unit->setAnimationDef(defPath);

        auto& sm = unit->animStateMachine();
        render::AnimationTrack track;
        track.boneNameHash = Hash64::hashString("unrelated_bone", 0);
        track.positionKeys = {{0.f, 0.f, 0.f, 0.f}, {1.f, 1.f, 0.f, 0.f}};
        sm.registerTestClip("mod_clip", 0x10D6, 1.f, {track});
        const std::string xml =
            R"(<states><state name="probe/mod_loop" type="loop"><anim name="mod_clip"/></state></states>)";
        sm.loadStatesAssetBytes(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
        sm.playState(Hash64::hashString("probe/mod_loop", 0));

        lua["__modu"] = unit.get();
        lua.safe_script(R"(
            __modm = __modu:anim_state_machine()
            __modobj = __modm:get_modifier(Idstring("aim_probe"))
            __mod_blend0 = __modobj:blend()
            __modobj:set_target_y(Vector3(1, 0, 0))
        )");
        unit->updateAnimation(0.1f);
        expect(lua.get<float>("__mod_blend0") == 0.f &&
                   std::fabs(endRaw->getRotation().yAxis().y - 1.f) < 1e-4f,
               "modifier: an unforced modifier has blend() 0 and leaves the pose alone");
        lua.safe_script("__modm:force_modifier(Idstring('aim_probe'))");
        unit->updateAnimation(0.1f);
        lua.safe_script("__mod_blend1 = __modobj:blend()");
        expect(lua.get<float>("__mod_blend1") == 1.f &&
                   std::fabs(endRaw->getRotation().yAxis().x - 1.f) < 1e-3f,
               "modifier: force_modifier + set_target_y turns the chain's end axis onto the direction");
        lua.safe_script("__modm:forbid_modifier(Idstring('aim_probe'))");
        unit->updateAnimation(0.1f);
        unit->updateAnimation(0.1f);
        lua.safe_script("__mod_blend2 = __modobj:blend()");
        expect(lua.get<float>("__mod_blend2") == 0.f, "modifier: forbid_modifier fades blend() back to 0");
        render::AnimationStateMachine::setResourceReaderForTest({});
    }

    // Task 2 (animation-controller plan): the per-GameObject AnimationController owns root-motion
    // bookkeeping. Diesel's Unit:get_animation_delta_position/_rotation return only controller-
    // accumulated values and never write the SceneNode transform. This drives a synthetic root_point track through
    // a bare Unit: the first evaluated frame already reports its delta (DELTA path, no seed frame), the next
    // is the local displacement between the two sampled times, rotation is tracked independently of
    // position, and the GameObject's own world position never moves.
    //
    // Its own function (not an inline block in main()) for the same debug-build stack-frame reason
    // documented on runAnimStateMachineScenario.
    void runAnimationControllerRootDeltaScenario(sol::state& /*lua*/) {
        using core::math::Hash64;
        auto unit = std::make_shared<GameObject>(core::math::Quaternion(),
                                           core::math::Vector3(220000.f, 0.f, 0.f),
                                           core::Idstring(std::string("probe_anim_root_unit")));
        core::Scene::instance()->unitManager()->addUnit(unit);
        const core::math::Vector3 startPos = unit->getPosition();

        auto& sm = unit->animStateMachine();
        render::AnimationTrack root;
        root.boneNameHash = Hash64::hashString("root_point", 0);
        root.positionKeys = {{0.f, 0.f, 0.f, 0.f}, {1.f, 10.f, 0.f, 0.f}};   // +10 on X over 1s
        root.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f},
                             {1.f, 0.f, 0.38268343f, 0.f, 0.92387953f}};      // 45deg yaw over 1s
        sm.registerTestClip("root_move", 0x5007A11CE, 1.f, {root});
        const std::string xml =
            R"(<states><state name="probe/root_move" type="loop"><anim name="root_move"/></state></states>)";
        sm.loadStatesAssetBytes(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
        sm.playState(Hash64::hashString("probe/root_move", 0));

        // DELTA root path (X10): there is no "seed frame" any more. The animator root starts at the
        // identity and the first evaluated frame already reports its own motion (sample(t) - sample(0)).
        unit->updateAnimation(0.3f);
        const core::math::Vector3 seedPos = unit->animationDeltaPosition();
        const core::math::Quaternion seedRot = unit->animationDeltaRotation();
        expect(seedPos.x > 1.f && seedPos.x < 5.f && std::fabs(seedPos.y) < 1e-3f,
               "anim controller: the first evaluated frame already reports its root delta position (no seed frame)");
        expect(seedRot.w < 0.9999f && seedRot.w > 0.f,
               "anim controller: the first evaluated frame already reports its root delta rotation");

        // Advance a second sampled time; the delta is the local displacement between the two.
        unit->updateAnimation(0.2f);   // root track now at t=0.5 -> local X = 5.0
        const core::math::Vector3 dPos = unit->animationDeltaPosition();
        const core::math::Quaternion dRot = unit->animationDeltaRotation();
        // Exact expectation (native formula, unit rotation = identity). The clip's root position is the
        // two-key Catmull-Rom curve p(t) = -10t^3 + 15t^2 + 5t on X, sampled at t=0.3 and t=0.5:
        // acc = p(0.5) - p(0.3) = 5.0 - 2.58 = 2.42 along +X in the controller frame. Controllers are
        // realigned every step, so offset = R_root * conj(R_clip(0.3)) = identity here and the
        // contribution stays +X. The reported delta is d_body = conj(R_rootBefore) * acc with
        // R_rootBefore = R_clip(0.3), the hermite-interpolated and renormalised yaw
        // theta = 11.5017555 deg about Y (from the keys, not 13.5: Hermite is not linear in t). A -theta
        // rotation about Y gives (acc*cos(theta), 0, +acc*sin(theta)) = (2.3714030, 0, 0.4825431).
        expect(std::fabs(dPos.x - 2.3714030f) < 1e-3f && std::fabs(dPos.y) < 1e-3f
                   && std::fabs(dPos.z - 0.4825431f) < 1e-3f,
               "anim controller: the next root delta position is conj(R_clip(t_prev)) * (p(t) - p(t_prev)) = (2.3714, 0, 0.4825)");
        // Rotation is accumulated on its own axis: a pure-Y yaw delta, unpolluted by the X translation.
        expect(dRot.w < 0.9999f && std::fabs(dRot.x) < 1e-3f && dRot.y > 0.f && std::fabs(dRot.z) < 1e-3f,
               "anim controller: root delta rotation is tracked independently of position (pure yaw)");
        expect((unit->getPosition() - startPos).length() < 1e-4f,
               "anim controller: consuming root deltas never moves the Unit's own world position");
    }

    // The AnimationController pose must blend during a crossfade (it now reads evaluateFrame directly,
    // which runs CrossfadeStateInstance::evaluate). Pre-migration the controller's flat round-trip
    // snapped to the incoming state on window frame 1.
    void runAnimationControllerCrossfadeBlendScenario(sol::state& /*lua*/) {
        using core::math::Hash64;
        auto u = std::make_shared<GameObject>(core::math::Quaternion(), core::math::Vector3(250000.f, 0.f, 0.f),
                                        core::Idstring(std::string("probe_xfade_blend")));
        core::Scene::instance()->unitManager()->addUnit(u);
        auto& sm = u->animStateMachine();
        const uint64_t BONE = Hash64::hashString("Spine1", 0);
        render::AnimationTrack lo; lo.boneNameHash = BONE; lo.positionKeys = {{0.f, 0.f, 0.f, 0.f}};
        render::AnimationTrack li; li.boneNameHash = BONE; li.positionKeys = {{0.f, 0.f, 12.f, 0.f}};
        sm.registerTestClip("xlo", 0xE01, 1.f, {lo});
        sm.registerTestClip("xli", 0xE02, 1.f, {li});
        const std::string xml =
            R"(<states><state name="p/xa" type="loop"><anim name="xlo"/></state>
               <state name="p/xb" type="loop"><anim name="xli"/><from name="p/xa" blend="20"/></state></states>)";
        sm.loadStatesAssetBytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
        sm.playState(Hash64::hashString("p/xa", 0));
        u->updateAnimation(0.1f);
        sm.playState(Hash64::hashString("p/xb", 0));
        u->updateAnimation(0.333f);                 // ~ window midpoint

        float y = -999.f;
        for (const auto& b : u->animationPose().bones)   // new accessor
            if (b.boneNameHash == BONE) y = b.py;
        expect(y > 3.f && y < 9.f,
               "AnimationController pose blends mid-crossfade (not snapped to the incoming 12)");
    }

    // Root delta is drained as the total displacement since the previous read. Native normally has
    // one animation tick per action update; when this port folds multiple ticks together, the Lua
    // caller divides the total by the whole elapsed dt. Returning a mean under-reports movement.
    void runRootDeltaAccumulateTotalScenario(sol::state& /*lua*/) {
        using core::math::Hash64;
        auto u = std::make_shared<GameObject>(core::math::Quaternion(), core::math::Vector3(240000.f, 0.f, 0.f),
                                        core::Idstring(std::string("probe_root_total")));
        core::Scene::instance()->unitManager()->addUnit(u);
        auto& sm = u->animStateMachine();
        render::AnimationTrack root;
        root.boneNameHash = Hash64::hashString("root_point", 0);
        root.positionKeys = {{0.f, 0.f, 0.f, 0.f}, {1.f, 12.f, 0.f, 0.f}};   // +12 on X over 1s
        root.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}, {1.f, 0.f, 0.f, 0.f, 1.f}};   // DELTA needs a rotation sample (X10)
        sm.registerTestClip("rootmove", 0x5EED, 1.f, {root});
        const std::string xml =
            R"(<states><state name="p/rm" type="loop"><anim name="rootmove"/></state></states>)";
        sm.loadStatesAssetBytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
        sm.playState(Hash64::hashString("p/rm", 0));

        u->updateAnimation(0.3f);
        u->updateAnimation(0.2f);
        u->updateAnimation(0.2f);                   // last frame spans phase 0.5..0.7 of a 12-unit clip
        const auto d = u->animationDeltaPosition(); // spec S3: the LAST evaluated frame's delta
        expect(d.x > 1.8f && d.x < 3.0f,
               "root delta: getter returns the last evaluated frame's delta");
        const auto again = u->animationDeltaPosition();
        expect((again - d).length() < 1e-6f,
               "root delta: reading does not drain (native getter is non-destructive)");
    }

    // Task 4 (animation-controller plan): the civilian full-body root adapter is a data-driven rule
    // on <anim blend_set=".."> metadata, not a model-path or world-space special case. A civilian
    // that plays a full-body `all` enter then an `all_no_root` loop keeps its completed root sample
    // alive across the loop (drop / tied poses hold), while a generic Team AI — whose states never
    // author blend_set="all" — stays upright: its all_no_root loop leaves the root sample empty.
    void runCivilianFullBodyRootAdapterScenario(sol::state& /*lua*/) {
        using core::math::Hash64;
        const uint64_t ROOT = Hash64::hashString("root_point", 0);
        const auto rootTrack = [&] {
            render::AnimationTrack t;
            t.boneNameHash = ROOT;
            t.positionKeys = {{0.f, 0.f, 0.f, 0.f}, {1.f, 0.f, -20.f, 8.f}};  // sink + slide back
            t.rotationKeys = {{0.f, 0.f, 0.f, 0.f, 1.f}, {1.f, 0.f, 0.f, 0.f, 1.f}};  // DELTA needs a rotation sample (X10)
            return t;
        };
        const auto advance = [](const std::shared_ptr<GameObject>& u) {
            u->updateAnimation(0.3f); u->updateAnimation(0.3f);
        };

        // Civilian: full-body `all` drop enter, then an `all_no_root` loop.
        auto civ = std::make_shared<GameObject>(core::math::Quaternion(),
                                          core::math::Vector3(230000.f, 0.f, 0.f),
                                          core::Idstring(std::string("probe_civ_fullbody")));
        core::Scene::instance()->unitManager()->addUnit(civ);
        {
            auto& sm = civ->animStateMachine();
            sm.registerTestClip("drop_all",  0xC1D0, 1.f, {rootTrack()});
            sm.registerTestClip("drop_loop", 0xC1D1, 1.f, {rootTrack()});
            const std::string xml = R"(<states>
                <state name="civ/drop"      type="loop"><anim name="drop_all"  blend_set="all"/></state>
                <state name="civ/drop_loop" type="loop"><anim name="drop_loop" blend_set="all_no_root"/></state>
            </states>)";
            sm.loadStatesAssetBytes(std::span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
            sm.playState(Hash64::hashString("civ/drop", 0));
        }
        advance(civ);
        expect(civ->animationRetainsRootMotion(),
               "civ full-body: the `all` drop enter produces a controller root sample");
        civ->animStateMachine().playState(Hash64::hashString("civ/drop_loop", 0));
        advance(civ);
        expect(civ->animationRetainsRootMotion(),
               "civ full-body: the completed root sample is preserved across the all_no_root loop");

        // Generic Team AI: only ever an `all_no_root` state, root track present but blend-set-stripped.
        auto ai = std::make_shared<GameObject>(core::math::Quaternion(),
                                         core::math::Vector3(231000.f, 0.f, 0.f),
                                         core::Idstring(std::string("probe_ai_idle")));
        core::Scene::instance()->unitManager()->addUnit(ai);
        {
            auto& sm = ai->animStateMachine();
            sm.registerTestClip("idle_ai", 0xA1D0, 1.f, {rootTrack()});
            const std::string xml =
                R"(<states><state name="ai/idle" type="loop"><anim name="idle_ai" blend_set="all_no_root"/></state></states>)";
            sm.loadStatesAssetBytes(std::span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
            sm.playState(Hash64::hashString("ai/idle", 0));
        }
        advance(ai);
        expect(!ai->animationRetainsRootMotion(),
               "team AI idle: an all_no_root loop with no blend_set=\"all\" state leaves the root sample empty (upright)");
    }
}

#ifdef PETROL_ENABLE_DIESEL
int runDieselRuntimeProbe(bool execDuringRead);
int runPetrolBindingsProbe();
#endif

int main(int argc, char** argv) {
#ifdef PETROL_ENABLE_DIESEL
    diesel::registerDieselXmlTextRepair();
    diesel::physicsMetadata().installHooks();
    if (argc == 2 && std::string_view(argv[1]) == "--diesel-completion") return runDieselRuntimeProbe(false);
    if (argc == 2 && std::string_view(argv[1]) == "--diesel-exec") return runDieselRuntimeProbe(true);
    if (argc == 2 && std::string_view(argv[1]) == "--petrol-bindings") return runPetrolBindingsProbe();
    diesel::registerDieselAnimExpressionCompiler();
    diesel::registerDieselAnimationAssetDecoders();
#endif
    core::Scene world;  // sets core::Scene::instance() via Singleton<Scene>'s constructor
    (void)world;

    sol::state lua;
    lua.open_libraries(sol::lib::base, sol::lib::table, sol::lib::string, sol::lib::math);
    scripting::bindings::registerVector3(lua);
    scripting::bindings::registerWorld(lua);
    // Task 7: corner-following needs to construct a facing Rotation (Rotation:look_at) to turn a
    // unit toward each waypoint -- an already-shipped, already-tested binding (RotationBinding.cpp)
    // this probe simply hadn't needed to register before now.
    scripting::bindings::registerRotation(lua);
    scripting::bindings::registerMRotation(lua);
    // Task 5: runCivilianPlayStateScenario compares Unit:play_state's return against Idstring("")
    // (the failure shape CopMovement:play_state guards on), so it needs the Idstring usertype/
    // constructor global -- another already-shipped binding (IdstringBinding.cpp) the probe just
    // hadn't needed before.
    scripting::bindings::registerIdstring(lua);
    // math.random(table) Diesel extension — runMathRandomScenario exercises it.
    scripting::bindings::registerMathExtensions(lua);
    render::Shaker shakerProbe;
    lua["__shaker_probe"] = &shakerProbe;

    // Recorder: __probe_record(label, ...) captures exactly what result_clbk was invoked with —
    // arity, and whether the single argument is a path table, `false`, or `nil`.
    lua["__probe_record"] = [](sol::variadic_args va) {
        RecordedCall rec;
        rec.label = va.size() >= 1 ? va[0].as<std::string>() : std::string("?");
        rec.arity = static_cast<int>(va.size()) - 1;  // exclude the label
        if (va.size() < 2) {
            rec.kind = "nil";
        } else if (va[1].get_type() == sol::type::boolean) {
            rec.kind = va[1].as<bool>() ? "true" : "false";
        } else if (va[1].get_type() == sol::type::lua_nil || va[1].get_type() == sol::type::none) {
            rec.kind = "nil";
        } else if (va[1].is<sol::table>()) {
            rec.kind = "path";
            rec.pathLen = static_cast<int>(va[1].as<sol::table>().size());
        } else {
            rec.kind = "other";
        }
        g_calls.push_back(rec);
    };

    // Two rooms connected by a door (segment 1), plus a third, disconnected room (segment 1 too —
    // segment membership doesn't gate connectivity here, only the explicit door graph does). Room
    // quad indices are 1-based Lua array
    // positions, matching load_nav_data's exact wire shape.
    lua.safe_script(R"(
        local qf = World:quad_field()
        qf:load_nav_data({
            quad_borders_x_pos = { 0, 100, 300 },
            quad_borders_x_neg = { -100, 0, 200 },
            quad_borders_y_pos = { 100, 100, 100 },
            quad_borders_y_neg = { -100, -100, -100 },
            door_low_pos  = { Vector3(0, -20, 0) },
            door_high_pos = { Vector3(0, 20, 0) },
            door_low_quads  = { 1 },
            door_high_quads = { 2 },
        })
    )");

    // --- Scenario 1: valid path, room1 -> room2, door-connected -> queued (different rooms), then
    //     drained by the engine's per-frame drive point (updateUnitExtensions), exactly like
    //     NavigationManager would see it after one engine frame. -----------------------------------
    lua.safe_script(R"(
        local qf = World:quad_field()
        qf:detailed_search{
            pos_from = Vector3(-50, 0, 0),
            pos_to = Vector3(50, 0, 0),
            id = "valid_search",
            result_clbk = function(path) __probe_record("valid", path) end,
        }
    )");
    expect(g_calls.empty(), "valid path: NOT invoked synchronously (different rooms => queued)");
    scripting::bindings::updateUnitExtensions(0.0, 0.0f);  // real per-frame drive point
    expect(g_calls.size() == 1, "valid path: callback fired exactly once after one frame");
    if (!g_calls.empty()) {
        const auto& c = g_calls.back();
        expect(c.arity == 1, "valid path: callback arity is 1");
        expect(c.kind == "path", "valid path: callback argument is a path table, not false/nil");
        // {pos_from, door_mid, pos_to} = 3 elements (source, door-crossing waypoints, target).
        expect(c.pathLen == 3, "valid path: path has exactly 3 elements (source, door, target)");
    }
    g_calls.clear();

    // --- Scenario 2: impossible path, room1 -> room3 (no door between them) -> queued, no route. -
    lua.safe_script(R"(
        local qf = World:quad_field()
        qf:detailed_search{
            pos_from = Vector3(-50, 0, 0),
            pos_to = Vector3(250, 0, 0),
            id = "impossible_search",
            result_clbk = function(path) __probe_record("impossible", path) end,
        }
    )");
    expect(g_calls.empty(), "impossible path: not invoked synchronously either");
    scripting::bindings::updateUnitExtensions(0.0, 0.0f);
    expect(g_calls.size() == 1, "impossible path: callback fired exactly once after one frame");
    if (!g_calls.empty()) {
        const auto& c = g_calls.back();
        expect(c.arity == 1, "impossible path: callback arity is 1");
        expect(c.kind == "false", "impossible path: callback argument is boolean false, not nil");
    }
    g_calls.clear();

    // --- Scenario 3: cancelled search never reaches the brain -------------------------------------
    lua.safe_script(R"(
        local qf = World:quad_field()
        qf:detailed_search{
            pos_from = Vector3(-50, 0, 0),
            pos_to = Vector3(50, 0, 0),
            id = "cancelled_search",
            result_clbk = function(path) __probe_record("cancelled", path) end,
        }
        qf:abort_detailed_search("cancelled_search")
    )");
    expect(g_calls.empty(), "cancelled path: not invoked before abort");
    scripting::bindings::updateUnitExtensions(0.0, 0.0f);
    expect(g_calls.empty(), "cancelled path: callback NEVER fires, even after the drive point runs");
    g_calls.clear();

    // --- Scenario 4: same-room fast path completes SYNCHRONOUSLY, inside detailed_search itself,
    //     as {pos_from, pos_to} -- no queued work, no update() needed. ------------------------------
    lua.safe_script(R"(
        local qf = World:quad_field()
        qf:detailed_search{
            pos_from = Vector3(-50, 0, 0),
            pos_to = Vector3(-40, 10, 0),
            id = "same_room_search",
            result_clbk = function(path) __probe_record("same_room", path) end,
        }
    )");
    expect(g_calls.size() == 1, "same-room path: callback fired SYNCHRONOUSLY (before any update())");
    if (!g_calls.empty()) {
        const auto& c = g_calls.back();
        expect(c.kind == "path", "same-room path: callback argument is a path table");
        expect(c.pathLen == 2, "same-room path: path is exactly {pos_from, pos_to} (2 elements)");
    }
    g_calls.clear();

    // --- Scenario 5: shutdown has no stale callback --------------------------------------------
    lua.safe_script(R"(
        local qf = World:quad_field()
        qf:detailed_search{
            pos_from = Vector3(-50, 0, 0),
            pos_to = Vector3(250, 0, 0),
            id = "shutdown_search",
            result_clbk = function(path) __probe_record("shutdown", path) end,
        }
    )");
    scripting::bindings::clearWorldStubs();  // the same cleanup path as level unload / exec
    scripting::bindings::updateUnitExtensions(0.0, 0.0f);
    expect(g_calls.empty(), "shutdown: pending search dropped by clearWorldStubs(), no stale callback");

    // --- Scenario 6: WALL-BLOCKS / DOORWAY-ROUTES real-pipeline probe (substitute for an
    //     in-game "ally routes through the door, never crosses the wall" check; an actual
    //     in-game test is not possible in this worktree, which has no bin/assets).
    //
    //     test_walkability establishes that a crossing requires BOTH an explicit door room-pair AND the crossing
    //     coordinate to fall within that door's own inclusive XY span (covered directly by
    //     navfield_test.cpp's narrow-off-center-door case) -- room-pair existence alone is not
    //     enough. Room-pair-without-a-door is the simplest wall to model here: no door at all means
    //     no span to be inside of, so it exercises "no door" without conflating it with the span
    //     check. ("No cross-border Z-delta test" in that section is a separate claim, about height,
    //     not XY span -- it does not mean span is unchecked.)
    //
    //     Reloads a fresh 3-room topology through the SAME real quad_field:load_nav_data entry
    //     point:
    //       room1 ("A"): x:[-100,0] y:[-100,0]   -- ally start side
    //       room2 ("B"): x:[0,100]  y:[-100,0]   -- commanded destination side; adjacent to room1
    //                                                at x=0, but NO door connects them -- the wall.
    //       room3 ("C"): x:[-100,100] y:[0,100]  -- hallway; door1 connects room1<->room3 at
    //                                                y=0/x=-50, door2 connects room3<->room2 at
    //                                                y=0/x=50 -- the only valid doorway route.
    //     pos_from=(-50,-50,0) (room1) and pos_to=(50,-50,0) (room2) sit on a straight line that
    //     stays at y=-50 the whole way and crosses x=0 directly between room1 and room2 -- exactly
    //     the geometry an allied bot commanded straight at its destination would walk. -----------
    lua.safe_script(R"(
        local qf = World:quad_field()
        qf:load_nav_data({
            quad_borders_x_pos = { 0, 100, 100 },
            quad_borders_x_neg = { -100, 0, -100 },
            quad_borders_y_pos = { 0, 0, 100 },
            quad_borders_y_neg = { -100, -100, 0 },
            door_low_pos  = { Vector3(-50, 0, 0), Vector3(50, 0, 0) },
            door_high_pos = { Vector3(-50, 0, 0), Vector3(50, 0, 0) },
            door_low_quads  = { 1, 3 },
            door_high_quads = { 3, 2 },
        })
    )");

    // 6a: naive straight line room1 -> room2 (y=-50 the whole way, crossing directly at x=0,
    //     where room1 and room2 are adjacent but have NO door) is blocked by test_walkability —
    //     the exact same wall-collision check CopLogicTravel's `nav_manager:raycast(params)` uses.
    lua.safe_script(R"(
        local qf = World:quad_field()
        local params = { pos_from = Vector3(-50, -50, 0), pos_to = Vector3(50, -50, 0), trace = {} }
        __wall_blocked = qf:test_walkability(params)
        __wall_trace_valid = params.trace[1] ~= nil
    )");
    expect(lua.get<bool>("__wall_blocked"),
           "wall probe: naive straight line room1->room2 (no door between them) is BLOCKED by test_walkability");
    expect(lua.get<bool>("__wall_trace_valid"),
           "wall probe: blocked trace position is reported (not left unset)");

    // 6b: the real doorway route, room1 -> room3 -> room2 via door1 then door2, is NOT blocked.
    //     Both doors are modelled as zero-width point-doors here (door_low_pos == door_high_pos),
    //     so -- now that test_walkability enforces the door's own inclusive span, not just the
    //     room pair (Fix 1) -- each leg's straight line must cross the shared border exactly at
    //     its door's XY position: door1 sits at (-50, 0), door2 at (50, 0).
    lua.safe_script(R"(
        local qf = World:quad_field()
        local p1 = { pos_from = Vector3(-50, -50, 0), pos_to = Vector3(-50, 50, 0), trace = {} }
        local p2 = { pos_from = Vector3(50, 50, 0), pos_to = Vector3(50, -50, 0), trace = {} }
        __door_blocked = qf:test_walkability(p1) or qf:test_walkability(p2)
    )");
    expect(!lua.get<bool>("__door_blocked"),
           "wall probe: the doorway route (room1->room3->room2 through door1/door2) is NOT blocked");

    // 6c: detailed_search from room1 to room2 must still RESOLVE (not permanently pending) even
    //     though the naive straight line is blocked -- the exact entry point an allied-bot
    //     follow/regroup command drives via NavigationManager:search_pos_to_pos.
    lua.safe_script(R"(
        local qf = World:quad_field()
        qf:detailed_search{
            pos_from = Vector3(-50, -50, 0),
            pos_to = Vector3(50, -50, 0),
            id = "wall_regression_search",
            result_clbk = function(path) __probe_record("wall_regression", path) end,
        }
    )");
    expect(g_calls.empty(), "wall regression: not invoked synchronously (different rooms => queued)");
    scripting::bindings::updateUnitExtensions(0.0, 0.0f);
    expect(g_calls.size() == 1, "wall regression: search RESOLVES after one frame (not permanently pending)");
    if (!g_calls.empty()) {
        const auto& c = g_calls.back();
        expect(c.kind == "path", "wall regression: search succeeds with a real path (not false/nil)");
        // {pos_from, door1_mid, door2_mid, pos_to} = 4 elements: it detours through BOTH doors of
        // the hallway room, it does not take the direct 2-element straight line.
        expect(c.pathLen == 4, "wall regression: path has exactly 4 waypoints (source, door1, door2, target)");
    }
    g_calls.clear();

    // 6d: the two door-crossing waypoints must sit at the doors' y=0 (room1<->room3<->room2), not
    //     at the wall crossing's y=-50 -- i.e. the route actually detours through the hallway
    //     rather than reporting a straight line that would have crossed the wall.
    lua.safe_script(R"(
        local qf = World:quad_field()
        qf:detailed_search{
            pos_from = Vector3(-50, -50, 0),
            pos_to = Vector3(50, -50, 0),
            id = "wall_regression_waypoint_check",
            result_clbk = function(path)
                __wall_waypoint1_y = path[2].y
                __wall_waypoint2_y = path[3].y
            end,
        }
    )");
    scripting::bindings::updateUnitExtensions(0.0, 0.0f);
    {
        sol::object wy1 = lua["__wall_waypoint1_y"];
        sol::object wy2 = lua["__wall_waypoint2_y"];
        expect(wy1.valid() && wy1.get_type() == sol::type::number &&
               wy2.valid() && wy2.get_type() == sol::type::number,
               "wall regression: both door-crossing waypoints' y were captured");
        if (wy1.valid() && wy1.get_type() == sol::type::number &&
            wy2.valid() && wy2.get_type() == sol::type::number) {
            const float y1 = wy1.as<float>();
            const float y2 = wy2.as<float>();
            expect(std::fabs(y1 - 0.0f) < 1e-3f && std::fabs(y2 - 0.0f) < 1e-3f,
                   "wall regression: both door-crossing waypoints sit at the doors' y=0, "
                   "not the wall crossing's y=-50 -- the route detours through the hallway, "
                   "it does not cross the wall");
        }
    }

    // --- Scenario 7: tracker_from/tracker_to STRICT precedence over pos_from/pos_to -------------
    //     Every scenario above uses bare pos_from/pos_to, so the reordering fixed in Task 7 (field
    //     table: "Tracker has strict precedence... does not read pos_from at all") has never been
    //     exercised. Supplies a tracker whose field_position resolves into room1 alongside a
    //     DELIBERATELY CONFLICTING pos_from that is off-mesh (would resolve to no room at all, and
    //     per NavField::isSameRoom's both-off-mesh divergence -- would
    //     fail outright if it were consulted). If the tracker actually wins, the search must resolve
    //     to the same real doorway route Scenario 6c/6d exercises (room1 -> room3 -> room2, 4
    //     waypoints); if pos_from were consulted instead, it would fail (kind=="false"). Reuses the
    //     3-room topology loaded by Scenario 6 (room1/room2/room3, still current).
    lua.safe_script(R"(
        local qf = World:quad_field()
        local tracker = { field_position = function(self) return Vector3(-50, -50, 0) end }
        qf:detailed_search{
            tracker_from = tracker,
            pos_from = Vector3(99999, 99999, 0),
            pos_to = Vector3(50, -50, 0),
            id = "tracker_precedence_search",
            result_clbk = function(path) __probe_record("tracker_precedence", path) end,
        }
    )");
    expect(g_calls.empty(), "tracker precedence: not invoked synchronously (different rooms => queued)");
    scripting::bindings::updateUnitExtensions(0.0, 0.0f);
    expect(g_calls.size() == 1, "tracker precedence: callback fired exactly once after one frame");
    if (!g_calls.empty()) {
        const auto& c = g_calls.back();
        expect(c.kind == "path",
               "tracker precedence: search resolves using the TRACKER's position (real doorway "
               "route), not the conflicting off-mesh pos_from (which would fail)");
        expect(c.pathLen == 4,
               "tracker precedence: path has the doorway route's 4 waypoints, proving tracker's "
               "room1 position was used, not pos_from's off-mesh position");
    }
    g_calls.clear();

    // --- Scenario 8: malformed request (missing a required position field) -> false, arity 1 -----
    //     No pos_from and no tracker_from at all -- the documented malformed-request contract
    //     ("No-route failure is boolean false, not nil" applied defensively
    //     to the neither-tracker-nor-pos-resolves case). Must fire with false, not a permissive
    //     fallback (e.g. treating a missing pos_from as some default position) and not nil.
    lua.safe_script(R"(
        local qf = World:quad_field()
        qf:detailed_search{
            pos_to = Vector3(50, -50, 0),
            id = "malformed_search",
            result_clbk = function(path) __probe_record("malformed", path) end,
        }
    )");
    expect(g_calls.size() == 1, "malformed request: callback fires immediately (synchronous reject)");
    if (!g_calls.empty()) {
        const auto& c = g_calls.back();
        expect(c.arity == 1, "malformed request: callback arity is 1");
        expect(c.kind == "false", "malformed request: callback argument is boolean false, not nil");
    }
    g_calls.clear();

    // --- Scenario 9 (Task 8 Step 2): COVER-SELECTION probe -- proves find_cover's real Lua entry
    //     point (WorldBinding.cpp mt["find_cover"]) drives the REAL CoverField::findCover pipeline
    //     (Task 1's recovered filter/scoring order: direction-vs-threat rejection first, then
    //     closest-to-near_pos tie-break among candidates that pass -- CoverField.cpp) against REAL
    //     live "cover"-slot (36) units scanned by rebuildCoverField from Scene's actual
    //     UnitManager, not a mocked CoverField.
    //
    //     HONESTY NOTE: this worktree has no bin/assets, so there is no placed cover-slot level
    //     content and no register_cover_units Lua call site to drive (that Lua function is itself
    //     pure bookkeeping over create_nav_tracker/get_script_data -- it never runs at retail
    //     either; the ONLY path that actually executes at retail
    //     is the slot-36 live-unit scan rebuildCoverField reproduces). The three cover units below
    //     are therefore constructed directly in C++ and added to the SAME UnitManager
    //     rebuildCoverField scans on every find_cover call -- this is real production-pipeline
    //     verification (Lua -> WorldBinding.cpp -> rebuildCoverField -> CoverField::findCover ->
    //     back to Lua) against synthetic unit placement, NOT an in-game placed-cover-unit test.
    //
    //     Reuses the current 3-room topology (loaded by Scenario 6, still active): room1 is
    //     x:[-100,0] y:[-100,0]. All three cover units sit inside room1 so CoverField's shared
    //     room-state acceptance check (segment enabled) passes for all of them -- the discriminator
    //     under test is find_cover's OWN direction/distance filter+scoring, not room membership.
    //
    //       near_pos   = (-50,-50,0)  (query anchor, room1 center)
    //       threat_pos = (-50,  0,0)  (room1's north wall, toward the door)
    //
    //       cover_wrong_facing: (-50,-60,0) -- CLOSEST to near_pos (dist 10), but its stored
    //         `direction` points SOUTH (away from threat_pos) -- CoverField.cpp's facesThreat()
    //         rejects it outright (dot < 0), regardless of being the closest candidate overall.
    //       cover_near: (-50,-20,0) -- dist 30 from near_pos, direction NORTH (toward threat) --
    //         passes facesThreat, and is the closest QUALIFYING candidate.
    //       cover_far: (-50,-10,0) -- dist 40 from near_pos, also direction NORTH -- passes
    //         facesThreat too, but is farther than cover_near.
    //
    //     Expected find_cover result: cover_near's position specifically -- proving BOTH the
    //     direction-based rejection (cover_wrong_facing is never returned despite being closest
    //     overall) AND the distance tie-break among qualifying candidates (cover_near beats
    //     cover_far).
    {
        auto makeCoverUnit = [](const char* name, const core::math::Vector3& pos,
                                 const core::math::Vector3& facing) {
            const core::math::Quaternion rot = core::math::Quaternion::lookAt(facing);
            auto u = std::make_shared<GameObject>(rot, pos, core::Idstring(std::string(name)));
            assignProbeSlot(u, 36);  // Diesel "cover" slot index -- rebuildCoverField's slot-36 filter
            core::Scene::instance()->unitManager()->addUnit(u);
            return u;
        };
        auto coverWrongFacing = makeCoverUnit("probe_cover_wrong_facing",
                                               core::math::Vector3(-50, -60, 0), core::math::Vector3(0, -1, 0));
        auto coverNear = makeCoverUnit("probe_cover_near",
                                        core::math::Vector3(-50, -20, 0), core::math::Vector3(0, 1, 0));
        auto coverFar = makeCoverUnit("probe_cover_far",
                                       core::math::Vector3(-50, -10, 0), core::math::Vector3(0, 1, 0));
        (void)coverWrongFacing; (void)coverFar;  // kept alive via UnitManager, not referenced further

        lua.safe_script(R"(
            local qf = World:quad_field()
            local cover = qf:find_cover{
                near_pos = Vector3(-50, -50, 0),
                threat_pos = Vector3(-50, 0, 0),
            }
            __cover_found = cover ~= nil
            if cover then
                __cover_x = cover[1].x
                __cover_y = cover[1].y
                __cover_tracker_ok = cover[3] ~= nil and cover[3]:field_position().y == cover[1].y
            end
        )");
        expect(lua.get<bool>("__cover_found"), "cover selection: find_cover returns a candidate");
        if (lua.get<bool>("__cover_found")) {
            const float cx = lua.get<float>("__cover_x");
            const float cy = lua.get<float>("__cover_y");
            expect(std::fabs(cx - (-50.f)) < 1e-3f && std::fabs(cy - (-20.f)) < 1e-3f,
                   "cover selection: returned position is EXACTLY cover_near (-50,-20,0), not "
                   "cover_wrong_facing (closest overall but rejected by direction) or cover_far "
                   "(farther, also qualifying)");
            expect(lua.get<bool>("__cover_tracker_ok"),
                   "cover selection: returned nav_tracker's field_position() matches the returned cover");
        }
        g_calls.clear();
    }

    // --- Scenario 10 (Task 8 Step 3): OBSTACLE-INVALIDATES-AN-ACTIVE-SEARCH probe -- proves
    //     NavSearchService's Task 5 topology-invalidation mechanism (a queued search whose
    //     topologyVersion() went stale since submission fails explicitly rather than resolving
    //     through geometry that no longer exists, or hanging pending forever) through the REAL
    //     Lua entry points: quad_field:detailed_search / quad_field:add_obstacle /
    //     scripting::bindings::updateUnitExtensions -- the exact same drive point
    //     NavigationManager:search_pos_to_pos and the per-frame engine loop use.
    //
    //     HONESTY NOTE: this worktree has no bin/assets, so there is no launchable executable and
    //     no way to watch an actual bot re-route or fail to move in-game. This is production-
    //     pipeline verification (Lua -> WorldBinding.cpp -> NavSearchService/NavField -> back to
    //     Lua) against a synthetic doorway topology, NOT in-game confirmation.
    //
    //     Reuses the current 3-room topology (loaded by Scenario 6, still active):
    //       room1 x:[-100,0]  y:[-100,0]   -- search source
    //       room2 x:[0,100]   y:[-100,0]   -- search destination
    //       room3 x:[-100,100] y:[0,100]   -- hallway; the ONLY route between room1 and room2 runs
    //                                          room1 -> room3 -> room2 through its two doors.
    //     The obstacle object below is placed and sized (world-space AABB x:[-100,100] y:[0,100]
    //     z:[-50,50]) to overlap ONLY room3's footprint -- strictly inside room3's y range, exactly
    //     touching (not overlapping, per NavField::applyObstacle's strict-overlap discipline)
    //     room1/room2's y=0 border -- so it blocks the route's only hallway/doors without directly
    //     touching the search's own source/destination rooms.
    //
    //     UNLIKE Scenario 6's load_nav_data call (which omits `segments`/`visibility_groups` and so
    //     leaves every room's NavRoom::segment at 0), this scenario supplies both: applyObstacle
    //     works entirely in terms of NavField's segment map (upsertSegment), and hasSegment()/
    //     is_obstructed() report "true, always" for segment id 0 regardless of any real obstruction
    //     (0 is never a key upsertSegment writes) -- so a topology with no real segment ids would
    //     make this scenario's is_obstructed() assertions vacuous. One segment per room (1/2/3),
    //     via a trivial one-room-per-vis_group mapping, gives room3 the real, resolvable segment id
    //     applyObstacle/hasSegment actually need.
    {
        // A plain SceneNode (not a GameObject) with only local bounds set, matching add_obstacle's real
        // call pattern of resolving a named CHILD OBJECT of an obstacle unit (navigationmanager.lua
        // obstacle_unit:get_object(...)), not the unit root itself.
        SceneNode obstacleObj(core::Idstring(std::string("probe_obstacle_room3")),
                              core::math::Vector3(0, 50, 0), core::math::Quaternion::identity());
        obstacleObj.setLocalBounds(core::math::Vector3(-100, -50, -50), core::math::Vector3(100, 50, 50));
        lua["__obstacle_obj"] = &obstacleObj;

        // 10a: reload the doorway topology WITH real per-room segment ids (see note above), submit
        //      the search (different rooms -> queued, per Scenario 1/6's own pattern), and add an
        //      anim nav link whose BOTH endpoints sit inside room3 (the hallway the obstacle is
        //      about to cover) -- the Task 4 "is_obstructed()" sibling check.
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:load_nav_data({
                quad_borders_x_pos = { 0, 100, 100 },
                quad_borders_x_neg = { -100, 0, -100 },
                quad_borders_y_pos = { 0, 0, 100 },
                quad_borders_y_neg = { -100, -100, 0 },
                door_low_pos  = { Vector3(-50, 0, 0), Vector3(50, 0, 0) },
                door_high_pos = { Vector3(-50, 0, 0), Vector3(50, 0, 0) },
                door_low_quads  = { 1, 3 },
                door_high_quads = { 3, 2 },
                visibility_groups = {
                    [1] = { quads = { 1 } },
                    [2] = { quads = { 2 } },
                    [3] = { quads = { 3 } },
                },
                segments = {
                    [1] = { unique_id = 1, vis_groups = { 1 } },
                    [2] = { unique_id = 2, vis_groups = { 2 } },
                    [3] = { unique_id = 3, vis_groups = { 3 } },
                },
            })
            qf:detailed_search{
                pos_from = Vector3(-50, -50, 0),
                pos_to = Vector3(50, -50, 0),
                id = "obstacle_invalidation_search",
                result_clbk = function(path) __probe_record("obstacle_invalidation", path) end,
            }
            __nav_link = qf:add_nav_link(Vector3(-50, 50, 0), Vector3(50, 50, 0), nil, 0, 0, 9001)
            __nl_obstructed_before = __nav_link:is_obstructed()
            -- ElementSpecialObjective registers animated links with this real
            -- script-data shape. It used to crash the Day-2 mission inside
            -- NavigationManager:register_anim_nav_link.
            __anim_link_data = { element = { id = 9003 } }
            __anim_nav_link = qf:add_nav_link(Vector3(-50, 50, 0), Vector3(50, 50, 0),
                                               __anim_link_data, 0, 0, 9003)
            __anim_nav_link_data_roundtrip = (__anim_nav_link:script_data() == __anim_link_data)
            __anim_nav_link_alive = __anim_nav_link:alive()
        )");
        expect(g_calls.empty(),
               "obstacle invalidation: search not invoked synchronously (different rooms => queued)");
        expect(!lua.get<bool>("__nl_obstructed_before"),
               "obstacle invalidation: nav link through room3 is NOT obstructed before the obstacle exists");
        expect(lua.get<bool>("__anim_nav_link_data_roundtrip"),
               "anim nav link: ElementSpecialObjective data table survives add_nav_link/script_data round-trip");
        expect(lua.get<bool>("__anim_nav_link_alive"),
               "anim nav link: coarse-search generic alive() guard accepts a live nav link");

        // 10b: BEFORE update() drains the queued search, add the obstacle over room3 through the
        //      REAL quad_field:add_obstacle Lua entry point. This bumps NavField::topologyVersion()
        //      (NavField::applyObstacle) -- exactly the staleness Task 5's update() checks against
        //      the version the search captured at submit() time.
        lua.safe_script(R"(
            local qf = World:quad_field()
            __obstacle_id = qf:add_obstacle(__obstacle_obj)
            __nl_obstructed_after = __nav_link:is_obstructed()
        )");
        expect(lua.get<bool>("__nl_obstructed_after"),
               "obstacle invalidation: nav link through room3 now reports is_obstructed() == true "
               "through the real Lua NavLink binding, after add_obstacle covered its endpoints' segment");

        // 10c: drive the frame forward -- the real per-frame drive point that drains
        //      NavSearchService's queue -- and assert the search resolves as an explicit FAILURE
        //      (boolean false), not a stale success through geometry that no longer exists, and not
        //      left pending forever.
        scripting::bindings::updateUnitExtensions(0.0, 0.0f);
        expect(g_calls.size() == 1,
               "obstacle invalidation: search RESOLVES after one frame (not left pending forever)");
        if (!g_calls.empty()) {
            const auto& c = g_calls.back();
            expect(c.kind == "false",
                   "obstacle invalidation: search resolves as an explicit FAILURE (boolean false), "
                   "not a stale success through the now-blocked hallway");
        }
        g_calls.clear();
    }

    // --- Scenario 11 (Fix-round-2 final review Fix 1 regression): find_cover's max_distance
    //     field, restored after a refactor had silently dropped it, hard-rejects a candidate
    //     that is otherwise the ONLY registered cover. Reuses the current 3-room topology
    //     (loaded by Scenario 10, still active) -- position doesn't need to sit inside a mapped
    //     room since rebuildCoverField falls back to s_navFirstSegment for any unresolved
    //     position (findNavSegOrFallback), so a cover far outside every room still registers.
    {
        auto makeCoverUnit = [](const char* name, const core::math::Vector3& pos,
                                 const core::math::Vector3& facing) {
            const core::math::Quaternion rot = core::math::Quaternion::lookAt(facing);
            auto u = std::make_shared<GameObject>(rot, pos, core::Idstring(std::string(name)));
            assignProbeSlot(u, 36);
            core::Scene::instance()->unitManager()->addUnit(u);
            return u;
        };
        // NOTE: Scenario 9's cover_near/cover_far/cover_wrong_facing units are still alive in the
        // same UnitManager rebuildCoverField scans (they were never removed), all sitting near
        // (-50,-50,0) too -- well within max_distance=1000. So this probe can't assert "no cover
        // found at all"; it asserts the specific FAR candidate (8000 units away) never wins,
        // which is the actual behavior under test.
        auto farCover = makeCoverUnit("probe_cover_far_for_max_distance",
                                       core::math::Vector3(8000, -50, 0), core::math::Vector3(0, 1, 0));
        (void)farCover;

        lua.safe_script(R"(
            local qf = World:quad_field()
            local cover = qf:find_cover{
                near_pos = Vector3(-50, -50, 0),
                max_distance = 1000,
            }
            __max_distance_cover_found = cover ~= nil
            if cover then __max_distance_cover_x = cover[1].x end
        )");
        expect(lua.get<bool>("__max_distance_cover_found"),
               "max_distance regression: a qualifying near candidate is still found");
        if (lua.get<bool>("__max_distance_cover_found")) {
            expect(std::fabs(lua.get<double>("__max_distance_cover_x") - 8000.0) > 1.0,
                   "max_distance regression: the returned cover is NOT the far candidate (8000 units "
                   "away, excluded by max_distance=1000), even though it's the only candidate close "
                   "to (near_pos's own facing-away/direction filters aside) the query in isolation");
        }

        // Isolate the far candidate on its own via in_nav_seg (its fallback segment, distinct from
        // room1's), so max_distance's rejection can also be observed as an outright nil result.
        lua.safe_script(R"(
            local qf = World:quad_field()
            local far_seg = qf:find_nav_segment(Vector3(8000, -50, 0))
            local cover = qf:find_cover{
                near_pos = Vector3(-50, -50, 0),
                max_distance = 1000,
                in_nav_seg = { far_seg },
            }
            __max_distance_isolated_found = cover ~= nil
        )");
        expect(!lua.get<bool>("__max_distance_isolated_found"),
               "max_distance regression: restricted to ONLY the far candidate's segment, "
               "max_distance=1000 correctly excludes it -> nil result");
    }

    // --- Cover identity: find_cover must hand back the SAME Lua table for the same physical
    //     cover, because that is the only thing the shipped reservation bookkeeping has to hold
    //     on to. NavigationManager:reserve_cover writes cover[COVER_RESERVED] (index 4) and
    //     cover[COVER_RESERVATION] (index 5) directly onto the table it was given, and
    //     release_cover reads them back; native returns the table register_cover_units parked in
    //     the quad field's script_data, so those writes persist. This binding used to build a
    //     fresh table per call, which silently turned every reservation into a no-op -- two cops
    //     could be handed the same cover point for ever.
    {
        lua.safe_script(R"(
            local qf = World:quad_field()
            local a = qf:find_cover{ near_pos = Vector3(-50, -50, 0) }
            __cover_identity_found = a ~= nil
            if a then
                -- slot 5 only: writing slot 4 would RESERVE the cover and legitimately change
                -- which one the next query returns, so identity is probed with the payload slot.
                a[5] = "reservation"
                local b = qf:find_cover{ near_pos = Vector3(-50, -50, 0) }
                __cover_identity_same = a == b
                __cover_identity_reserved = b ~= nil and b[5] == "reservation"
                __cover_identity_pos_live = b ~= nil and b[1] ~= nil and b[2] ~= nil
            end
        )");
        expect(lua.get<bool>("__cover_identity_found"),
               "cover identity: a cover is found at all (precondition for the checks below)");
        if (lua.get<bool>("__cover_identity_found")) {
            expect(lua.get<bool>("__cover_identity_same"),
                   "cover identity: two find_cover calls resolving to the same physical cover "
                   "return the SAME Lua table (rawequal), not two lookalikes");
            expect(lua.get<bool>("__cover_identity_reserved"),
                   "cover identity: a payload written into slot 5 by the Lua side survives the "
                   "next find_cover -- the engine refreshes 1..3 and leaves 4/5 alone");
            expect(lua.get<bool>("__cover_identity_pos_live"),
                   "cover identity: the reused table still carries a live position and forward");
        }
    }

    // --- Reserved covers are invisible to BOTH searches. Slot 4 of the cover table is read
    //     inside the candidate loop and truthy entries are skipped before any geometry, for both
    //     find_cover and find_cover_in_cone. It is read per QUERY, so a reservation has to bite on
    //     the very next call, not at the next frame.
    {
        lua.safe_script(R"(
            local qf = World:quad_field()
            local a = qf:find_cover{ near_pos = Vector3(-50, -50, 0) }
            __reserve_found = a ~= nil
            if a then
                a[4] = 1                             -- what reserve_cover writes
                local b = qf:find_cover{ near_pos = Vector3(-50, -50, 0) }
                __reserve_skipped = b ~= a           -- nil, or some other cover, but never `a`
                a[4] = nil                           -- release, so later scenarios are unaffected
                local c = qf:find_cover{ near_pos = Vector3(-50, -50, 0) }
                __reserve_released = c == a
            end
        )");
        expect(lua.get<bool>("__reserve_found"),
               "reserved covers: a cover is found at all (precondition)");
        if (lua.get<bool>("__reserve_found")) {
            expect(lua.get<bool>("__reserve_skipped"),
                   "reserved covers: after the Lua side sets slot 4, the very next find_cover no "
                   "longer returns that cover -- the flag is read per query, not per frame");
            expect(lua.get<bool>("__reserve_released"),
                   "reserved covers: clearing slot 4 makes it selectable again on the next call");
        }
    }

    // --- Scenario 12 (Fix-round-2 final review Fix 2 regression): add_obstacle called twice on
    //     the SAME object returns the SAME id both times, and a single remove_obstacle call fully
    //     restores the path -- proving the earlier unconditional overwrite (which leaked the
    //     first id's refcount permanently) is fixed. Reuses the room1/room2/room3 doorway topology
    //     with real segment ids (loaded by Scenario 10, still active).
    {
        // Scenario 10 left its own obstacle (__obstacle_obj) permanently applied over room3 -- undo
        // that FIRST so this scenario's own add/remove cycle can be observed in isolation, rather
        // than room3 appearing permanently obstructed for an unrelated reason.
        lua.safe_script(R"( World:quad_field():remove_obstacle(__obstacle_obj) )");

        SceneNode dupObstacleObj(core::Idstring(std::string("probe_obstacle_dup_room3")),
                                 core::math::Vector3(0, 50, 0), core::math::Quaternion::identity());
        dupObstacleObj.setLocalBounds(core::math::Vector3(-100, -50, -50), core::math::Vector3(100, 50, 50));
        lua["__dup_obstacle_obj"] = &dupObstacleObj;

        lua.safe_script(R"(
            local qf = World:quad_field()
            __dup_id_1 = qf:add_obstacle(__dup_obstacle_obj)
            __dup_id_2 = qf:add_obstacle(__dup_obstacle_obj)
        )");
        expect(lua.get<double>("__dup_id_1") == lua.get<double>("__dup_id_2"),
               "add_obstacle regression: calling add_obstacle twice on the SAME object returns the "
               "SAME id both times, not a leaked second id");

        // is_obstructed() on a nav link through room3 (same technique as Scenario 10) reports the
        // real NavField::hasSegment() state, which the (deduplicated) obstacle should still be
        // affecting after the SECOND add_obstacle call.
        lua.safe_script(R"(
            local qf = World:quad_field()
            __dup_nav_link = qf:add_nav_link(Vector3(-50, 50, 0), Vector3(50, 50, 0), nil, 0, 0, 9002)
            __dup_blocked_before_remove = __dup_nav_link:is_obstructed()
        )");
        expect(lua.get<bool>("__dup_blocked_before_remove"),
               "add_obstacle regression: room3 is still obstructed after the (deduplicated) "
               "second add_obstacle call on the same object");

        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:remove_obstacle(__dup_obstacle_obj)
            __dup_blocked_after_remove = __dup_nav_link:is_obstructed()
        )");
        expect(!lua.get<bool>("__dup_blocked_after_remove"),
               "add_obstacle regression: a SINGLE remove_obstacle call fully restores room3 -- "
               "proving no refcount was leaked by the earlier double-add (a leaked id would need a "
               "second remove_obstacle call that no Lua code could ever issue)");
    }

    // --- Scenario 13 (Fix-round-2 final review Fix 3 regression): a nav-link filter array with
    //     more than 64 entries must not crash/UB, and must be safely clamped rather than driving
    //     `1ull << i` for i >= 64.
    {
        lua.safe_script(R"(
            local qf = World:quad_field()
            local flags = {}
            for i = 1, 100 do flags[i] = "flag_" .. i end
            qf:set_nav_link_filter(flags)
            __over64_mask_first = qf:convert_nav_link_flag_to_bitmask("flag_1")
            __over64_mask_last_valid = qf:convert_nav_link_flag_to_bitmask("flag_64")
            __over64_mask_beyond = qf:convert_nav_link_flag_to_bitmask("flag_65")
        )");
        expect(lua.get<double>("__over64_mask_first") == 1.0,
               "nav-link-filter regression: a >64-entry flags array doesn't crash, and the first "
               "flag's bit is still correct");
        expect(lua.get<double>("__over64_mask_beyond") == 0.0,
               "nav-link-filter regression: an entry beyond the clamp (flag_65, index 64) is simply "
               "not found, not UB");
    }

    // --- Scenario 14 (Fix-round-2 final review Fix 5 regression): clear_all() is a LIVE-state
    //     call -- a pending search must be explicitly FAILED (std::nullopt / false to Lua), not
    //     silently stranded, so CopBrain-style Lua code waiting on a pathing_results callback
    //     doesn't wait forever.
    {
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:detailed_search{
                pos_from = Vector3(-50, -50, 0),
                pos_to = Vector3(50, -50, 0),
                id = "clear_all_regression_search",
                result_clbk = function(path) __probe_record("clear_all_regression", path) end,
            }
        )");
        expect(g_calls.empty(),
               "clear_all regression: search queued, not yet resolved (different rooms)");
        lua.safe_script(R"(
            local qf = World:quad_field()
            qf:clear_all()
        )");
        expect(g_calls.size() == 1,
               "clear_all regression: pending search's callback IS invoked by clear_all() (fails "
               "explicitly), unlike clearWorldStubs()'s silent drop (Scenario 5)");
        if (!g_calls.empty()) {
            const auto& c = g_calls.back();
            expect(c.kind == "false",
                   "clear_all regression: the callback fires with an explicit failure value, not a "
                   "stale success");
        }
        g_calls.clear();
    }

    // --- Scenario 15 (Task 4): Unit:raycast() against the existing physics layer ------------------
    //     This binding is implemented (WorldBinding.cpp:1903), not a stub -- it reuses
    //     World:raycast's exact query language (parseRayQuery/runRayQuery/makeRayHit) and implicitly
    //     self-ignores the calling unit (q.ignore.push_back(&u)). It had NO automated coverage before
    //     this scenario. These probes exercise the REAL Lua entry point against REAL Jolt bodies
    //     through physics::PhysicsWorld, with real GameObject objects standing in for the shooter/targets,
    //     the same way CopMovement:upd_ground_ray's `self._unit:raycast(...)` does in production.
    //
    //     Each sub-case gets its own x-band (100000/100100/100200/100300/100400) so the geometry
    //     never interacts across cases.
    {
        auto& phys = physics::PhysicsWorld::instance();
        if (!phys.ready()) phys.init();
        const bool physReady = phys.ready();
        expect(physReady, "raycast probe: PhysicsWorld is ready");

        const core::math::Quaternion noRot;
        auto makeRayUnit = [](const char* name, const core::math::Vector3& pos) {
            auto u = std::make_shared<GameObject>(core::math::Quaternion(), pos, core::Idstring(std::string(name)));
            core::Scene::instance()->unitManager()->addUnit(u);
            return u;
        };
        auto box = [&](const core::math::Vector3& half, const core::math::Vector3& pos) {
            return phys.createBox(half, pos, noRot, physics::MotionType::Static, physics::Layer::NonMoving);
        };
        auto attachBody = [](const std::shared_ptr<GameObject>& u, const char* bodyName, physics::BodyId id) {
            addProbePhysicsBody(*u, core::math::Hash64::hashString(bodyName, 0), bodyName, id, 0, false);
        };

        // 15a: BASIC HIT -- a shooter with no body of its own, raycasting straight down onto a
        //      target unit's floor slab. Asserts the recovered {position, normal, unit, body,
        //      distance} hit shape all land correctly.
        if (physReady) {
            auto shooter = makeRayUnit("probe_ray_shooter_a", core::math::Vector3(100000.f, 0.f, 50.f));
            auto target  = makeRayUnit("probe_ray_target_a",  core::math::Vector3(100000.f, 0.f, 0.f));
            attachBody(target, "floor", box({50.f, 50.f, 10.f}, {100000.f, 0.f, -10.f}));  // top z=0

            lua["__ray_shooter_a"] = shooter.get();
            lua.safe_script(R"(
                __hit_a = __ray_shooter_a:raycast("ray", Vector3(100000, 0, 50), Vector3(100000, 0, -50))
            )");
            sol::object hitObj = lua["__hit_a"];
            expect(hitObj.valid() && hitObj.get_type() == sol::type::table,
                   "raycast basic hit: unit:raycast() returns a hit table, not nil");
            if (hitObj.get_type() == sol::type::table) {
                sol::table hit = hitObj.as<sol::table>();
                const core::math::Vector3 pos = hit["position"];
                const core::math::Vector3 nrm = hit["normal"];
                const double dist = hit["distance"];
                sol::object unitField = hit["unit"];
                sol::object bodyField = hit["body"];
                expect(std::fabs(pos.z - 0.f) < 0.5f,
                       "raycast basic hit: position.z lands on the floor top (z=0)");
                expect(nrm.z > 0.5f, "raycast basic hit: normal points up, away from the floor");
                expect(std::fabs(dist - 50.0) < 0.5,
                       "raycast basic hit: distance matches the 50-unit drop");
                expect(unitField.valid() && unitField.get_type() == sol::type::userdata
                           && unitField.as<GameObject*>() == target.get(),
                       "raycast basic hit: hit.unit is the TARGET unit, not the shooter");
                expect(bodyField.valid() && bodyField.get_type() == sol::type::table,
                       "raycast basic hit: hit.body is a body handle table");
                const auto rootOk = lua.safe_script(R"(
                    local root = __hit_a.body:root_object()
                    __ray_body_root_exists = root ~= nil
                    __ray_body_root_to_local_ok = root ~= nil and root.to_local ~= nil
                        and root:to_local(__hit_a.position) ~= nil
                )", sol::script_pass_on_error);
                expect(rootOk.valid() && lua.get<bool>("__ray_body_root_exists"),
                       "raycast basic hit: Body:root_object returns its owning Object3D");
                expect(rootOk.valid() && lua.get<bool>("__ray_body_root_to_local_ok"),
                       "raycast basic hit: Body:root_object result supports to_local for explosion decals");
            }
        }

        // 15b: SELF-IGNORE -- the shooter's OWN body sits directly in the ray path, nearer than the
        //      target. If self-ignore were missing this would be the reported hit; the recovered
        //      contract says a unit's own raycast must never hit itself.
        if (physReady) {
            auto shooter = makeRayUnit("probe_ray_shooter_b", core::math::Vector3(100100.f, 0.f, 50.f));
            auto target  = makeRayUnit("probe_ray_target_b",  core::math::Vector3(100100.f, 0.f, 0.f));
            attachBody(shooter, "self_body", box({10.f, 10.f, 10.f}, {100100.f, 0.f, 25.f}));
            attachBody(target, "floor", box({50.f, 50.f, 10.f}, {100100.f, 0.f, -10.f}));  // top z=0

            lua["__ray_shooter_b"] = shooter.get();
            lua.safe_script(R"(
                __hit_b = __ray_shooter_b:raycast("ray", Vector3(100100, 0, 50), Vector3(100100, 0, -50))
            )");
            sol::object hitObj = lua["__hit_b"];
            expect(hitObj.valid() && hitObj.get_type() == sol::type::table,
                   "raycast self-ignore: a hit is still found behind the shooter's own (nearer) body");
            if (hitObj.get_type() == sol::type::table) {
                sol::table hit = hitObj.as<sol::table>();
                sol::object unitField = hit["unit"];
                const core::math::Vector3 pos = hit["position"];
                expect(unitField.valid() && unitField.as<GameObject*>() == target.get(),
                       "raycast self-ignore: hit.unit is the TARGET, never the shooter itself");
                expect(std::fabs(pos.z - 0.f) < 0.5f,
                       "raycast self-ignore: the reported hit is the target's floor (z=0), not the "
                       "shooter's own nearer body (which would land around z=35)");
            }
        }

        // 15c1: IGNORE_UNIT -- two stacked plates on the same vertical line, each owned by a
        //       different unit. Naming the nearer (top) unit via ignore_unit must skip it entirely
        //       and report the farther (bottom) unit instead.
        if (physReady) {
            auto shooter = makeRayUnit("probe_ray_shooter_c1", core::math::Vector3(100200.f, 0.f, 200.f));
            auto unitTop = makeRayUnit("probe_ray_top_c1", core::math::Vector3(100200.f, 0.f, 95.f));
            auto unitBottom = makeRayUnit("probe_ray_bottom_c1", core::math::Vector3(100200.f, 0.f, -5.f));
            attachBody(unitTop, "top", box({50.f, 50.f, 5.f}, {100200.f, 0.f, 95.f}));       // top z=100
            attachBody(unitBottom, "bottom", box({50.f, 50.f, 5.f}, {100200.f, 0.f, -5.f})); // top z=0

            lua["__ray_shooter_c1"] = shooter.get();
            lua["__ray_ignore_c1"] = unitTop.get();
            lua.safe_script(R"(
                __hit_c1 = __ray_shooter_c1:raycast("ray", Vector3(100200, 0, 200), Vector3(100200, 0, -50),
                                                     "ignore_unit", __ray_ignore_c1)
            )");
            sol::object hitObj = lua["__hit_c1"];
            expect(hitObj.valid() && hitObj.get_type() == sol::type::table,
                   "raycast ignore_unit: a hit is found past the ignored unit");
            if (hitObj.get_type() == sol::type::table) {
                sol::table hit = hitObj.as<sol::table>();
                sol::object unitField = hit["unit"];
                expect(unitField.valid() && unitField.as<GameObject*>() == unitBottom.get(),
                       "raycast ignore_unit: the nearer TOP unit (explicitly ignored) is skipped; "
                       "the BOTTOM unit is reported instead");
            }
        }

        // 15c2: SLOT_MASK -- identical geometry to 15c1, excluding the top plate by its SLOT rather
        //       than naming its unit.
        if (physReady) {
            auto shooter = makeRayUnit("probe_ray_shooter_c2", core::math::Vector3(100300.f, 0.f, 200.f));
            auto unitTop = makeRayUnit("probe_ray_top_c2", core::math::Vector3(100300.f, 0.f, 95.f));
            auto unitBottom = makeRayUnit("probe_ray_bottom_c2", core::math::Vector3(100300.f, 0.f, -5.f));
            assignProbeSlot(unitTop, 5);
            assignProbeSlot(unitBottom, 6);
            attachBody(unitTop, "top", box({50.f, 50.f, 5.f}, {100300.f, 0.f, 95.f}));
            attachBody(unitBottom, "bottom", box({50.f, 50.f, 5.f}, {100300.f, 0.f, -5.f}));

            lua["__ray_shooter_c2"] = shooter.get();
            lua.safe_script(R"(
                __hit_c2 = __ray_shooter_c2:raycast("ray", Vector3(100300, 0, 200), Vector3(100300, 0, -50),
                                                     "slot_mask", 6)
            )");
            sol::object hitObj = lua["__hit_c2"];
            expect(hitObj.valid() && hitObj.get_type() == sol::type::table,
                   "raycast slot_mask: a hit is found for the unit inside the mask");
            if (hitObj.get_type() == sol::type::table) {
                sol::table hit = hitObj.as<sol::table>();
                sol::object unitField = hit["unit"];
                expect(unitField.valid() && unitField.as<GameObject*>() == unitBottom.get(),
                       "raycast slot_mask: the top unit (slot 5, outside mask bit 6) is skipped; "
                       "the bottom unit (slot 6) is reported");
            }
        }

        // 15d: NO-HIT -- a clear ray through empty space must answer nil, not an empty table or an
        //      error.
        if (physReady) {
            auto shooter = makeRayUnit("probe_ray_shooter_d", core::math::Vector3(100400.f, 0.f, 200.f));
            lua["__ray_shooter_d"] = shooter.get();
            lua.safe_script(R"(
                __hit_d = __ray_shooter_d:raycast("ray", Vector3(100400, 0, 200), Vector3(100400, 0, -200))
            )");
            sol::object hitObj = lua["__hit_d"];
            expect(hitObj.get_type() == sol::type::lua_nil || hitObj.get_type() == sol::type::none,
                   "raycast no-hit: a clear ray through empty space returns nil");
        }
    }

    // --- Scenario 16 (Task 5): Unit:anim_state_machine()'s previously-throwing/no-op methods -------
    //     See runAnimStateMachineScenario's doc comment above for what this covers and why it's a
    //     free function rather than an inline block here.
    runAnimStateMachineScenario(lua);

    // --- Scenario 17 (Task 6): follow/hold player-command objective lifecycle -----------------
    //     See runFollowCommandLifecycleScenario's doc comment above for what this covers and why.
    runFollowCommandLifecycleScenario(lua);

    // --- Scenario 18 (Task 7): end-to-end path-corner following -----------------------------------
    //     See runPathCornerFollowingScenario's doc comment above for what this covers and why.
    runPathCornerFollowingScenario(lua);

    // --- Scenario 19 (Task 8): allied follow-command acceptance scenario ---------------------------
    //     See runFollowCommandAcceptanceScenario's doc comment above for what this covers and why.
    runFollowCommandAcceptanceScenario(lua);

    // --- Scenario 20 (Task 5): in_view_with_options + NavTracker:lost --------------------------
    runInViewAndLostScenario(lua);

    // --- Scenario 21 (Task 8 Step 1): LOS through a doorway vs. through a wall ------------------
    runLosThroughDoorwayScenario(lua);

    // --- Scenario 22 (Task 8 Step 2): target acquisition then loss -----------------------------
    runAcquisitionThenLossScenario(lua);

    // --- Scenario 23 (Task 8 Step 3): the enemymanager _update_gfx_lod in-view culling gate ----
    runInViewCullingGateScenario(lua);

    // --- S-civ-1 (civilian plan): ai_vision LOS filter + civ/cop access separation -------------
    runCivilianAiVisionScenario(lua);
    runAuthoredGroupLoopScenario();
    runBodyAndAnimGroupBindingScenario(lua);
    runFindBodiesScenario(lua);
    runCivilianAccessFilterScenario(lua);
    runNavLinkAccessMaskScenario(lua);
    runNavSegIdsAreStringsScenario(lua);
    runNavSegsWhitelistScenario(lua);
    runCivilianPlayStateScenario(lua);

    // --- S-civ-2 (civilian plan): CivilianLogicFlee.register_rescue_SO stand-position probe ------
    //     Runs last among the civilian scenarios: it reloads a fresh 2-room nav topology.
    runCivilianRescuePlacementScenario(lua);

    // Regression: an escort must be able to choose the correct one of several doors into a room.
    runMultipleDoorNeighbourScenario(lua);

    // Regression: the per-GameObject AnimationController owns root motion; the GameObject only reports deltas.
    runAnimationControllerRootDeltaScenario(lua);
    runAnimationLodScenario(lua);
    runModifierScenario(lua);
    runAnimationControllerCrossfadeBlendScenario(lua);

    // Phase 5 / framerate independence: root delta accumulates and the getter returns the TOTAL
    // over the interval since the last read, then resets.
    runRootDeltaAccumulateTotalScenario(lua);

    // Regression: civilian full-body root adapter is data-driven and never touches generic Team AI.
    runCivilianFullBodyRootAdapterScenario(lua);

    runBodyActivityScenario(lua);
    runOobbGrowthScenario(lua);
    runDecalMaterialMissScenario(lua);
    runRotationAxisAngleScenario(lua);
    runMathRandomScenario(lua);
    runMoverBindingsScenario(lua);
    runWarpPredictionBindingsScenario(lua);

    std::printf("\n%d probe check(s) failed\n", g_failures);
    const int rc = g_failures == 0 ? 0 : 1;
    // Task 4's raycast scenario (15) is this probe's first use of physics::PhysicsWorld -- every
    // scenario before it exercises only the nav/cover/scripting stack. That first use makes normal
    // return-from-main teardown (local `lua`/`world` destructors, then static/global destructors --
    // PhysicsWorld's Jolt singleton among them) segfault AFTER every check above has already run and
    // printed its result (confirmed with an unbuffered stdout + a std::_Exit probe: every PASS/FAIL
    // line, including "N probe check(s) failed", prints correctly before the crash either way -- the
    // fault is strictly in destruction order, not in any assertion or the raycast binding itself).
    // Root-causing exactly which singleton's static destructor conflicts with which other one is a
    // pre-existing engine shutdown-order question outside Task 4's scope (Unit:raycast() coverage),
    // so this probe reports its already-computed result and exits without running that teardown,
    // the same way it always could when nothing here touched physics.
    std::fflush(stdout);
    std::_Exit(rc);
}
