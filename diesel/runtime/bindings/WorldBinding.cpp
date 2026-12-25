#include "WorldBinding.hpp"
#include "QuadFieldBinding.hpp"
#include "NetworkBinding.hpp"
#include "NavSystemAccess.hpp"

#include "world/Scene.hpp"
#include "world/GameObject.hpp"
#include "world/ObjectMembership.hpp"
#include "world/SceneNode.hpp"
#include "world/OrientationTransform.hpp"
#include "world/LinkTransform.hpp"
#include "diesel/navigation/NavField.hpp"
#include "diesel/navigation/NavTrackerState.hpp"
#include "diesel/navigation/NavSearchService.hpp"
#include "diesel/navigation/CoverField.hpp"
#include "diesel/navigation/ObstacleField.hpp"
#include "world/RayCastService.hpp"
#include "world/InViewQuery.hpp"
#include "diesel/navigation/NavLinkFilter.hpp"
#include "world/Manager/UnitManager.h"
#include "diesel/network/UnitNetworkManager.h"
#include "network/NetworkState.hpp"
#include "diesel/network/RpcManager.hpp"
#include "diesel/network/RpcConnection.hpp"
#include "diesel/world/DieselCharacterMover.hpp"
#include "diesel/world/DieselPhysicsMetadata.hpp"
#include "diesel/world/DieselUnitMetadata.hpp"
#include "diesel/world/DieselWorldState.hpp"
#include "diesel/runtime/DieselUnitRegistry.hpp"
#include "diesel/runtime/DieselSlotManager.hpp"
#include "diesel/runtime/PhysicsEffectManager.hpp"
#include "core/Diagnostics/FrameProfiler.hpp"
#include "core/Math/Vector3.hpp"
#include "core/Math/Quaternion.hpp"
#include "core/Math/Hash64.hpp"
#include "core/Idstring.hpp"
#include "render/Camera.hpp"
#include "render/Viewport.hpp"
#include "render/Animation.hpp"
#include "core/Manager/PackageManager.hpp"
#include "core/Timer/TimerManager.hpp"
#include "diesel/runtime/DieselTimers.hpp"
#include "core/XmlReader.hpp"
#include "physics/PhysicsWorld.hpp"
#include <span>
#include <bit>
#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <unordered_set>
#include <optional>
#include <functional>
#include "diesel/ui/Overlay.hpp"
#include "diesel/ui/Gui.hpp"
#include "diesel/ui/DieselWorldGui.hpp"

#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <vector>
#include <atomic>

namespace scripting::bindings {

    static std::vector<std::shared_ptr<render::Camera>> s_cameras;
    static std::vector<std::shared_ptr<render::Viewport>> s_viewports;
    static std::unordered_map<GameObject*, sol::table> s_unit_extensions;
    // Per-unit set of extension names whose per-frame update() is DISABLED. Diesel updates every
    // extension by default and set_extension_update_enabled(name, false) opts one out; the native
    // engine (not any Lua manager) drives these updates, so updateUnitExtensions() below is that
    // engine loop — without it PlayerCamera/movement/brain never tick (camera stuck at origin).
    static std::unordered_map<GameObject*, std::unordered_set<std::string>> s_disabledExtUpdates;
    // Cached unit:body(name) Lua handles, one per (unit, body-name-hash), so :set_extension() and
    // repeated fetches return the same body. Holds sol::table refs — cleared on world swap.
    static std::map<std::pair<const GameObject*, uint64_t>, sol::table> s_bodyHandles;
    // unit:body(...) is the ONE place a body handle is built (handle identity carries
    // :set_extension()/:extension() state). find_bodies returns the very same handles, so it calls
    // through this pointer instead of duplicating the construction. Set once by registerWorld; a
    // captureless lambda, so it holds no Lua state across exec.
    static sol::object (*s_unitBodyLookup)(GameObject&, sol::this_state, sol::variadic_args) = nullptr;
    static sol::object unitBodyByIndex(GameObject& u, sol::this_state ts, int index);
    // Player/character mover, one per unit (activate_mover creates it, mover() returns it). A real
    // capsule that walks the static collision via Jolt CharacterVirtual; stepped each frame by
    // stepMovers(), which writes the result back onto the owning unit. Cleared on world swap.
    static std::unordered_map<GameObject*, std::unique_ptr<DieselCharacterMover>> s_movers;
    // Per-unit override set by set_active_mover_offset. Absent means the active mover's own
    // half-height offset (the capsule centre above the feet). Cleared with the mover/world.
    static std::unordered_map<GameObject*, float> s_moverOffsets;

    // Unit:set_body_collision_callback(cb) stores a Lua function fired when one of the unit's
    // collision-script bodies (a thrown, tagged bag) hits something. Fed by drainContactEvents each
    // frame. Cleared on world swap.
    static std::unordered_map<GameObject*, sol::protected_function> s_bodyCollisionCallbacks;
    static std::unordered_map<GameObject*, sol::protected_function> s_moverCollisionCallbacks;
    static std::unordered_map<GameObject*, std::vector<sol::protected_function>> s_bodyActivityCallbacks;

    // Diesel binds every unit to a timer (and a separate animation timer), stored on the unit itself
    // and rebindable via set_timer/set_animation_timer — the original GameObject::timer() just resolves that
    // stored pointer. Gameplay units run on the game timer; only cutscene code rebinds them, so these
    // maps hold overrides and everything else falls back to the default below.
    static std::unordered_map<GameObject*, sol::object> s_unitTimers;
    static std::unordered_map<GameObject*, sol::object> s_unitAnimTimers;
    // Per-unit field-bag tables (Diesel unit_data / wire_data extensions). Hold sol::table refs into
    // the live Lua state, so they MUST be file-scope and cleared on teardown/exec swap — otherwise
    // they keep dead-state tables that crash (stack/ref error) when a re-spawned unit reuses an
    // address and unit_data() returns the stale table.
    static std::unordered_map<GameObject*, sol::table> s_unitData;
    static std::unordered_map<GameObject*, sol::table> s_wireData;
    static std::unordered_map<GameObject*, sol::table> s_missionElementData;
    static std::unordered_map<GameObject*, sol::table> s_aiEditorData;

    std::unordered_map<GameObject*, sol::table>& missionElementData() { return s_missionElementData; }

    // Hand a unit to Lua as a shared_ptr, NEVER as a raw GameObject*.
    //
    // This is the one rule that keeps unit references honest. Diesel's Lua userdata points at a slot
    // record, not at the object, so a stale reference can never rebind to whatever lands on the
    // freed address. The shared_ptr gives the same
    // guarantee: while Lua holds one the allocation cannot be recycled, so identity is stable, and
    // GameObject::markDead makes alive() false at DELETION time rather than at destruction time.
    //
    // Without this, a deleted menu character's address was reused by a later weapon-part spawn and
    // MenuArmourBase's captured self._unit silently became that weapon part — it has no `base`
    // extension, so the cosmetics pass threw and the character stayed hidden.
    //
    // sol2 stores the shared_ptr in the userdata and still unwraps it to GameObject& / GameObject* for every
    // binding and every `is<GameObject*>()` test, so ONLY the handing-over sites need to say this; the
    // hundreds of `[](GameObject& u)` lambdas are untouched.
    //
    // weak_from_this().lock() rather than shared_from_this(): a unit mid-destruction yields null
    // instead of throwing bad_weak_ptr.
    static std::shared_ptr<GameObject> luaUnit(GameObject* u) {
        return u ? u->weak_from_this().lock() : nullptr;
    }
    static std::shared_ptr<GameObject> luaUnit(GameObject& u) { return luaUnit(&u); }

    // Run a dying unit's Lua extension teardown, then drop its extension table.
    //
    // TWO passes, pre_destroy over every extension before destroy over every extension,
    // matching the engine's unit teardown: one loop over the extension vector calling the Lua
    // method "pre_destroy", then a second loop over the same vector calling "destroy", and only
    // then the extensions are freed. The older x86 build has no "pre_destroy" string at all and
    // lets Lua drive the chain, so this is the Diesel 3.0 arrangement and it is the one our
    // AMD64 assets expect.
    //
    // We used to run only the destroy pass, and pre_destroy is where units UNREGISTER THEMSELVES
    // from the managers holding them. TeamAIBase:pre_destroy -> :unregister() ->
    // groupai:state():unregister_criminal(unit) is the only path that takes a bot out of
    // all_AI_criminals(). Skipping it left dead units in that list, and the next frame
    // GroupAIStateBase:upd_team_AI_distance did `ai.unit:movement()._m_pos` on a unit whose
    // extensions were gone — "groupaistatebase.lua:196: attempt to index a nil value", every
    // frame, on the way out of a heist.
    //
    // The double-call this produces is expected: TeamAIBase:pre_destroy also cascades into
    // brain/movement/inventory pre_destroy itself, so the shipped game double-calls them too. The
    // bodies guard themselves — TeamAIBase:unregister tests self._registered and clears it.
    //
    // Shared rather than inlined into World:delete_unit because the client despawn path
    // (registerNetwork's UnspawnUnit handler) deletes units too, and skipping teardown there left
    // exactly the same stale registrations plus a leaked extension table.
    void destroyUnitExtensions(GameObject* unit) {
        const auto eit = s_unit_extensions.find(unit);
        if (eit == s_unit_extensions.end()) return;

        // The stored table carries its own lua_State, so callers need not thread one through.
        lua_State* L = eit->second.lua_state();
        if (!L) { s_unit_extensions.erase(eit); return; }

        const sol::state_view l(L);
        sol::object tbFn;
        if (sol::object dbg = l["debug"]; dbg.is<sol::table>())
            tbFn = dbg.as<sol::table>()["traceback"];

        std::vector<std::pair<std::string, sol::table>> exts;
        for (auto& [k, v] : eit->second)
            if (k.is<std::string>() && v.is<sol::table>())
                exts.emplace_back(k.as<std::string>(), v.as<sol::table>());

        const auto callOnEach = [&](const char* method) {
            for (auto& [name, ext]: exts) {
                sol::object d = ext[method];
                if (!d.is<sol::protected_function>()) continue;
                sol::protected_function pf = tbFn.valid()
                                                 ? sol::protected_function(d.as<sol::function>(), tbFn)
                                                 : d.as<sol::protected_function>();
                if (const auto r = pf(ext, luaUnit(unit)); !r.valid()) {
                    const sol::error e = r;
                    std::printf("[ext_%s] %s: %s\n", method, name.c_str(), e.what());
                }
            }
        };
        callOnEach("pre_destroy");
        callOnEach("destroy");

        s_unit_extensions.erase(unit);
    }

    // set_nav_link_filter's installed ordered flag-name array ("resizes a
    // std::vector<std::string> ... wholesale replace, index = bit position"). The
    // install/lookup logic itself is pure C++ (no sol2), so it lives in
    // world::navigation::NavLinkFilter; this binding only translates Lua's flags table into the
    // plain vector install() takes, and builds the sol::table/mask values callers read back.

    // add_obstacle resolves the Lua SceneNode argument to an identity key at the trampoline
    // layer; ObstacleField itself only deals in ids it assigns. The object<->id identity mapping
    // that lets
    // remove_obstacle called with the SAME object again, or with the id add_obstacle returned,
    // both resolve to the identical ObstacleField id now lives on ObstacleField itself
    // (addObstacleForObject/removeObstacleForObject/removeObstacleForId) -- it's pure identity
    // bookkeeping with no sol2 involved, so it belongs there rather than duplicated as a
    // binding-layer map that has to be kept in lockstep by hand.

    // Hash of a Lua anim argument (Idstring or string), 0 = unhashable. Used for the unit's
    // OWN animation groups (the `.object` <animations> mechanism), which are keyed by raw name
    // hash just like Diesel's per-unit map ( the original engine).
    static uint64_t animNameHash(const sol::object& arg) {
        if (arg.is<std::string>()) return core::math::Hash64::hashString(arg.as<std::string>(), 0);
        if (arg.is<core::Idstring>()) return arg.as<core::Idstring>().raw_hash();
        return 0;
    }

    // Resolve a Lua anim argument (Idstring, or string — a string with '/' is a direct file path)
    // to a .animation path hash via this unit's AnimationStateMachine registry. 0 = unresolved.
    static uint64_t resolveAnimPathHash(GameObject& unit, const sol::object& arg) {
        if (arg.is<std::string>()) {
            const std::string s = arg.as<std::string>();
            if (s.find('/') != std::string::npos) return core::math::Hash64::hashString(s, 0);
            return unit.animStateMachine().resolveName(core::math::Hash64::hashString(s, 0));
        }
        if (arg.is<core::Idstring>())
            return unit.animStateMachine().resolveName(arg.as<core::Idstring>().raw_hash());
        return 0;
    }

    // Resolve + play an animation on a unit. The unit's OWN animation groups (its .object
    // <animations>) win over the global .animation_subset map: `recoil` on a weapon is the
    // weapon's bolt track, not any clip of that name anywhere in the loaded bundles (Diesel
    // resolves per-unit — the original engine's map at unit+144). Returns its duration (0 on miss).
    static float playUnitAnim(GameObject& u, const sol::object& nameArg, bool loop, float speed = 1.f) {
        if (const uint64_t nh = animNameHash(nameArg); nh && u.hasAnimGroup(nh))
            return u.playAnimGroup(nh, loop, speed);
        const uint64_t pathHash = resolveAnimPathHash(u, nameArg);
        return pathHash ? u.animStateMachine().playPath(pathHash, loop) : 0.f;
    }

    // SlotMask lives in WorldBinding.hpp — the savefile serializer needs the same type.

    // Fold one make_slot_mask/query argument into a mask: a SlotMask ORs in, a number sets the bit
    // of that slot index, a table folds each entry (Diesel recurses through lua_objlen the same way).
    static void foldSlotArg(const sol::object& o, uint64_t& mask) {
        if (o.is<SlotMask>()) { mask |= o.as<SlotMask>().bits; return; }
        if (o.get_type() == sol::type::number) {
            const int slot = static_cast<int>(o.as<double>());
            if (slot >= 0 && slot < 64) mask |= (1ull << slot);
            return;
        }
        if (o.get_type() == sol::type::table)
            for (auto& [_, v] : o.as<sol::table>()) foldSlotArg(v, mask);
    }

    static uint64_t resolveSlotMask(const sol::object& o) {
        uint64_t m = 0;
        foldSlotArg(o, m);
        return m;
    }

    // The unit:body binding takes its selector through variadic_args, so a query result reinvokes
    // it with the numeric index pushed as the call argument.
    static sol::object unitBodyByIndex(GameObject& u, sol::this_state ts, int index) {
        if (!s_unitBodyLookup) return sol::lua_nil;
        lua_State* L = ts;
        const int top = lua_gettop(L);
        lua_pushinteger(L, index);
        const sol::variadic_args va(L, -1);
        const sol::object handle = s_unitBodyLookup(u, ts, va);
        lua_settop(L, top);
        return handle;
    }

    // Diesel's collision queries take NAMED arguments, not positional ones:
    //   World:raycast("ray", from, to, "slot_mask", mask, "ignore_unit", unit_or_table)
    // Flags with no value ("report", "sphere") may appear too; unknown keys are skipped rather
    // than treated as an error, since callers pass options we don't implement yet.
    //
    // The query type itself and the actual query-execution/hit-filtering logic live in
    // world::RayCastService (src/world/RayCastService.hpp) — this file's job is only translating
    // Diesel's Lua argument convention into that plain struct (parseRayQuery below) and building
    // the sol::table a Lua caller reads (makeRayHit below). See RayCastService.hpp for the field-
    // by-field rationale (slot-mask width, ignore_body, ray_type, sphere_cast_radius).
    using RayQuery = world::RayQuery;

    static void collectIgnored(const sol::object& o, std::vector<const GameObject*>& out) {
        if (o.is<GameObject*>()) { out.push_back(o.as<GameObject*>()); return; }
        if (o.get_type() == sol::type::table)  // ignore_units is a LIST in several call sites
            for (auto& [_, v] : o.as<sol::table>())
                if (v.is<GameObject*>()) out.push_back(v.as<GameObject*>());
    }

    // A Lua body handle carries its physics id in "_body_id"; call sites pass either one handle or
    // a list of them.
    static void collectIgnoredBodies(const sol::object& o, std::vector<uint32_t>& out) {
        if (o.get_type() != sol::type::table) return;
        const sol::table t = o.as<sol::table>();
        if (const sol::object id = t["_body_id"]; id.get_type() == sol::type::number) {
            out.push_back(id.as<uint32_t>());
            return;
        }
        for (auto& [_, v] : t) collectIgnoredBodies(v, out);
    }

    static RayQuery parseRayQuery(const sol::variadic_args& va) {
        RayQuery q;
        int positional = 0;
        for (size_t i = 0; i < va.size(); ++i) {
            const sol::object a = va[i];
            if (a.is<std::string>()) {
                const std::string key = a.as<std::string>();
                if (key == "ray" && i + 2 < va.size()) {
                    const sol::object f = va[i + 1], t = va[i + 2];
                    if (f.is<core::math::Vector3>() && t.is<core::math::Vector3>()) {
                        q.from = f.as<core::math::Vector3>();
                        q.to   = t.as<core::math::Vector3>();
                        q.valid = true;
                        i += 2;
                    }
                } else if (key == "slot_mask" && i + 1 < va.size()) {
                    const sol::object m = va[i + 1];
                    if (m.is<SlotMask>() || m.get_type() == sol::type::number
                        || m.get_type() == sol::type::table) {
                        q.categoryMask = resolveSlotMask(m);
                        q.hasCategoryMask = true;
                    }
                    ++i;
                } else if (key == "ignore_unit" && i + 1 < va.size()) {
                    collectIgnored(va[i + 1], q.ignore);
                    ++i;
                } else if (key == "ignore_body" && i + 1 < va.size()) {
                    collectIgnoredBodies(va[i + 1], q.ignoreBodies);
                    ++i;
                } else if (key == "ray_type" && i + 1 < va.size()) {
                    // Diesel's ray_type value is a space-separated list ("body mover"); an Idstring
                    // or a plain string both appear at call sites.
                    const sol::object rt = va[i + 1];
                    if (rt.is<core::Idstring>()) {
                        q.rayTypes.push_back(rt.as<core::Idstring>().raw_hash());
                    } else if (rt.is<std::string>()) {
                        const std::string s = rt.as<std::string>();
                        for (size_t p = 0; p < s.size();) {
                            const size_t sp = s.find(' ', p);
                            const std::string tok = s.substr(p, sp == std::string::npos ? sp : sp - p);
                            if (!tok.empty()) q.rayTypes.push_back(core::math::Hash64::hashString(tok, 0));
                            if (sp == std::string::npos) break;
                            p = sp + 1;
                        }
                    }
                    ++i;
                } else if (key == "sphere_cast_radius" && i + 1 < va.size()) {
                    // Always consume the value argument, hit or miss, so a non-numeric radius can
                    // never fall through to the positional from/to branch below and corrupt the ray.
                    const sol::object r = va[i + 1];
                    if (r.get_type() == sol::type::number) q.sphereCastRadius = r.as<float>();
                    ++i;
                } else if (key == "report") {
                    // Valueless flag -- no argument to consume ("report" keyword semantics).
                    q.report = true;
                }
                continue;
            }
            // Positional from/to, used by a few call sites that skip the "ray" keyword.
            if (a.is<core::math::Vector3>() && !q.valid) {
                if (positional == 0)      { q.from = a.as<core::math::Vector3>(); ++positional; }
                else if (positional == 1) { q.to = a.as<core::math::Vector3>(); q.valid = true; }
            }
        }
        return q;
    }

    // PETROL_INTERACT_DEBUG diagnostic: civilians (and AI in general) sit in slot 21 — confirmed
    // from civ_male_it_guy.unit's slot="21" — so any query whose mask includes that bit is almost
    // certainly the player's interact pick. "civilians don't react to the interact key" has exactly
    // two possible root causes on the engine side: the ray never reaches a civilian's body (no
    // <bodies> collision was built for them at spawn), or it does and the mask/filter throws the hit
    // away before Lua sees it. Printing every RAW hit (before makeRayHit's filtering) for a slot-21
    // query answers which one it is without guessing.
    static void interactRayDebug(const RayQuery& q, const std::vector<physics::RaycastHit>& hits) {
        static const bool on = std::getenv("PETROL_INTERACT_DEBUG") != nullptr;
        if (!on || !q.hasCategoryMask || !(q.categoryMask & (1ull << 21))) return;
        std::printf("[interactray] from(%.1f,%.1f,%.1f) to(%.1f,%.1f,%.1f) slot_mask=%llu raw_hits=%zu\n",
                    q.from.x, q.from.y, q.from.z, q.to.x, q.to.y, q.to.z,
                    static_cast<unsigned long long>(q.categoryMask), hits.size());
        for (const auto& h : hits) {
            GameObject* u = GameObject::byBody(h.body);
            std::printf("   body %u unit='%s' slot=%d live=%d pos(%.1f,%.1f,%.1f)\n",
                        h.body, u ? u->getName().tostring().c_str() : "-",
                        world::objectMembership().categoryOf(u),
                        u ? GameObject::isLive(u) : -1, h.point.x, h.point.y, h.point.z);
        }
    }

    // PETROL_INTIMIDATE_DEBUG diagnostic: PlayerStandard:_add_unit_to_char_table (the gate for the
    // hold-interact "intimidate" gesture that's supposed to call on_intimidated on nearby cops/
    // civilians) rejects a candidate whose "ai_vision" LOS ray comes back more than 30 units short of
    // their head — silently, no Lua error either way. If nobody in this build ever gets far enough
    // to enter surrender/intimidated no matter how close the player stands and aims, this answers
    // whether that ray is even being cast, and what it's hitting instead of the target.
    static void intimidateRayDebug(const RayQuery& q, const std::vector<physics::RaycastHit>& hits) {
        static const bool on = std::getenv("PETROL_INTIMIDATE_DEBUG") != nullptr;
        if (!on || q.rayTypes.empty()) return;
        static const uint64_t s_aiVision = core::math::Hash64::hashString("ai_vision", 0);
        bool isAiVision = false;
        for (uint64_t rt : q.rayTypes) if (rt == s_aiVision) { isAiVision = true; break; }
        if (!isAiVision) return;
        std::printf("[intimidateray] from(%.1f,%.1f,%.1f) to(%.1f,%.1f,%.1f) raw_hits=%zu\n",
                    q.from.x, q.from.y, q.from.z, q.to.x, q.to.y, q.to.z, hits.size());
        for (const auto& h : hits) {
            GameObject* u = GameObject::byBody(h.body);
            std::printf("   body %u unit='%s' slot=%d pos(%.1f,%.1f,%.1f)\n",
                        h.body, u ? u->getName().tostring().c_str() : "-",
                        world::objectMembership().categoryOf(u),
                        h.point.x, h.point.y, h.point.z);
        }
    }

    // Run a parsed query against the physics world. Both raycast and raycast_all go through here so
    // the two can never disagree about what "sphere_cast_radius" means. The actual query execution
    // lives in world::RayCastService::run() (shared with no other duplicate); this wrapper only
    // adds the env-var-gated diagnostic prints, which are debug scaffolding tied to this binding
    // layer, not engine behaviour.
    static std::vector<physics::RaycastHit> runRayQuery(const RayQuery& q) {
        const std::vector<physics::RaycastHit> hits = world::RayCastService::run(q);
        interactRayDebug(q, hits);
        intimidateRayDebug(q, hits);
        return hits;
    }

    // --- find_bodies / find_units: Diesel's volume-overlap queries --------------------------------
    // Grammar shared by World:find_* and Unit:find_*:
    //   ["intersect"|"disabled"|"force_physics"|"force_slot"]*  <shape>  <shape args>  <options...>
    // Shapes and their arguments:
    //   "sphere"   centre(Vector3), radius
    //   "capsule"  from(Vector3), to(Vector3), radius
    //   "cylinder" from(Vector3), to(Vector3), radius
    //   "all"      no arguments
    // The capsule radius is the 4th positional float and is passed into the intersect test as a4.
    // Shape types the parser also accepts: "cone"(2), "camera_frustum"(3), "object"/"aabb"(4/9),
    // "unit"/"obb"(5), "camera_cone"(11). Implemented here: obb (oriented box), aabb (world box),
    // object/unit (their world AABB), cone (a three-box approximation).
    // NOT implemented: camera_cone / camera_frustum - they are only used WITHOUT the "intersect"
    // flag, i.e. through the point-in-shape path, which this port does not
    // run yet; they answer an empty list.
    // The leading flags choose which scene query runs ("intersect" is the plain overlap) -
    // we always run the plain overlap.
    struct BodyQuery {
        enum class Shape { None, Sphere, Capsule, Cylinder, All, Box, Cone, Object, Unit } shape = Shape::None;
        core::math::Vector3 from, to;   // sphere: `from` is the centre; box: `from` is the centre
        core::math::Vector3 half;       // Box half extents
        core::math::Quaternion rot;     // Box orientation
        SceneNode* object = nullptr;     // Object shape (its oobb())
        GameObject* unit = nullptr;           // GameObject shape (its oobb())
        // Optional leading argument: `World:find_units(self._unit, "intersect", "obb", ...)`
        // (vehicledrivingext). The collector skips it; we keep the
        // query from returning the unit it was asked about.
        GameObject* exclude = nullptr;
        float radius = 0.f;
        uint64_t categoryMask = 0;
        bool hasCategoryMask = false;
        // The "intersect" flag selects the shape-vs-body scene query; without it
        // find_units runs the point-in-shape test against each unit's position.
        bool intersectMode = false;
    };

    static BodyQuery parseBodyQuery(const sol::variadic_args& va) {
        BodyQuery q;
        size_t i = 0;
        // Optional leading context unit: the first argument is checked for a GameObject userdata
        // before reading the mode flags.
        if (i < va.size() && va[i].is<GameObject*>()) q.exclude = va[i++].as<GameObject*>();
        while (i < va.size() && va[i].is<std::string>()) {
            const std::string t = va[i].as<std::string>();
            if (t != "intersect" && t != "disabled" && t != "force_physics" && t != "force_slot") break;
            if (t == "intersect") q.intersectMode = true;
            ++i;
        }
        if (i >= va.size() || !va[i].is<std::string>()) return q;
        const std::string shape = va[i++].as<std::string>();
        if (shape == "all") {
            q.shape = BodyQuery::Shape::All;
        } else if (shape == "sphere") {
            if (i + 1 >= va.size() || !va[i].is<core::math::Vector3>()) return q;
            q.from = va[i++].as<core::math::Vector3>();
            if (va[i].get_type() != sol::type::number) return q;
            q.radius = static_cast<float>(va[i++].as<double>());
            q.shape = BodyQuery::Shape::Sphere;
        } else if (shape == "capsule" || shape == "cylinder" || shape == "cone") {
            if (i + 2 >= va.size() || !va[i].is<core::math::Vector3>()
                || !va[i + 1].is<core::math::Vector3>()) return q;
            q.from = va[i++].as<core::math::Vector3>();
            q.to = va[i++].as<core::math::Vector3>();
            if (va[i].get_type() != sol::type::number) return q;
            q.radius = static_cast<float>(va[i++].as<double>());
            q.shape = shape == "capsule" ? BodyQuery::Shape::Capsule
                    : shape == "cylinder" ? BodyQuery::Shape::Cylinder
                                          : BodyQuery::Shape::Cone;
        } else if (shape == "obb") {
            // obb(centre, xAxis, yAxis, zAxis): each axis vector's LENGTH is that half extent and
            // its direction is the box axis (vehicledrivingext passes oobb:x()/y()/z()).
            if (i + 3 >= va.size()) return q;
            for (int k = 0; k < 4; ++k)
                if (!va[i + static_cast<size_t>(k)].is<core::math::Vector3>()) return q;
            q.from = va[i++].as<core::math::Vector3>();
            const core::math::Vector3 ax = va[i++].as<core::math::Vector3>();
            const core::math::Vector3 ay = va[i++].as<core::math::Vector3>();
            const core::math::Vector3 az = va[i++].as<core::math::Vector3>();
            q.half = core::math::Vector3(ax.length(), ay.length(), az.length());
            if (q.half.x <= 0.f || q.half.y <= 0.f || q.half.z <= 0.f) return q;
            q.rot = core::math::Quaternion(ax.normalize(), ay.normalize(), az.normalize());
            q.shape = BodyQuery::Shape::Box;
        } else if (shape == "aabb" || shape == "box") {
            // aabb(min, max) / box(min, max): a world-axis-aligned box. box(centre, half_extents,
            // rotation) is accepted too when the third argument is a Quaternion.
            if (i + 1 >= va.size() || !va[i].is<core::math::Vector3>()
                || !va[i + 1].is<core::math::Vector3>()) return q;
            if (i + 2 < va.size() && va[i + 2].is<core::math::Quaternion>()) {
                q.from = va[i++].as<core::math::Vector3>();
                q.half = va[i++].as<core::math::Vector3>();
                q.rot = va[i++].as<core::math::Quaternion>();
            } else {
                const core::math::Vector3 mn = va[i++].as<core::math::Vector3>();
                const core::math::Vector3 mx = va[i++].as<core::math::Vector3>();
                q.from = (mn + mx) * 0.5f;
                q.half = (mx - mn) * 0.5f;
                q.rot = core::math::Quaternion::identity();
            }
            if (q.half.x <= 0.f || q.half.y <= 0.f || q.half.z <= 0.f) return q;
            q.shape = BodyQuery::Shape::Box;
        } else if (shape == "object") {
            if (i >= va.size() || !va[i].is<SceneNode*>()) return q;
            q.object = va[i++].as<SceneNode*>();
            q.shape = BodyQuery::Shape::Object;
        } else if (shape == "unit") {
            if (i >= va.size() || !va[i].is<GameObject*>()) return q;
            q.unit = va[i++].as<GameObject*>();
            q.shape = BodyQuery::Shape::Unit;
        } else if (shape == "camera_cone") {
            // camera_cone(camera, centre, radius, distance):
            //   apex   = camera * centre
            //   base   = camera * (centre + (0, 0, distance))   [camera local +Z = forward]
            //   radius = |camera*(centre + (0, radius, distance)) - base| = radius
            // Engine camera space is (x=right, y=up, z=forward); this engine's camera local frame is
            // (x=right, y=forward, z=up), so the y/z components are swapped.
            if (i + 3 >= va.size() || !va[i].is<render::Camera*>()) return q;
            const render::Camera* cam = va[i++].as<render::Camera*>();
            if (!va[i].is<core::math::Vector3>()) return q;
            const core::math::Vector3 centre = va[i++].as<core::math::Vector3>();
            if (va[i].get_type() != sol::type::number) return q;
            const float r = static_cast<float>(va[i++].as<double>());
            if (va[i].get_type() != sol::type::number) return q;
            const float dist = static_cast<float>(va[i++].as<double>());
            if (!cam) return q;
            const core::math::Vector3 c(centre.x, centre.z, centre.y);
            const core::math::Quaternion rot = cam->rotation();
            q.from = cam->position() + rot.rotate(c);
            q.to = cam->position() + rot.rotate(c + core::math::Vector3(0.f, dist, 0.f));
            q.radius = r;
            q.shape = BodyQuery::Shape::Cone;
        } else {
            return q;
        }
        // Remaining arguments are the query filter. The shipped callers pass the slot mask
        // positionally (a SlotMask or a raw mask number); a named "slot_mask" is accepted too.
        for (; i < va.size(); ++i) {
            const sol::object a = va[i];
            if (a.is<std::string>()) {
                if (a.as<std::string>() == "slot_mask" && i + 1 < va.size()) {
                    q.categoryMask = resolveSlotMask(va[i + 1]);
                    q.hasCategoryMask = true;
                    ++i;
                }
                continue;
            }
            if (a.is<SlotMask>() || a.get_type() == sol::type::number || a.get_type() == sol::type::table) {
                foldSlotArg(a, q.categoryMask);
                q.hasCategoryMask = true;
            }
        }
        return q;
    }

    // One body that answered the query: its owning unit and its position in that unit's body list.
    struct BodyHit { GameObject* unit; size_t index; };

    static std::vector<BodyHit> runBodyQuery(const BodyQuery& q) {
        std::vector<BodyHit> hits;
        if (q.shape == BodyQuery::Shape::None) return hits;
        const auto accepts = [&q](GameObject* u) {
            return u && GameObject::isLive(u) && u != q.exclude
                   && (!q.hasCategoryMask
                       || world::objectMembership().matches(u, q.categoryMask));
        };
        if (q.shape == BodyQuery::Shape::All) {
            auto* um = core::Scene::instance()->unitManager();
            if (!um) return hits;
            for (const auto& u : um->getUnits()) {
                GameObject* p = u.get();
                if (!accepts(p)) continue;
                const auto& bodies = p->physicsBodies();
                for (size_t i = 0; i < bodies.size(); ++i) hits.push_back({p, i});
            }
            return hits;
        }
        const auto& phys = physics::PhysicsWorld::instance();
        std::vector<physics::BodyId> ids;
        switch (q.shape) {
            case BodyQuery::Shape::Sphere:   ids = phys.overlapSphereIds(q.from, q.radius); break;
            case BodyQuery::Shape::Capsule:  ids = phys.overlapCapsuleIds(q.from, q.to, q.radius); break;
            case BodyQuery::Shape::Cylinder: ids = phys.overlapCylinderIds(q.from, q.to, q.radius); break;
            case BodyQuery::Shape::Cone:     ids = phys.overlapConeIds(q.from, q.to, q.radius); break;
            case BodyQuery::Shape::Box:      ids = phys.overlapBoxIds(q.from, q.half, q.rot); break;
            case BodyQuery::Shape::Object:
                if (q.object) {
                    const OOBB b = q.object->oobb();
                    ids = phys.overlapBoxIds(b.center(), b.size() * 0.5f,
                                             core::math::Quaternion::identity());
                }
                break;
            case BodyQuery::Shape::Unit:
                if (q.unit && GameObject::isLive(q.unit)) {
                    const OOBB b = q.unit->oobb();
                    ids = phys.overlapBoxIds(b.center(), b.size() * 0.5f,
                                             core::math::Quaternion::identity());
                }
                break;
            default: break;
        }
        // A body with no owning unit has no handle to hand back, and every shipped caller filters on
        // body:unit() anyway.
        for (const physics::BodyId id : ids) {
            GameObject* u = GameObject::byBody(id);
            if (!accepts(u)) continue;
            const auto& bodies = u->physicsBodies();
            for (size_t i = 0; i < bodies.size(); ++i) {
                if (bodies[i].bodyId == id) { hits.push_back({u, i}); break; }
            }
        }
        return hits;
    }

    // Point-in-shape test, used by find_units WITHOUT the "intersect"
    // flag: the query runs against each unit's position rather than the physics overlap. Type 3
    // (camera_frustum) is not modelled; camera shapes answer nothing.
    static bool pointInBodyQuery(const BodyQuery& q, const core::math::Vector3& p) {
        switch (q.shape) {
            case BodyQuery::Shape::All:
                return true;
            case BodyQuery::Shape::Sphere: {
                const core::math::Vector3 d = p - q.from;
                return d.dot(d) <= q.radius * q.radius;
            }
            case BodyQuery::Shape::Capsule: {
                // case 7: within radius of the from..to segment, caps included.
                const core::math::Vector3 a = p - q.from, b = p - q.to;
                const float len2 = (q.to - q.from).dot(q.to - q.from);
                const float r2 = q.radius * q.radius;
                if (a.dot(a) >= len2) return a.dot(a) <= r2;
                if (b.dot(b) >= len2) return b.dot(b) <= r2;
                const float len = std::sqrt(len2);
                const core::math::Vector3 axis = (q.to - q.from) / len;
                const float t = a.dot(axis);
                const core::math::Vector3 perp = a - axis * t;
                return perp.dot(perp) <= r2;
            }
            case BodyQuery::Shape::Cylinder: {
                // case 8: 0 < t < |to-from| and the perpendicular distance is inside the radius.
                const core::math::Vector3 d = q.to - q.from;
                const float len = d.length();
                if (len <= 1e-4f) return false;
                const core::math::Vector3 axis = d / len;
                const core::math::Vector3 rel = p - q.from;
                const float t = rel.dot(axis);
                if (!(t > 0.f) || t * t >= len * len) return false;
                const core::math::Vector3 perp = rel - axis * t;
                return perp.dot(perp) < q.radius * q.radius;
            }
            case BodyQuery::Shape::Cone: {
                // case 2: 0 < t < |to-from| and |perp|/t < radius/|to-from|.
                const core::math::Vector3 d = q.to - q.from;
                const float len = d.length();
                if (len <= 1e-4f) return false;
                const core::math::Vector3 axis = d / len;
                const core::math::Vector3 rel = p - q.from;
                const float t = rel.dot(axis);
                if (!(t > 0.f) || t * t >= len * len) return false;
                const core::math::Vector3 perp = rel - axis * t;
                return perp.dot(perp) / (t * t) < (q.radius * q.radius) / (len * len);
            }
            case BodyQuery::Shape::Box: {
                // OBB: bring the point into the box frame (rows/columns caveat is irrelevant for a
                // symmetric box as long as we use the same rotation as the overlap query).
                const core::math::Vector3 local = q.rot.inverse().rotate(p - q.from);
                return std::abs(local.x) <= q.half.x && std::abs(local.y) <= q.half.y
                       && std::abs(local.z) <= q.half.z;
            }
            case BodyQuery::Shape::Object:
            case BodyQuery::Shape::Unit: {
                OOBB b{};
                if (q.shape == BodyQuery::Shape::Object) {
                    if (!q.object) return false;
                    b = q.object->oobb();
                } else {
                    if (!q.unit || !GameObject::isLive(q.unit)) return false;
                    b = q.unit->oobb();
                }
                const core::math::Vector3 half = b.size() * 0.5f;
                if (half.x <= 0.f || half.y <= 0.f || half.z <= 0.f) return false;
                const core::math::Vector3 d = p - b.center();
                return std::abs(d.x) <= half.x && std::abs(d.y) <= half.y && std::abs(d.z) <= half.z;
            }
            default:
                return false;
        }
    }

    // World:find_bodies / Unit:find_bodies -> body handles (answer :unit()/:extension()).
    static sol::table findBodiesTable(sol::this_state ts, const sol::variadic_args& va) {
        sol::state_view l(ts);
        sol::table out = l.create_table();
        int n = 1;
        for (const BodyHit& h : runBodyQuery(parseBodyQuery(va)))
            out[n++] = unitBodyByIndex(*h.unit, ts, static_cast<int>(h.index));
        return out;
    }

    // World:find_units -> the distinct owning units of the same hits. Without the "intersect" flag
    // this runs the point-in-shape test over unit positions.
    static sol::table findUnitsTable(sol::this_state ts, const sol::variadic_args& va) {
        sol::state_view l(ts);
        sol::table out = l.create_table();
        const BodyQuery q = parseBodyQuery(va);
        if (q.shape == BodyQuery::Shape::None) return out;
        int n = 1;
        if (!q.intersectMode) {
            auto* um = core::Scene::instance()->unitManager();
            if (!um) return out;
            for (const auto& u : um->getUnits()) {
                GameObject* p = u.get();
                if (!p || !GameObject::isLive(p) || p == q.exclude) continue;
                if (q.hasCategoryMask
                    && !world::objectMembership().matches(p, q.categoryMask)) continue;
                if (!pointInBodyQuery(q, p->getPosition())) continue;
                out[n++] = luaUnit(p);
            }
            return out;
        }
        std::vector<GameObject*> seen;
        for (const BodyHit& h : runBodyQuery(q)) {
            if (std::find(seen.begin(), seen.end(), h.unit) != seen.end()) continue;
            seen.push_back(h.unit);
            out[n++] = luaUnit(h.unit);
        }
        return out;
    }

    // PETROL_MOVER_DEBUG diagnostic: explain a mover ground ray that came back EMPTY.
    // PlayerStandard:_update_ground_ray is the only thing deciding _state_data.in_air, and in_air
    // forbids the jump outright (_check_action_jump), so "the jump never starts here" and "this
    // query returned nil here" are the same event. Every filter between the physics result and Lua
    // is named separately, because a miss can mean four very different things: no geometry found at
    // all, a body with no owning unit, a unit outside slot_mask player_ground_check (1,11,15,39), or
    // a body carrying collides_with_mover="false". Guessing between those is what stalled this bug.
    static void groundRayDebugExplainMiss(const RayQuery& q,
                                          const std::vector<physics::RaycastHit>& hits) {
        static const bool on = std::getenv("PETROL_MOVER_DEBUG") != nullptr;
        if (!on) return;
        bool wantsMover = false;
        for (const uint64_t rt : q.rayTypes) if (world::RayCastService::isMoverRayType(rt)) { wantsMover = true; break; }
        if (!wantsMover || q.sphereCastRadius <= 0.f) return;   // only the ground ray, not bullets
        // A miss while airborne is CORRECT and constant, so unconditional logging would bury the
        // interesting case. Print the first few, then one in every 300.
        static unsigned n = 0;
        if (++n > 5 && n % 300 != 0) return;
        std::printf("[gndray] MISS #%u from(%.1f,%.1f,%.1f) to(%.1f,%.1f,%.1f) r=%.1f "
                    "slot_mask=%s%llu raw_hits=%zu\n",
                    n, q.from.x, q.from.y, q.from.z, q.to.x, q.to.y, q.to.z, q.sphereCastRadius,
                    q.hasCategoryMask ? "" : "(none) ",
                    static_cast<unsigned long long>(q.categoryMask), hits.size());
        for (const auto& h : hits) {
            GameObject* u = GameObject::byBody(h.body);
            const char* why = "PASSED?";                 // should be unreachable — it would mean the
            if (!u)                        why = "no owning unit";   // filters accepted it after all
            else if (!GameObject::isLive(u))     why = "unit not live";
            else if (q.hasCategoryMask
                     && !world::objectMembership().matches(u, q.categoryMask))
                why = "outside slot_mask";
            else {
                bool ignored = false;
                for (const GameObject* ig : q.ignore) if (ig == u) ignored = true;
                if (ignored) why = "ignore_unit";
                else if (u->bodyById(h.body)
                         && !diesel::physicsMetadata().collidesWithMover(*u, h.body))
                    why = "collides_with_mover=false";
            }
            std::printf("   body %u unit='%s' slot=%d pos(%.1f,%.1f,%.1f) n.z=%.3f -> %s\n",
                        h.body, u ? u->getName().tostring().c_str() : "-",
                        world::objectMembership().categoryOf(u),
                        h.point.x, h.point.y, h.point.z, h.normal.z, why);
        }
        // The sweep finding nothing does NOT by itself say the floor is missing — it could equally
        // be the sweep dropping it (a body the 58-wide sphere already overlaps at t=0, the known I3
        // case). Two control probes separate those, and they are the whole reason this block exists:
        //   thin  — the same segment as a LINE. Finds it => the sweep is at fault, not the level.
        //   deep  — a line 500 down. Finds it only here => there IS a floor, just below the 40-unit
        //           window, i.e. the player is standing on nothing and the mover is holding him up.
        // Neither finding anything means the level simply has no collision at this spot.
        auto& phys = physics::PhysicsWorld::instance();
        const auto probe = [](const char* tag, const std::vector<physics::RaycastHit>& hs) {
            std::printf("   [%s] %zu hit(s)\n", tag, hs.size());
            for (const auto& h : hs) {
                GameObject* u = GameObject::byBody(h.body);
                std::printf("      body %u unit='%s' slot=%d pos(%.1f,%.1f,%.1f) n.z=%.3f\n",
                            h.body, u ? u->getName().tostring().c_str() : "-",
                            world::objectMembership().categoryOf(u),
                            h.point.x, h.point.y, h.point.z, h.normal.z);
            }
        };
        probe("thin", phys.raycastAll(q.from, q.to));
        probe("deep", phys.raycastAll(q.from, {q.from.x, q.from.y, q.from.z - 500.f}));
        // The decisive correlation. [movergnd] showed the mover standing exactly on the floor
        // (z=26.0, drop 0.0) at the very xy where Lua's ray was cast from a `self._pos` some 20-60
        // HIGHER, but the two diagnostics sampled different instants, so that comparison did not
        // hold. Print both at the SAME instant: `self._pos` comes from unit:position(), and
        // stepMovers writes mover->position() into exactly that, so unit and mover MUST agree.
        // Whichever of the three (ray origin / unit / mover) is the odd one out names the culprit.
        for (const auto& [mu, mv] : s_movers) {
            if (!mu || !mv) continue;
            const core::math::Vector3 up = mu->getPosition();
            std::printf("   [mover] unit='%s' unitPos(%.1f,%.1f,%.1f) moverPos(%.1f,%.1f,%.1f) "
                        "grounded=%d rayOrigin.z=%.1f\n",
                        mu->getName().tostring().c_str(), up.x, up.y, up.z,
                        mv->position().x, mv->position().y, mv->position().z,
                        mv->standing() ? 1 : 0, q.from.z);
        }
    }

    // One entry of a raycast result, shaped the way Lua reads it (hit.unit / hit.body /
    // hit.position). The actual "should this hit be reported, and what does it resolve to" decision
    // is world::RayCastService::filterHit() (unit resolution, live/slot-mask/ignore/ray-type
    // filtering) — this function only builds the sol::table from that result, since that step
    // inherently needs sol2 (unit:body(name) is a Lua call).
    static sol::object makeRayHit(sol::this_state ts, const physics::RaycastHit& h, const RayQuery& q) {
        const std::optional<world::RayHitResult> resolved = world::RayCastService::filterHit(h, q);
        if (!resolved) return sol::lua_nil;

        sol::state_view l(ts);
        sol::table hit = l.create_table();
        hit["unit"] = luaUnit(resolved->unit);
        hit["position"] = resolved->point;
        hit["normal"] = resolved->normal;
        hit["distance"] = resolved->distance;
        // `ray` is the shot's unit direction. Damage and impact code derive everything directional
        // from it (CopActionHurt's direction_vec, GameplayCentralManager:play_impact_flesh), so
        // leaving it out threw inside the damage chain the moment bullets started connecting.
        hit["ray"] = resolved->direction;
        // hit.body must be the same handle unit:body(name) hands out — Lua calls
        // Body.has_ray_type on it and stores extensions there.
        sol::userdata ud = sol::make_object(ts, resolved->unit);
        if (sol::protected_function bodyFn = ud["body"]; bodyFn.valid()) {
            if (auto r = bodyFn(ud, resolved->bodyName); r.valid()) hit["body"] = r.get<sol::object>();
        }
        return hit;
    }

    // A safe "null object": any method call or field access returns a no-op function, so Lua
    // chains like `unit:digital_gui:show_rank(rank)` or `gui.refresh_gui(...)` don't crash on
    // engine extensions we don't implement. Truthy, so `and` guards still pass.
    static sol::object makeNullObject(sol::state_view lua) {
        sol::table t = lua.create_table();
        sol::table mt = lua.create_table();
        mt.set_function(sol::meta_function::index, [](sol::this_state ts, sol::object, sol::object) {
            return sol::make_object(ts, [](sol::variadic_args) {});
        });
        t[sol::metatable_key] = mt;
        return t;
    }

    void tickPhysicsEffects(double timeSeconds, float dt) {
        diesel::physics_effect::update(static_cast<float>(timeSeconds), dt);
    }

    void clearWorldStubs() {
        diesel::physics_effect::clearAll();
        // Application:exec recreates the Lua state; the ViewportManager and every camera/viewport are
        // rebuilt by the new state's Setup/PlayerCamera. Drop the old state's viewports so stale menu
        // cameras (character-preview @ (200,0,0), etc.) don't leak into gameplay and get rendered on
        // top of the player view — overlapping full-screen 3D passes collide in the depth buffer and
        // gray out the world.
        auto* world = core::Scene::instance();
        if (world) {
            world->clearRenderCameras();
            world->setUnitDeletionHandler(nullptr);
        }
        s_viewports.clear();
        s_unit_extensions.clear();
        s_disabledExtUpdates.clear();
        s_bodyHandles.clear();
        s_movers.clear();
        s_moverOffsets.clear();
        s_bodyCollisionCallbacks.clear();
        s_moverCollisionCallbacks.clear();
        s_bodyActivityCallbacks.clear();
        physics::PhysicsWorld::instance().clearBodyActivityEvents();
        // These hold sol::object refs into the Lua state, so they must be released here with the rest
        // (a stale ref outliving the state is what caused the atexit sol unref crash before).
        s_unitTimers.clear();
        s_unitAnimTimers.clear();
        s_unitData.clear();
        s_wireData.clear();
        s_missionElementData.clear();
        s_aiEditorData.clear();
        // Сбрасываем ДО того, как ScriptEngine::resetForExec снесёт Lua-стейт: pending-поиски
        // держат захваченные sol::protected_function. reset() гасит их без вызова колбэков,
        // поэтому выгрузка уровня никогда не стреляет протухшим result_clbk в мёртвый стейт.
        // Навигационное состояние принадлежит теперь Diesel-модулю, а не core::Scene, поэтому
        // сброс идёт напрямую через navSys() и происходит как при resetForExec (cleanup
        // ScriptEngine), так и в DieselEngineModule::shutdown() до выгрузки модуля.
        navSys().reset();
        clearNavLinkObjects();
    }

    void updateViewports(sol::state_view lua) {
        auto* world = core::Scene::instance();
        if (!world) return;
        world->clearRenderCameras();

        // Tick every viewport's Director regardless of activity (cheap; keeps camera
        // animations/shakers advancing even for a viewport that isn't currently rendering).
        for (auto& vp : s_viewports) if (vp) vp->update();

        // Source render cameras from the game's REALLY-ACTIVE viewport list, NOT isActive().
        // isActive() mirrors set_LOD_active — the LOD flag, which is not the render gate: the
        // engine renders exactly the viewports ViewportManager:render iterates over, i.e.
        // _all_really_active. The priority arbitration (ManagerBase:_prioritize_and_activate)
        // runs synchronously in Lua on every set_active, so reading the list each frame is
        // always current and we add zero priority logic here.
        sol::object mgrs = lua["managers"];
        if (!mgrs.is<sol::table>()) return;                        // managers not up yet (early frames)
        sol::object vpmObj = mgrs.as<sol::table>()["viewport"];
        if (!vpmObj.is<sol::table>()) return;
        sol::table vpm = vpmObj;

        sol::object allObj = vpm["all_really_active_viewports"];
        if (!allObj.is<sol::protected_function>()) return;
        sol::protected_function all = allObj;
        auto res = all(vpm);                                       // self call
        if (!res.valid()) return;
        sol::object listObj = res;
        if (!listObj.is<sol::table>()) return;
        sol::table active = listObj;

        for (auto& kv : active) {
            sol::object svpObj = kv.second;                        // a _ScriptViewport (Lua table)
            if (!svpObj.is<sol::table>()) continue;
            sol::table svp = svpObj;
            sol::object camFnObj = svp["camera"];                  // _ScriptViewport:camera() -> native Camera*
            if (!camFnObj.is<sol::protected_function>()) continue;
            sol::protected_function camFn = camFnObj;
            auto camRes = camFn(svp);
            if (!camRes.valid()) continue;
            sol::object camObj = camRes;
            if (camObj.is<render::Camera*>())
                world->addRenderCamera(camObj.as<render::Camera*>());
        }
    }

    static sol::table makePostEffect(sol::state_view l) {
        auto noop = [](sol::table, sol::variadic_args) {};
        auto aliveTrue = [](sol::table) { return true; };
        sol::table mat = l.create_table();
        mat["set_variable"] = noop;
        mat["alive"] = aliveTrue;
        sol::table modifier = l.create_table();
        modifier["material"] = [mat](sol::table) { return mat; };
        modifier["set_visibility"] = noop;
        modifier["set_alpha"] = noop;
        modifier["alive"] = aliveTrue;
        sol::table effect = l.create_table();
        effect["material"] = [mat](sol::table) { return mat; };
        effect["modifier"] = [modifier](sol::table, sol::variadic_args) { return modifier; };
        effect["set_visibility"] = noop;
        effect["set_alpha"] = noop;
        effect["alive"] = aliveTrue;
        return effect;
    }

    // Convert an authored string into a typed Lua value. Shared by .unit vars and animation-key
    // callback parameters so both bridges agree: booleans first, then a fully consumed number,
    // otherwise the original string.
    static sol::object coerceLuaStringValue(sol::state_view& l, const std::string& s) {
        if (s == "true") return sol::make_object(l, true);
        if (s == "false") return sol::make_object(l, false);
        if (!s.empty()) {
            char* end = nullptr;
            const double num = std::strtod(s.c_str(), &end);
            if (end == s.c_str() + s.size()) return sol::make_object(l, num);
        }
        return sol::make_object(l, s);
    }

    static sol::object buildVarValue(sol::state_view& l, const UnitVar& var);

    // Apply a var onto a target table: named vars set a keyed field, unnamed
    // vars (table array elements) are appended at the next integer index.
    static void assignVar(sol::state_view& l, sol::table target, int& arrayIndex, const UnitVar& var) {
        sol::object value = buildVarValue(l, var);
        if (var.name.empty())
            target[arrayIndex++] = value;
        else
            target[var.name] = value;
    }

    static sol::object buildVarValue(sol::state_view& l, const UnitVar& var) {
        if (!var.isTable)
            return coerceLuaStringValue(l, var.value);
        sol::table t = l.create_table();
        int arrayIndex = 1;
        for (const auto& child : var.children)
            assignVar(l, t, arrayIndex, child);
        return t;
    }

    // Instantiate the .unit script extensions for a freshly spawned unit, mirroring
    // the engine: create an instance table, set its metatable to the named Lua
    // class, apply the declared vars, then call init(unit). Each init is protected
    // so a failing extension doesn't abort the spawn or take down the others.
    static void instantiateUnitExtensions(sol::state_view l, GameObject& unit) {
        sol::table extTable = l.create_table();
        // Register the (initially empty) extension table on the unit BEFORE running any init, so
        // cross-extension access during init resolves — Diesel registers each extension on the unit
        // as it is created, so a later extension's init (e.g. CopSound reads unit:base()._tweak_table,
        // PlayerSound calls unit:base():post_init()) sees the already-built earlier ones. The .unit
        // lists extensions in dependency order (base early), and we store each inst BEFORE its init.
        s_unit_extensions[&unit] = extTable;

        // Animation <key> events. The neutral state machine lives in src/render (no sol2) and emits
        // typed AnimKeyEvent records; this Diesel compatibility adapter translates them into the
        // scripting layer's calls:
        //   * Callback events -> unit:<className>:<callback>(unit, param1, param2, param3)
        //   * Extension events -> unit:anim_data()[extensionKey] = extensionValue
        // This is the mechanism Diesel uses to spawn/link/despawn the first-person mask
        // (spawn_mask / relink_mask / unspawn_mask) and to chain the weapon equip animation off
        // the mask state's exit key. Params are typed: the data writes numbers as text
        // (param2="1.0"), and the callees do arithmetic on them.
        unit.animStateMachine().setKeyEventHandler(
            [u = &unit](const render::AnimKeyEvent& ev) {
                if (!GameObject::isLive(u)) return;
                const auto eit = s_unit_extensions.find(u);
                if (eit == s_unit_extensions.end()) return;
                // Authored `set_extension="anim_data"` keys carry no callback: mirror the flag
                // onto unit:anim_data() directly. "true"/"false" become real booleans — the Lua
                // corpus reads them with bare `if anim_data.drop then`, which a string "false"
                // would satisfy wrongly.
                if (ev.kind == render::AnimKeyEvent::Kind::Extension) {
                    sol::object adObj = eit->second["anim_data"];
                    sol::table ad;
                    if (adObj.is<sol::table>()) {
                        ad = adObj.as<sol::table>();
                    } else {
                        ad = sol::state_view(eit->second.lua_state()).create_table();
                        eit->second["anim_data"] = ad;
                    }
                    if (ev.extensionValue == "true")       ad[ev.extensionKey] = true;
                    else if (ev.extensionValue == "false") ad[ev.extensionKey] = false;
                    else if (!ev.extensionValue.empty())   ad[ev.extensionKey] = ev.extensionValue;
                    return;
                }
                const std::string& className = ev.className;
                const std::string& cb = ev.callback;
                const std::string& p1 = ev.param1;
                const std::string& p2 = ev.param2;
                const std::string& p3 = ev.param3;
                sol::object extObj = eit->second[className.empty() ? std::string("base") : className];
                if (!extObj.is<sol::table>()) return;
                sol::table ext = extObj.as<sol::table>();
                sol::object fnObj = ext[cb];
                if (!fnObj.is<sol::protected_function>()) return;

                sol::state_view l(ext.lua_state());

                // Diesel hands the UNIT to an animation callback before the <key> parameters —
                // `function PlayerAnimationData:anim_clbk_base_empty(unit)`. Calling with the
                // parameters alone left `unit` nil and every such callback threw on its first line.
                const sol::object unitObj = sol::make_object(l, luaUnit(u));
                const sol::protected_function fn = fnObj.as<sol::protected_function>();
                const sol::protected_function_result r =
                    !p3.empty() ? fn(ext, unitObj, coerceLuaStringValue(l, p1),
                                     coerceLuaStringValue(l, p2), coerceLuaStringValue(l, p3))
                  : !p2.empty() ? fn(ext, unitObj, coerceLuaStringValue(l, p1),
                                     coerceLuaStringValue(l, p2))
                  : !p1.empty() ? fn(ext, unitObj, coerceLuaStringValue(l, p1))
                                : fn(ext, unitObj);
                if (!r.valid()) {
                    static int errc = 0;
                    if (errc++ < 20) {
                        const sol::error e = r;
                        std::printf("[anim_key] %s:%s failed: %s\n", className.c_str(), cb.c_str(), e.what());
                    }
                }
            });

        const auto& unitExtensions =
            diesel::DieselUnitMetadataRegistry::instance()->extensions(unit.getName().raw_hash());
        unit.componentState().setComponentCount(unitExtensions.size());
        for (const auto& spec : unitExtensions) {
            sol::object clsObj = l[spec.className];
            if (!clsObj.is<sol::table>()) {
                printf("[spawn_unit] extension '%s': class '%s' not found, skipping\n",
                       spec.name.c_str(), spec.className.c_str());
                continue;
            }
            sol::table cls = clsObj.as<sol::table>();
            sol::table inst = l.create_table();
            inst[sol::metatable_key] = cls;

            int arrayIndex = 1;
            for (const auto& var : spec.vars)
                assignVar(l, inst, arrayIndex, var);

            extTable[spec.name] = inst; // store before init so unit:<name>() works during sibling inits

            // PETROL_BRAIN_DEBUG diagnostic: does this unit even get a "brain" extension, and with
            // which class? Civilians never showing civilianlogic/coplogicidle in the log has exactly
            // two possible root causes — no brain extension at spawn, or one that spawns but whose
            // logic never advances past its initial state. This answers the first half.
            if (spec.name == "brain") {
                static const bool on = std::getenv("PETROL_BRAIN_DEBUG") != nullptr;
                if (on) {
                    std::printf("[brain_debug] spawn unit='%s' model='%s' brain_class='%s'\n",
                                unit.getName().tostring().c_str(), unit.modelPath().c_str(),
                                spec.className.c_str());
                }
            }

            // base:post_init is triggered BOTH by a sibling extension's init (Diesel convention:
            // the last extension, e.g. CopSound:init, ends with unit:base():post_init()) AND by our
            // explicit phase-2 call below. Make it idempotent so the cascade runs exactly once — a
            // double run re-calls _reset_logic_data AFTER set_init_logic and wipes the AI brain's
            // logic_data.internal_data (set_init_logic is then skipped because _current_logic is set).
            if (spec.name == "base") {
                sol::object piObj = cls["post_init"];
                if (piObj.is<sol::protected_function>()) {
                    sol::protected_function origPi = piObj;
                    inst["post_init"] = [origPi](sol::table self, sol::variadic_args va) mutable {
                        if (self.get_or("_petrol_post_init_done", false)) return;
                        self["_petrol_post_init_done"] = true;
                        if (const auto r = origPi(self, va); !r.valid()) {
                            const sol::error e = r;
                            std::printf("[spawn_unit] base:post_init failed: %s\n", e.what());
                        }
                    };
                }
            }

            sol::object initObj = cls["init"];
            if (initObj.is<sol::protected_function>()) {
                sol::protected_function init = initObj;
                if (const auto res = init(inst, luaUnit(unit)); !res.valid()) {
                    const sol::error err = res;
                    printf("[spawn_unit] extension '%s' (%s) init failed: %s\n",
                           spec.name.c_str(), spec.className.c_str(), err.what());
                }
            }

            // Restore declared vars that init consumed and left nil. RaycastWeaponBase:init does
            //     self._name_id = self.name_id or "amcar"
            //     self.name_id  = nil
            // but PlayerStandard:_start_action_reload later reads `weapon.name_id` to build the
            // redirect, and the shipped data keys those on the FULL weapon id
            // (<to name="reload_not_empty_glock_17" .../>). With the var cleared the game asked for
            // "reload_not_empty_nil", which matches no transition — hence no reload animation.
            // Only nil-valued vars are re-applied, so anything init computed from a var is untouched.
            {
                int restoreIndex = 1;
                for (const auto& var : spec.vars) {
                    if (var.name.empty()) continue;
                    if (inst[var.name].valid()) continue;   // init kept (or computed) a value
                    assignVar(l, inst, restoreIndex, var);
                }
            }
        }

        // Second phase: post_init. Diesel creates all extensions (init), then runs the BASE
        // extension's post_init, which cascades post_init to the others (CopBase/PlayerBase:post_init
        // -> unit:movement():post_init(), unit:brain():post_init(), ...). This is where cross-extension
        // refs get wired (e.g. CopMovement._ext_brain = unit:brain()), so it must run only after every
        // extension is stored and reachable via unit:<name>() (the generic __index dispatch).
        sol::object baseExt = extTable["base"];
        if (baseExt.is<sol::table>()) {
            sol::object piObj = baseExt.as<sol::table>()["post_init"];
            if (piObj.is<sol::protected_function>()) {
                sol::protected_function pi = piObj;
                if (const auto res = pi(baseExt); !res.valid()) {
                    const sol::error err = res;
                    printf("[spawn_unit] base:post_init failed: %s\n", err.what());
                }
            }
        }
    }

    static sol::object getExtension(GameObject& u, const std::string& name) {
        // PETROL_INTERACT_DEBUG (reused): does Lua ever even ASK for a unit's "interaction"
        // extension? Answers a narrower question than the raycast diag above — whether
        // PlayerStandard's interact check reaches this accessor at all for a given unit, before
        // worrying about what it does with the result.
        auto it = s_unit_extensions.find(&u);
        if (name == "interaction") {
            static const bool on = std::getenv("PETROL_INTERACT_DEBUG") != nullptr;
            if (on) {
                const bool exists = it != s_unit_extensions.end() && it->second[name].valid();
                std::printf("[interaction()] unit='%s' model='%s' hasExt=%d\n",
                            u.getName().tostring().c_str(), u.modelPath().c_str(), exists ? 1 : 0);
            }
        }
        if (it == s_unit_extensions.end()) return sol::nil;
        sol::object val = it->second[name];
        return val.valid() ? val : sol::nil;
    }

    // set_extension_update[_enabled](name, enabled): toggle an extension's per-frame update. Diesel
    // runs every extension by default; false opts one out. Name is an Idstring ("base"/"camera"/...).
    static void setExtUpdate(GameObject& u, sol::variadic_args va) {
        if (va.size() < 2) return;
        std::string name;
        if (va[0].is<std::string>())         name = va[0].as<std::string>();
        else if (va[0].is<core::Idstring>()) name = va[0].as<core::Idstring>().s();
        if (name.empty()) return;
        const bool enabled = va[1].is<bool>() ? va[1].as<bool>() : true;
        if (name == "brain" && std::getenv("PETROL_BRAIN_DEBUG")) {
            std::printf("[brain_debug] set_extension_update_enabled unit='%s' model='%s' enabled=%d\n",
                        u.getName().tostring().c_str(), u.modelPath().c_str(), enabled);
        }
        if (enabled) s_disabledExtUpdates[&u].erase(name);
        else         s_disabledExtUpdates[&u].insert(name);
    }

    // Engine extension-update loop: call extension:update(unit, t, dt) on every unit extension that
    // has an update() and isn't disabled. Diesel's native engine drives this each frame (no Lua
    // manager does) — it's what makes PlayerCamera/movement/brain actually tick.
    // The clock an extension's update() must be given. Diesel hands each extension its UNIT's timer
    // (GameObject::timer(), rebindable via set_timer), not the global game timer — and the player's units
    // do rebind it: playermovement.lua:41 and fpcameraplayerbase.lua:14 both call
    // unit:set_timer(managers.player:player_timer()).
    //
    // Passing the game timer to everything mixes two clocks inside one piece of gameplay code.
    // FPCameraPlayerBase:clbk_stance_entered stamps transition.start_t from the PLAYER timer, while
    // _update_stance(t) measured elapsed_t against the GAME timer; the resulting progress is not in
    // [0,1], and the lerp it feeds throws the head and shoulder stances far past their target until
    // the transition finally expires and snaps to the end value. That is the camera diving on crouch
    // and rising on stand, and the hands and weapon leaving the screen while aiming and coming back.
    static std::pair<double, float> unitClock(GameObject* u, double t, float dt) {
        const auto it = s_unitTimers.find(u);
        if (it == s_unitTimers.end()) return {t, dt};
        if (const core::Timer* tm = it->second.is<core::Timer*>() ? it->second.as<core::Timer*>()
                                                                 : nullptr)
            return {tm->time(), tm->delta_time()};
        return {t, dt};
    }

    void updateUnitExtensions(double t, float dt) {
        // QuadField's update drains queued detailed_search completions
        // once per engine frame -- it has no Lua-visible "update" method of its own, so the ENGINE,
        // not any Lua manager, has to drive it. updateUnitExtensions() is already the engine-driven
        // per-frame call this file uses for the equivalent unit-extension tick (see its own comment
        // below), so it's the natural existing drive point rather than adding a new one in
        // Engine.cpp. Drained before the unit extensions below run so a search that completes this
        // frame is visible to the same frame's CopBrain logic, matching the engine's ordering
        // (QuadField::update runs before Lua's own per-frame update callback each frame).
        {
            PETROL_PROFILE_SCOPE("Lua::unitExt::navUpdate");
            navSys().update();
        }

        // Reuse the scratch buffers across frames: updateUnitExtensions runs every frame over every
        // unit extension, so per-frame vector/unordered_map allocations here are pure overhead.
        static std::vector<GameObject*> units;
        units.clear();
        units.reserve(s_unit_extensions.size());
        for (auto& kv : s_unit_extensions) units.push_back(kv.first);
        // s_unit_extensions is an unordered_map keyed by POINTER, so its iteration order varies
        // with allocation addresses -- i.e. between runs of the same level. Extension update order
        // is observable: it decides which cop reserves a cover position or picks a target first.
        // Sort by the unit's own spawn id so a given level plays the same way twice, which is also
        // what makes a bug report reproducible.
        {
            PETROL_PROFILE_SCOPE("Lua::unitExt::prepare");
            std::sort(units.begin(), units.end(), [](const GameObject* a, const GameObject* b) {
                return a->id() < b->id();
            });
        }
        // debug.traceback as the error handler for every extension update below. Worth the two table
        // lookups per frame: an extension error is reported with the Lua stack that threw it, which is
        // the only practical way to locate a fault inside the game's scripts - their chunk line numbers
        // don't line up with our source copies, so the top frame alone is often misleading.
        // Looked up once per frame (not per extension), and freshly each frame so an entrypoint/state
        // swap can't leave us holding a reference into a dead Lua state.
        sol::object tracebackFn;
        if (!units.empty()) {
            auto fit = s_unit_extensions.find(units.front());
            if (fit != s_unit_extensions.end() && !fit->second.empty()) {
                sol::state_view lua(fit->second.lua_state());
                if (sol::object dbg = lua["debug"]; dbg.is<sol::table>()) {
                    if (sol::object tb = dbg.as<sol::table>()["traceback"]; tb.is<sol::function>())
                        tracebackFn = tb;
                }
            }
        }
        static std::vector<std::pair<std::string, sol::table>> exts;
        // Keep string buffers/vector capacity across frames, but never hold sol::table refs past
        // this call: a script state teardown/swap may happen before the next update.
        struct ExtensionRefsGuard {
            std::vector<std::pair<std::string, sol::table>>& entries;
            ~ExtensionRefsGuard() {
                for (auto& entry : entries) entry.second = sol::table();
            }
        } extensionRefsGuard{exts};
        {
            PETROL_PROFILE_SCOPE("Lua::unitExt::dispatch");
        for (GameObject* u : units) {
            auto eit = s_unit_extensions.find(u);
            if (eit == s_unit_extensions.end()) continue;                 // destroyed mid-iteration
            const auto dit = s_disabledExtUpdates.find(u);
            const auto [ut, udt] = unitClock(u, t, dt);
            // Snapshot (name, ext) so an update that mutates the extension set doesn't invalidate us.
            // Reuse the vector and string buffers instead of allocating a fresh vector per unit/frame.
            size_t extCount = 0;
            for (auto& [k, v] : eit->second) {
                if (!k.is<std::string>() || !v.is<sol::table>()) continue;
                const std::string_view key = k.as<std::string_view>();
                if (extCount == exts.size()) {
                    exts.emplace_back();
                }
                exts[extCount].first.assign(key.data(), key.size());
                exts[extCount].second = v.as<sol::table>();
                ++extCount;
            }
            for (size_t extIndex = 0; extIndex < extCount; ++extIndex) {
                auto& [name, ext] = exts[extIndex];
                // PETROL_BRAIN_DEBUG diagnostic (reused): print the brain's _current_logic_name
                // whenever it changes for a given unit. Answers the second half of "does the AI
                // brain simulate anything" — the extension can exist and tick every frame while its
                // logic state machine never leaves its initial logic (or never has one set).
                if (name == "brain") {
                    static const bool on = std::getenv("PETROL_BRAIN_DEBUG") != nullptr;
                    if (on) {
                        static std::unordered_map<GameObject*, std::string> s_lastLogic;
                        sol::object logicNameObj = ext["_current_logic_name"];
                        const std::string logicName = logicNameObj.is<std::string>()
                            ? logicNameObj.as<std::string>() : std::string("<nil>");
                        auto [it2, inserted] = s_lastLogic.try_emplace(u, logicName);
                        if (inserted || it2->second != logicName) {
                            const core::math::Vector3 p = u->getPosition();
                            std::printf("[brain_debug] unit='%s' logic: %s -> %s pos=(%.0f,%.0f,%.0f)\n",
                                        u->getName().tostring().c_str(), it2->second.c_str(), logicName.c_str(),
                                        p.x, p.y, p.z);
                            it2->second = logicName;
                            // Why a civilian bailed: dump cool()/objective/reaction and the last
                            // alert the brain received, at the moment it enters flee/surrender.
                            if (logicName.find("flee") != std::string::npos
                                || logicName.find("surrender") != std::string::npos
                                || logicName.find("intimidated") != std::string::npos) {
                                sol::state_view sv(ext.lua_state());
                                sv["__fd"] = ext;
                                sol::protected_function_result fr = sv.safe_script(R"LUA(
local b=__fd
local d=b._logic_data
local u=d and d.unit
local cool = (u and u:movement() and u:movement().cool) and tostring(u:movement():cool()) or "?"
local id=d and d.internal_data or {}
local obj = d and d.objective
local objt = obj and obj.type or "none"
local att = d and d.attention_obj
local ar = att and tostring(att.reaction) or "none"
local la = b._last_alert or (id and id.last_alert)
return string.format("cool=%s obj=%s attReact=%s alarmed=%s alert=%s",
  cool, tostring(objt), ar, tostring(d and d.alarmed), tostring(la))
)LUA", sol::script_pass_on_error);
                                sv["__fd"] = sol::lua_nil;
                                std::string fl;
                                if (fr.valid()) fl = fr.get_type() == sol::type::string ? fr.get<std::string>() : std::string("<?>");
                                else { const sol::error e = fr; fl = std::string("err: ") + e.what(); }
                                std::printf("[brain_debug] unit='%s' bail-cause %s\n",
                                            u->getName().tostring().c_str(), fl.c_str());
                                std::fflush(stdout);
                            }
                        }
                        // Same reuse, one level deeper: civilianlogicsurrender/coplogicintimidated
                        // gate hands_up -> hands_back -> tied progression entirely on
                        // unit:anim_data().hands_up/.hands_back/.tied/.drop becoming true after each
                        // action_request. If those flags never flip, the logic is stuck re-requesting
                        // the same first action forever — which is exactly "only raises hands, never
                        // converts" from the outside. Print the flags whenever any of them changes.
                        {
                            static std::unordered_map<GameObject*, std::string> s_lastAnimFlags;
                            sol::object animDataObj = getExtension(*u, "anim_data");
                            std::string flags;
                            if (animDataObj.is<sol::table>()) {
                                sol::table ad = animDataObj.as<sol::table>();
                                static const char* keys[] = {"drop", "tied", "hands_up", "hands_back",
                                                              "hands_tied", "react", "panic", "halt", "idle"};
                                for (const char* k : keys) {
                                    sol::object v = ad[k];
                                    if (v.valid() && v.get_type() != sol::type::lua_nil) {
                                        flags += k;
                                        flags += "=";
                                        flags += v.is<bool>() ? (v.as<bool>() ? "true" : "false")
                                                               : std::string("?");
                                        flags += " ";
                                    }
                                }
                            } else {
                                flags = "<no anim_data ext>";
                            }
                            auto [it3, inserted3] = s_lastAnimFlags.try_emplace(u, flags);
                            if (inserted3 || it3->second != flags) {
                                std::printf("[brain_debug] unit='%s' anim_data: %s\n",
                                            u->getName().tostring().c_str(), flags.c_str());
                                it3->second = flags;
                            }
                        }
                        // A brain can have a valid logic table yet never run CopBrain:update if
                        // `set_extension_update_enabled("brain", false)` left it in the disabled
                        // map. Record that boundary once per transition before the loop's `continue`
                        // below so an absent post-update detection snapshot is diagnosable.
                        {
                            const bool disabled = dit != s_disabledExtUpdates.end()
                                && dit->second.count(name) != 0;
                            static std::unordered_map<GameObject*, bool> s_lastBrainDisabled;
                            const auto [it4, inserted4] = s_lastBrainDisabled.try_emplace(u, disabled);
                            if (inserted4 || it4->second != disabled) {
                                std::printf("[brain_debug] unit='%s' update_enabled=%d\n",
                                            u->getName().tostring().c_str(), !disabled);
                                it4->second = disabled;
                            }
                        }
                    }
                }
                // PETROL_BRAIN_DEBUG: enemies/civilians run CopBrain:update DISABLED (detection is
                // driven off EnemyManager's queued CopLogicIdle.queued_update instead), so the
                // post-update probe below never sees them. Sample their detection state here, on the
                // disabled path, before the `continue`.
                static const bool brainDebug = std::getenv("PETROL_BRAIN_DEBUG") != nullptr;
                if (name == "brain" && brainDebug
                    && dit != s_disabledExtUpdates.end() && dit->second.count(name)) {
                    static std::unordered_map<GameObject*, unsigned> s_dTick;
                    if (s_dTick[u]++ % 90 == 0) {
                        if (sol::object ld = ext["_logic_data"]; ld.is<sol::table>()) {
                            sol::table d = ld.as<sol::table>();
                            const std::string unS = u->getName().tostring();
                            std::string tid = "<none>";
                            if (sol::object to = d["team"]; to.is<sol::table>())
                                if (sol::object i = to.as<sol::table>()["id"]; i.is<std::string>()) tid = i.as<std::string>();
                            int det = -1;
                            if (sol::object ao = d["detected_attention_objects"]; ao.is<sol::table>()) {
                                det = 0; for (auto&& _ : ao.as<sol::table>()) { (void)_; ++det; }
                            }
                            sol::state_view sv(ext.lua_state());
                            sv["__gd"] = d;
                            sol::protected_function_result cr = sv.safe_script(R"LUA(
local d=__gd
local mv=d.unit:movement()
local hp=mv:m_head_pos()
local fwd=mv:m_head_rot():z()
local list=managers.groupai:state():get_AI_attention_objects_by_filter(d.SO_access_str, d.team)
local n=0; local best,bd
for k,info in pairs(list or {}) do
  n=n+1
  if k~=d.key and info and info.handler then
    local ap=info.handler:get_detection_m_pos()
    local dd=mvector3.distance(hp,ap)
    if not bd or dd<bd then bd,best=dd,info end
  end
end
if not best then return string.format("filtered=%d no-candidate", n) end
local ap=best.handler:get_detection_m_pos()
local dir=Vector3(ap.x-hp.x,ap.y-hp.y,ap.z-hp.z); mvector3.normalize(dir)
local ang=mvector3.angle(fwd,dir)
local s1=best.handler:get_attention(d.SO_access,nil,nil,d.team)
local s2=best.handler:get_attention(d.SO_access,nil,nil,nil)
local tt = best.unit and best.unit:base() and best.unit:base()._tweak_table or "?"
return string.format("filtered=%d target=%s dis=%.0f fovAng=%.0f getAtt(team)=%s getAtt(noTeam)=%s head=(%.0f,%.0f,%.0f) fwd=(%.2f,%.2f,%.2f)",
  n, tostring(tt), bd, ang, s1 and tostring(s1.reaction) or "NIL", s2 and tostring(s2.reaction) or "NIL",
  hp.x,hp.y,hp.z, fwd.x,fwd.y,fwd.z)
)LUA", sol::script_pass_on_error);
                            sv["__gd"] = sol::lua_nil;
                            std::string cl;
                            if (cr.valid()) cl = cr.get_type() == sol::type::string ? cr.get<std::string>() : std::string("<non-string>");
                            else { const sol::error e = cr; cl = std::string("err: ") + e.what(); }
                            std::printf("[brain_debug] unit='%s' DISABLED-gate team=%s det=%d %s\n",
                                        unS.c_str(), tid.c_str(), det, cl.c_str());
                            std::fflush(stdout);
                        }
                    }
                }
                if (dit != s_disabledExtUpdates.end() && dit->second.count(name)) continue;
                sol::object upd = ext["update"];
                if (!upd.is<sol::protected_function>()) continue;
                sol::protected_function pf = tracebackFn.valid()
                                                 ? sol::protected_function(upd.as<sol::function>(), tracebackFn)
                                                 : upd.as<sol::protected_function>();
                if (const auto r = pf(ext, u, ut, udt); !r.valid()) {
                    // Keyed per distinct message, not a single shared cap: one hot extension
                    // spamming the same error (e.g. weaponlaser.lua's set_final_position) used to
                    // exhaust a single global counter in the first second of play, silently
                    // hiding every other extension's errors for the rest of the session.
                    static std::unordered_map<std::string, int> s_errCounts;
                    const sol::error e = r;
                    const std::string msg = name + ": " + e.what();
                    if (s_errCounts[msg]++ < 5) std::printf("[ext_update] %s\n", msg.c_str());
                }
                // PETROL_BRAIN_DEBUG: sample the actual output of CopLogicBase's detection loop
                // after its update. This distinguishes an empty GroupAI attention registry from
                // a candidate rejected by FOV/LOS, without changing the shipped Lua logic.
                if (name == "brain") {
                    static const bool on = std::getenv("PETROL_BRAIN_DEBUG") != nullptr;
                    if (on) {
                        sol::object logicDataObj = ext["_logic_data"];
                        if (logicDataObj.is<sol::table>()) {
                            sol::table logicData = logicDataObj.as<sol::table>();
                            int total = 0, identified = 0, verified = 0;
                            sol::object detectedObj = logicData["detected_attention_objects"];
                            if (detectedObj.is<sol::table>()) {
                                for (auto& [_, value] : detectedObj.as<sol::table>()) {
                                    if (!value.is<sol::table>()) continue;
                                    ++total;
                                    const sol::table info = value.as<sol::table>();
                                    if (info.get_or("identified", false)) ++identified;
                                    if (info.get_or("verified", false)) ++verified;
                                }
                            }
                            sol::object maskObj = logicData["visibility_slotmask"];
                            const uint64_t mask = maskObj.is<SlotMask>() ? maskObj.as<SlotMask>().bits
                                : maskObj.get_type() == sol::type::number ? maskObj.as<uint64_t>()
                                : 0ull;
                            sol::object accessMaskObj = logicData["SO_access"];
                            const uint64_t accessMask = accessMaskObj.get_type() == sol::type::number
                                ? accessMaskObj.as<uint64_t>() : 0ull;
                            sol::object accessNameObj = logicData["SO_access_str"];
                            const std::string accessName = accessNameObj.is<std::string>()
                                ? accessNameObj.as<std::string>() : std::string("<non-string>");
                            // Query the same GroupAI registry CopLogicBase consumes. `all` tells
                            // whether the player ever registered an AIAttentionObject; `filtered`
                            // tells whether this brain's own SO_access string admits it.
                            int allAttention = -1, filteredAttention = -1, pendingIdleDetectionTasks = -1;
                            sol::state_view state(ext.lua_state());
                            sol::object managersObj = state["managers"];
                            if (managersObj.is<sol::table>()) {
                                sol::table managers = managersObj.as<sol::table>();
                                sol::object enemyObj = managers["enemy"];
                                if (enemyObj.is<sol::table>()) {
                                    sol::object tasksObj = enemyObj.as<sol::table>()["_queued_tasks"];
                                    if (tasksObj.is<sol::table>()) {
                                        pendingIdleDetectionTasks = 0;
                                        for (auto& [_, value] : tasksObj.as<sol::table>()) {
                                            if (!value.is<sol::table>()) continue;
                                            sol::object idObj = value.as<sol::table>()["id"];
                                            if (idObj.is<std::string>()
                                                && idObj.as<std::string>().starts_with("CopLogicIdle.update"))
                                                ++pendingIdleDetectionTasks;
                                        }
                                    }
                                }
                                sol::object groupAiObj = managers["groupai"];
                                if (groupAiObj.is<sol::table>()) {
                                    sol::table groupAi = groupAiObj.as<sol::table>();
                                    sol::object stateFnObj = groupAi["state"];
                                    if (stateFnObj.is<sol::protected_function>()) {
                                        if (auto stateResult = stateFnObj.as<sol::protected_function>()(groupAi);
                                            stateResult.valid()) {
                                            sol::object groupStateObj = stateResult.get<sol::object>();
                                            if (groupStateObj.is<sol::table>()) {
                                                sol::table groupState = groupStateObj.as<sol::table>();
                                                const auto countTable = [](sol::object tableObj) -> int {
                                                    if (!tableObj.is<sol::table>()) return -1;
                                                    int count = 0;
                                                    for (auto&& _ : tableObj.as<sol::table>()) { (void)_; ++count; }
                                                    return count;
                                                };
                                                sol::object allFnObj = groupState["get_all_AI_attention_objects"];
                                                if (allFnObj.is<sol::protected_function>()) {
                                                    auto allResult = allFnObj.as<sol::protected_function>()(groupState);
                                                    if (allResult.valid()) allAttention = countTable(allResult.get<sol::object>());
                                                }
                                                sol::object filteredFnObj = groupState["get_AI_attention_objects_by_filter"];
                                                sol::object accessObj = logicData["SO_access_str"];
                                                if (filteredFnObj.is<sol::protected_function>() && accessObj.is<std::string>()) {
                                                    auto filteredResult = filteredFnObj.as<sol::protected_function>()(
                                                        groupState, accessObj);
                                                    if (filteredResult.valid())
                                                        filteredAttention = countTable(filteredResult.get<sol::object>());
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            const std::string snapshot = std::to_string(total) + "/"
                                + std::to_string(identified) + "/" + std::to_string(verified)
                                + " mask=" + std::to_string(mask)
                                + " access=" + accessName + ":" + std::to_string(accessMask)
                                + " attention_all/filter=" + std::to_string(allAttention)
                                + "/" + std::to_string(filteredAttention)
                                + " pending_idle_detect=" + std::to_string(pendingIdleDetectionTasks);
                            static std::unordered_map<GameObject*, std::string> s_lastDetection;
                            auto [it, inserted] = s_lastDetection.try_emplace(u, snapshot);
                            if (inserted || it->second != snapshot) {
                                std::printf("[brain_debug] unit='%s' detection total/identified/verified=%s\n",
                                            u->getName().tostring().c_str(), snapshot.c_str());
                                it->second = snapshot;
                            }

                            // PETROL_BRAIN_DEBUG: the acquisition gate itself. Prints the head
                            // world-pos + look-forward vector the FOV test consumes (if fwd is
                            // ~world-up or head==root, get_object("Head") fell back to the unit
                            // root), and for the nearest filtered candidate: distance, the
                            // FOV angle, and whether handler:get_attention(access, nil, nil, team)
                            // returns a setting. One line per unit, throttled to ~2 s.
                            {
                                static std::unordered_map<GameObject*, unsigned> s_gateTick;
                                if (s_gateTick[u]++ % 60 == 0) {
                                    const std::string unS = u->getName().tostring();
                                    const char* un = unS.c_str();
                                    std::printf("[brain_debug] unit='%s' gate-ENTER\n", un);
                                    std::fflush(stdout);
                                    // team id of the observing brain
                                    std::string tid = "<none>";
                                    if (sol::object to = logicData["team"]; to.is<sol::table>()) {
                                        if (sol::object ido = to.as<sol::table>()["id"]; ido.is<std::string>())
                                            tid = ido.as<std::string>();
                                    }
                                    const std::string soStr = logicData.get_or<std::string>("SO_access_str", "<none>");
                                    // head world-pos + look-forward straight off the movement ext
                                    std::string headInfo = "<no-mv>";
                                    if (sol::object mvO = getExtension(*u, "movement"); mvO.is<sol::table>()) {
                                        sol::table mv = mvO.as<sol::table>();
                                        sol::protected_function hpF = mv["m_head_pos"];
                                        sol::protected_function hrF = mv["m_head_rot"];
                                        if (hpF.valid() && hrF.valid()) {
                                            sol::protected_function_result hpr = hpF(mv);
                                            sol::protected_function_result hrr = hrF(mv);
                                            if (hpr.valid() && hrr.valid()
                                                && hpr.get<sol::object>().is<core::math::Vector3>()
                                                && hrr.get<sol::object>().is<core::math::Quaternion>()) {
                                                core::math::Vector3 hp = hpr.get<core::math::Vector3>();
                                                core::math::Vector3 fwd = hrr.get<core::math::Quaternion>().zAxis();
                                                char b[160];
                                                std::snprintf(b, sizeof b, "head=(%.0f,%.0f,%.0f) fwd=(%.2f,%.2f,%.2f)",
                                                              hp.x, hp.y, hp.z, fwd.x, fwd.y, fwd.z);
                                                headInfo = b;
                                            } else headInfo = "<head-type?>";
                                        }
                                    }
                                    std::printf("[brain_debug] unit='%s' gate team=%s SO=%s %s\n",
                                                un, tid.c_str(), soStr.c_str(), headInfo.c_str());
                                    std::fflush(stdout);
                                    // nearest filtered candidate: distance, FOV angle, get_attention w/ & w/o team
                                    sol::state_view sv(ext.lua_state());
                                    sv["__gd"] = logicData;
                                    sol::protected_function_result cr = sv.safe_script(R"LUA(
local d=__gd
local gs=managers.groupai:state()
local all=gs:get_all_AI_attention_objects()
local parts={}
local n=0
for k,info in pairs(all or {}) do
  n=n+1
  if n<=16 then
    local u=info.unit
    local tt="?"
    if alive(u) then
      if u:base() and u:base()._tweak_table then tt=u:base()._tweak_table
      elseif u:base() and u:base().is_local_player then tt="LOCALPLAYER"
      elseif u:base() and u:base().is_husk_player then tt="HUSKPLAYER" end
    end
    local reg = info.handler and info.handler._registered and "R" or "-"
    local dat = info.handler and info.handler._attention_data and "D" or "-"
    local tid = info.team and info.team.id or "?"
    local acc = tostring(info.SO_access)
    parts[#parts+1]=string.format("%s/%s%s/team=%s/acc=%s", tostring(tt), reg, dat, tid, acc)
  end
end
-- also: is the local player unit registered anywhere?
local pu = managers.player and managers.player:player_unit()
local pluReg = "n/a"
if alive(pu) then
  pluReg = (all and all[pu:key()]) and "YES" or "NO"
end
return string.format("regN=%d playerReg=%s | %s", n, pluReg, table.concat(parts, "  "))
)LUA", sol::script_pass_on_error);
                                    sv["__gd"] = sol::lua_nil;
                                    std::string cl;
                                    if (cr.valid()) cl = cr.get_type() == sol::type::string ? cr.get<std::string>() : std::string("<non-string-return>");
                                    else { const sol::error e = cr; cl = std::string("err: ") + e.what(); }
                                    std::printf("[brain_debug] unit='%s' gate %s\n", un, cl.c_str());
                                    std::fflush(stdout);
                                }
                            }
                        }
                    }
                }
            }
        }
        }
    }

    // PETROL_MOVER_DEBUG diagnostic: name the body the mover just stopped against, once per distinct
    // body, with its parsed ray types and mover flag. Lets a "can't pass this blocker" report be
    // pinned to an exact unit/body and its data — is it on the mover's layer, does it remove "walk",
    // is collides_with_mover set — instead of guessing.
    static void moverDebugLogBlocker(const DieselCharacterMover& mv) {
        static const bool on = std::getenv("PETROL_MOVER_DEBUG") != nullptr;
        if (!on) return;
        const physics::BodyId b = mv.lastBlocker();
        if (b == physics::INVALID_BODY) return;
        static physics::BodyId last = physics::INVALID_BODY;
        if (b == last) return;                 // only when the blocker changes — no per-frame spam
        last = b;
        GameObject* u = GameObject::byBody(b);
        if (!u) { std::printf("[mover] blocked by body %u (no owning unit)\n", b); return; }
        std::printf("[mover] blocked by unit='%s' model='%s' — bodies of this unit:\n",
                    u->getName().tostring().c_str(), u->modelPath().c_str());
        // Dump EVERY body of the owning unit, not just the one hit: an ai_vision blocker is often a
        // sibling body (the frame stays solid, the blocker leaf removes walk). Marking the hit one.
        for (const auto& rec : u->physicsBodies()) {
            const auto* meta = diesel::physicsMetadata().findBody(*u, rec.bodyId);
            std::string rays, removed;
            if (meta) {
                for (uint64_t h : meta->rayTypes)        rays    += std::to_string(h) + " ";
                for (uint64_t h : meta->removedRayTypes) removed += std::to_string(h) + " ";
            }
            core::math::Vector3 mn, mx, bpos; core::math::Quaternion brot;
            physics::PhysicsWorld::instance().getBodyWorldBounds(rec.bodyId, mn, mx);
            physics::PhysicsWorld::instance().getBodyTransform(rec.bodyId, bpos, brot);
            std::printf("   %s body='%s' collides_with_mover=%d collision_class='%s' "
                        "ray_types=[%s] removed=[%s] aabb size(%.0f x %.0f x %.0f) "
                        "pos(%.0f,%.0f,%.0f) rot(x=%.3f y=%.3f z=%.3f w=%.3f)\n",
                        rec.bodyId == b ? "->" : "  ", rec.name.c_str(),
                        (meta ? meta->collidesWithMover : true) ? 1 : 0,
                        meta ? meta->collisionClass.c_str() : "",
                        rays.c_str(), removed.c_str(),
                        mx.x - mn.x, mx.y - mn.y, mx.z - mn.z,
                        bpos.x, bpos.y, bpos.z, brot.x, brot.y, brot.z, brot.w);
        }
    }

    // Horizontal motion is Lua's (unit:set_position -> mover.collideMove), so we take the unit's XY
    // as authoritative here. The VERTICAL axis is the mover's: gravity, a jump's rise and the
    // landing are integrated in update() and written back onto the unit. Diesel splits the same work
    // between `set_driving("script")` while walking and `set_driving("orientation_object")` in the
    // air; we do not need the mode switch because the two axes never contend.
    // Without this writeback nothing ever moved a unit vertically: mover:jump() + set_velocity put
    // the impulse in and it sat there unread, so jumping did nothing at all.
    static void fireCollisionCallbacks();   // defined just below; drains physics contact events

    static bool luaTruthy(const sol::variadic_args& va) {
        if (va.size() < 1) return false;
        const sol::type type = va[0].get_type();
        if (type == sol::type::nil || type == sol::type::none) return false;
        if (type == sol::type::boolean) return va[0].as<bool>();
        return true;
    }

    void beginMoverFrame(float dt) {
        for (auto& [u, mv] : s_movers) {
            (void)u;
            if (mv) mv->setFrameDelta(dt);
        }
    }

    void stepMovers(float dt) {
        for (auto& [u, mv] : s_movers) {
            if (!u || !mv) continue;
            const core::math::Vector3 unitPos = u->getPosition();
            if (u->consumeExternalTeleport()) {
                mv->setPosition(unitPos);
                mv->setVelocity({0.f, 0.f, 0.f});
                mv->resetSampling();
            } else {
                mv->setPosition({unitPos.x, unitPos.y, mv->position().z});
            }
            const core::math::Quaternion unitRot =
                world::orientationWorldRotation(*u, u->orientationObject());
            mv->setOrientation(unitRot);
            mv->update(dt);
            u->setPosition(mv->position());
            const core::math::Quaternion carried = mv->orientation();
            float yawDelta = carried.yaw() - unitRot.yaw();
            while (yawDelta > 180.f) yawDelta -= 360.f;
            while (yawDelta < -180.f) yawDelta += 360.f;
            if (std::fabs(yawDelta) > 1e-3f) {
                if (u->linkTransformActive() && u->hasExternallyParentedRoots()
                    && u->orientationObject() != u) {
                    world::setObjectWorldRotation(*u->orientationObject(), carried);
                } else {
                    world::setOrientationWorldRotation(*u, u->orientationObject(), carried);
                }
            }
        }
        fireCollisionCallbacks();
    }

    // Shared body enable/disable path used by unit:body(name):set_enabled and the
    // unit:switch_body_* helpers: keeps the unit's body record and the physics actor in step.
    static void setUnitBodyEnabled(GameObject& u, uint32_t bodyId, bool enabled, bool refreshVelocity) {
        auto& phys = physics::PhysicsWorld::instance();
        if (!phys.ready() || bodyId == physics::INVALID_BODY) return;
        if (!GameObject::isLive(&u)) {
            phys.setBodyEnabled(bodyId, enabled);
            return;
        }
        auto* rec = u.physicsBodyById(bodyId);
        if (!rec) {
            phys.setBodyEnabled(bodyId, enabled);
            return;
        }
        if (rec->enabled == enabled) return;
        if (!enabled) {
            rec->enabled = false;
            phys.setBodyEnabled(bodyId, false);
            return;
        }
        rec->enabled = true;
        if (!u.isEnabled()) return;
        core::math::Vector3 targetPos;
        core::math::Quaternion targetRot;
        u.bodyTargetTransform(*rec, targetPos, targetRot);
        phys.setBodyTransform(bodyId, targetPos, targetRot);
        phys.setBodyEnabled(bodyId, true);
        u.applyBodyEnableVelocity(bodyId, targetPos, targetRot, refreshVelocity);
    }

    static uint64_t nameHashOf(const sol::object& a) {
        if (a.is<core::Idstring>()) return a.as<core::Idstring>().raw_hash();
        if (a.get_type() == sol::type::string)
            return core::math::Hash64::hashString(a.as<std::string>(), 0);
        return 0;
    }

    static std::string nameStringOf(const sol::object& a) {
        if (a.is<core::Idstring>()) return a.as<core::Idstring>().s();
        if (a.get_type() == sol::type::string) return a.as<std::string>();
        return {};
    }

    // Wildcard match used by Unit:get_objects(pattern) (the corpus passes "*", "g_*", "gfx_*",
    // "oc_*", "snap*"). '*' matches any run, '?' one character.
    static bool wildcardMatch(const std::string& pattern, const std::string& text) {
        size_t p = 0, s = 0, star = std::string::npos, ss = 0;
        while (s < text.size()) {
            if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[s])) {
                ++p; ++s;
            } else if (p < pattern.size() && pattern[p] == '*') {
                star = p++;
                ss = s;
            } else if (star != std::string::npos) {
                p = star + 1;
                s = ++ss;
            } else {
                return false;
            }
        }
        while (p < pattern.size() && pattern[p] == '*') ++p;
        return p == pattern.size();
    }

    static SceneNode* findUnitObjectRecursive(GameObject& unit, const core::Idstring& name) {
        if (SceneNode* found = unit.getObject(name)) return found;
        for (GameObject* child : unit.linkedChildren())
            if (child)
                if (SceneNode* found = findUnitObjectRecursive(*child, name)) return found;
        return nullptr;
    }

    // Teleport a unit (warp_to / warp_to_floor): same orientation-object routing as set_position /
    // set_rotation, but bypassing mover collision and syncing the mover + physics bodies.
    static void applyUnitWarp(GameObject& u, const core::math::Quaternion& rot,
                              const core::math::Vector3& pos) {
        if (!GameObject::isLive(&u)) return;
        SceneNode* orient = u.orientationObject();
        if (u.linkTransformActive() && u.hasExternallyParentedRoots() && orient != &u) {
            world::setObjectWorldPosition(*orient, pos);
            world::setObjectWorldRotation(*orient, rot);
        } else {
            const core::math::Vector3 delta = orient && orient != &u
                ? orient->getPosition() - u.getPosition() : core::math::Vector3();
            const core::math::Vector3 rootTarget = pos - delta;
            u.setPosition(rootTarget);
            world::setOrientationWorldRotation(u, orient, rot);
            if (auto it = s_movers.find(&u); it != s_movers.end() && it->second) {
                it->second->setPosition(rootTarget);
                it->second->resetSampling();
            }
        }
        auto& phys = physics::PhysicsWorld::instance();
        if (!phys.ready()) return;
        for (auto& b : u.physicsBodies()) {
            if (b.bodyId == physics::INVALID_BODY) continue;
            core::math::Vector3 bp;
            core::math::Quaternion br;
            if (u.bodyTargetTransform(b, bp, br))
                phys.setBodyTransform(b.bodyId, bp, br);
        }
    }

    // Build the Lua Body handle for a physics body the same way unit:body(name) does (reusing the
    // cache), so the collision callback receives the object Lua expects (:unit(), :velocity(), ...).
    static sol::object bodyHandleFor(sol::state_view lua, GameObject* u, physics::BodyId bid) {
        std::string name;
        for (const auto& b : u->physicsBodies()) if (b.bodyId == bid) { name = b.name; break; }
        sol::userdata ud = sol::make_object(lua, u);
        if (sol::protected_function fn = ud["body"]; fn.valid())
            if (auto r = fn(ud, name); r.valid()) return r.get<sol::object>();
        return sol::lua_nil;
    }

    void forgetBodyActivityCallbacks(GameObject* unit) {
        s_bodyActivityCallbacks.erase(unit);
        for (const auto& body : unit->physicsBodies()) {
            physics::PhysicsWorld::instance().setBodyActivityEventsEnabled(body.bodyId, false);
            s_bodyHandles.erase({unit, body.nameHash});
        }
    }

    void dispatchBodyActivityCallbacks() {
        auto& phys = physics::PhysicsWorld::instance();
        for (const auto& event : phys.drainBodyActivityEvents()) {
            auto* unit = GameObject::byBody(event.body);
            if (!GameObject::isLive(unit) || !phys.isBodyActive(event.body)) continue;
            const auto callbacks = s_bodyActivityCallbacks.find(unit);
            if (callbacks == s_bodyActivityCallbacks.end()) continue;
            const auto* body = unit->bodyById(event.body);
            if (!body) continue;
            const auto handle = s_bodyHandles.find({unit, body->nameHash});
            if (handle == s_bodyHandles.end()) continue;
            const sol::table bodyHandle = handle->second;
            const core::Idstring tag = bodyHandle[event.awake ? "_activate_tag" : "_deactivate_tag"];
            if (tag == core::Idstring()) continue;

            // A callback can remove callbacks, disable a body, or delete its unit.
            const auto pending = callbacks->second;
            for (const auto& callback : pending) {
                if (!GameObject::isLive(unit) || !phys.isBodyActive(event.body)) break;
                const auto current = s_bodyActivityCallbacks.find(unit);
                if (current == s_bodyActivityCallbacks.end()) break;
                if (std::find(current->second.begin(), current->second.end(), callback) == current->second.end())
                    continue;
                auto result = callback(tag, unit, bodyHandle, event.awake);
                if (!result.valid()) {
                    const sol::error error = result;
                    std::printf("[body_activity_cb] %s\n", error.what());
                }
            }
        }
    }

    static void setBodyActivityTag(sol::table body, const char* field, const sol::object& value,
                                   physics::BodyId id, const GameObject* unit) {
        if (!GameObject::isLive(unit)) return;
        const core::Idstring tag = value.is<core::Idstring>() ? value.as<core::Idstring>()
                                 : value.is<std::string>() ? core::Idstring(value.as<std::string>())
                                 : core::Idstring();
        body[field] = tag;
        const core::Idstring activate = body["_activate_tag"], deactivate = body["_deactivate_tag"];
        const core::Idstring empty;
        physics::PhysicsWorld::instance().setBodyActivityEventsEnabled(id, activate != empty || deactivate != empty);
    }

    // Drain the physics contact queue and fire each tagged body's unit callback, exactly as Diesel's
    // engine invokes the stored set_body_collision_callback:
    //   cb(tag, unit, body, other_unit, other_body, position, normal, velocity)
    // Throttled per body by its collision_script_quiet_time so a bag resting on the floor does not
    // fire every frame.
    static void fireCollisionCallbacks() {
        auto& phys = physics::PhysicsWorld::instance();
        auto contacts = phys.drainContactEvents();
        auto moverContacts = phys.drainMoverContactEvents();
        if (contacts.empty() && moverContacts.empty()) return;
        auto* tm = core::TimerManager::instance();
        const float now = tm ? static_cast<float>(diesel::timers::game(*tm).time()) : 0.f;
        for (const auto& c : contacts) {
            GameObject* u = GameObject::byBody(c.body);
            if (!u || !GameObject::isLive(u)) continue;
            const auto cbIt = s_bodyCollisionCallbacks.find(u);
            if (cbIt == s_bodyCollisionCallbacks.end() || !cbIt->second.valid()) continue;

            // The tagged body record: source of the tag + the quiet-time throttle. Resolved inline
            // (PhysicsBody is a private type, so no named pointer to it).
            bool fire = false;
            uint64_t tag = 0;
            for (auto& pb : u->physicsBodies()) {
                if (pb.bodyId != c.body) continue;
                auto* meta = diesel::physicsMetadata().findBody(*u, pb.bodyId);
                if (!meta || meta->collisionScriptTag == 0) break;              // disarmed
                if (now - meta->lastCollisionCallback < meta->collisionScriptQuietTime)
                    break;                                                      // throttled
                meta->lastCollisionCallback = now;
                tag = meta->collisionScriptTag;
                fire = true;
                break;
            }
            if (!fire) continue;

            // The thing we hit must resolve to a unit — the Lua callback calls other_unit:key().
            GameObject* other = GameObject::byBody(c.other);
            if (!other || !GameObject::isLive(other)) continue;

            sol::state_view l(cbIt->second.lua_state());
            const sol::object bodyH  = bodyHandleFor(l, u, c.body);
            const sol::object otherH = bodyHandleFor(l, other, c.other);
            auto r = cbIt->second(core::Idstring(tag), u, bodyH,
                                  other, otherH, c.position, c.normal, c.relativeVelocity);
            if (!r.valid()) {
                static int errc = 0;
                if (errc++ < 20) { const sol::error e = r; std::printf("[collision_cb] %s\n", e.what()); }
            }
        }

        for (const auto& e : moverContacts) {
            GameObject* bodyUnit = GameObject::byBody(e.body);
            if (!bodyUnit || !GameObject::isLive(bodyUnit)) continue;
            GameObject* moverUnit = nullptr;
            for (auto& [mu, mv] : s_movers) {
                if (mu && mv && mv->ownerToken() == e.ownerToken) {
                    moverUnit = mu;
                    break;
                }
            }
            if (moverUnit && !GameObject::isLive(moverUnit)) moverUnit = nullptr;

            if (const auto cbIt = s_bodyCollisionCallbacks.find(bodyUnit);
                cbIt != s_bodyCollisionCallbacks.end() && cbIt->second.valid()) {
                bool fire = false;
                uint64_t tag = 0;
                for (auto& pb : bodyUnit->physicsBodies()) {
                    if (pb.bodyId != e.body) continue;
                    auto* meta = diesel::physicsMetadata().findBody(*bodyUnit, pb.bodyId);
                    if (!meta || meta->collisionScriptTag == 0) break;
                    if (now - meta->lastCollisionCallback < meta->collisionScriptQuietTime)
                        break;
                    float filterSpeed = meta->collisionScriptFilterSpeed;
                    if (filterSpeed < 0.f && meta->collisionScriptFilter >= 0)
                        filterSpeed = static_cast<float>(meta->collisionScriptFilter);
                    const float collisionSpeed = e.collisionVelocity.length();
                    if (filterSpeed > 0.f && collisionSpeed < filterSpeed) break;
                    meta->lastCollisionCallback = now;
                    tag = meta->collisionScriptTag;
                    fire = true;
                    break;
                }
                if (fire) {
                    sol::state_view l(cbIt->second.lua_state());
                    const sol::object bodyH = bodyHandleFor(l, bodyUnit, e.body);
                    sol::object moverArg = sol::lua_nil;
                    if (moverUnit) moverArg = sol::make_object(l, moverUnit);
                    auto r = cbIt->second(core::Idstring(tag), *bodyUnit, bodyH, moverArg,
                                          sol::lua_nil, e.position, e.normal,
                                          e.collisionVelocity, e.bodyVelocity, e.moverVelocity);
                    if (!r.valid()) {
                        static int errc = 0;
                        if (errc++ < 20) {
                            const sol::error err = r;
                            std::printf("[collision_cb] %s\n", err.what());
                        }
                    }
                }
            }

            if (moverUnit) {
                const auto mcb = s_moverCollisionCallbacks.find(moverUnit);
                if (mcb != s_moverCollisionCallbacks.end() && mcb->second.valid()) {
                    sol::state_view l(mcb->second.lua_state());
                    const sol::object bodyH = bodyHandleFor(l, bodyUnit, e.body);
                    auto r = mcb->second(*moverUnit, *bodyUnit, bodyH, e.position, e.normal,
                                         e.collisionVelocity, e.moverVelocity, e.bodyVelocity);
                    if (!r.valid()) {
                        static int errc = 0;
                        if (errc++ < 20) {
                            const sol::error err = r;
                            std::printf("[mover_collision_cb] %s\n", err.what());
                        }
                    }
                }
            }
        }
    }

    // Parsed args of World:in_view* -- Diesel's shipped call is
    // `Scene.in_view_with_options(Scene, point, near, mid, far)` (an explicit `Scene` first
    // positional), and a `World:in_view_with_options(Scene, ...)` colon call adds yet another.
    // Either way the first Vector3 in the arg list is `point`; the trailing numbers are
    // near / mid / far, where `mid` is the sphere radius (see in_view_with_options below).
    struct InViewArgs {
        bool hasPoint = false;
        core::math::Vector3 point;
        // radius defaults to 0 — a point query — when the call omits the slot.
        float minRange = 0.f, radius = 0.f, maxRange = 14848.f;  // maxRange default == InViewOptions default far
        bool hasMinRange = false, hasMaxRange = false;
    };
    static InViewArgs parseInViewArgs(const sol::variadic_args& va) {
        InViewArgs a;
        size_t i = 0;
        for (; i < va.size(); ++i) {
            if (va[i].is<core::math::Vector3>()) {
                a.point = va[i].as<core::math::Vector3>();
                a.hasPoint = true;
                ++i;
                break;
            }
        }
        auto num = [&](size_t k, float& out, bool* flag) {
            if (k < va.size() && va[k].get_type() == sol::type::number) {
                out = static_cast<float>(va[k].as<double>());
                if (flag) *flag = true;
            }
        };
        num(i, a.minRange, &a.hasMinRange);
        num(i + 1, a.radius, nullptr);
        num(i + 2, a.maxRange, &a.hasMaxRange);
        return a;
    }

    static void deleteGameplayUnit(core::Scene& w, GameObject* unit) {
        if (!unit || unit->isDead()) return; // idempotent; slot-policy sweep may call twice
        // Host: tell peers to despawn the networked unit, then drop its wire id.
        auto& reg = core::manager::UnitNetworkManager::instance();
        if (const uint16_t id = reg.wireIdOf(unit); id != reg.kInvalidUnitId) {
            if (network::NetworkState::instance().isServer())
                network::rpc::RpcManager::instance().broadcastSubpacket(
                    network::rpc::RpcConnection::buildUnspawnUnit(id));
            reg.unregister(unit);
        }
        // Run each Lua extension's destroy() BEFORE dropping the table. Diesel
        // destroys a unit's extensions when the unit dies, and some release engine
        // state there — critically the camera extension:
        //   WaitingForPlayersCamera:destroy() -> _viewport:destroy()
        //     -> _ScriptViewport:set_active(false) -> ManagerBase:_prioritize_and_activate()
        // Previously we only erased the map entry, so that chain never ran: the waiting
        // viewport stayed active_requested forever and, at PRIO_WORLDCAMERA(30) < PRIO_GAMEPLAY(40),
        // kept winning arbitration and de-activating the real gameplay camera — the world
        // was then rendered/portal-culled from a camera parked at the origin ("part of the
        // level vanishes"). set_active(false) here re-runs the arbitration and restores it.
        destroyUnitExtensions(unit);
        s_moverOffsets.erase(unit);
        w.deleteUnit(unit);
    }

    void registerWorld(sol::state_view &lua) {
        diesel::slotManager().install();
        if (auto* world = core::Scene::instance())
            world->setUnitDeletionHandler(&deleteGameplayUnit);

        lua.new_usertype<OOBB>(
            "OOBB",
            sol::no_constructor,
            "center", &OOBB::center,
            "size", &OOBB::size,
            "min", &OOBB::min,
            "max", &OOBB::max,
            "radius", &OOBB::radius,
            // oobb:x()/y()/z(): the half-extent axis vectors shipped Lua feeds to find_units("obb").
            "x", &OOBB::x,
            "y", &OOBB::y,
            "z", &OOBB::z,
            "grow", &OOBB::grow,
            "shrink", &OOBB::shrink,
            "point_inside", &OOBB::pointInside
        );

        lua.new_usertype<SceneNode>(
            "Object3D",
            sol::no_constructor,
            "position", &SceneNode::getPosition,
            "rotation", &SceneNode::getRotation,
            // m_position(out?)/m_rotation(out?): Diesel writes the world transform INTO the passed
            // (mutable) Vector3/Rotation and also returns it — CopMovement etc. call
            // obj:m_position(temp_vec) and rely on temp_vec being filled. Vector3 is a by-reference
            // usertype so we can mutate the argument in place.
            "m_position", [](SceneNode& o, sol::variadic_args va) -> core::math::Vector3 {
                core::math::Vector3 p = o.getPosition();
                if (va.size() >= 1 && va[0].is<core::math::Vector3>())
                    va[0].as<core::math::Vector3&>() = p;
                return p;
            },
            "m_rotation", [](SceneNode& o, sol::variadic_args va) -> core::math::Quaternion {
                core::math::Quaternion r = o.getRotation();
                if (va.size() >= 1 && va[0].is<core::math::Quaternion>())
                    va[0].as<core::math::Quaternion&>() = r;
                return r;
            },
            "local_position", &SceneNode::getLocalPosition,
            "local_rotation", &SceneNode::getLocalRotation,
            // Body:root_object():to_local(hit_position) is how ExplosionManager
            // stores a decal/effect offset relative to the struck body root.
            "to_local", [](SceneNode& o, const core::math::Vector3& world) {
                return o.getRotation().inverse().rotate(world - o.getPosition());
            },
            // Diesel: set_position/set_rotation treat input as WORLD.
            // When the object has a parent (e.g. linked to a bone), the
            // world value is decomposed to local: local = inv(parent) * world.
            "set_position", [](SceneNode& o, core::math::Vector3 p) {
                if (auto* par = o.getParent()) {
                    o.setPosition(par->getRotation().inverse().rotate(p - par->getPosition()));
                } else {
                    o.setPosition(p);
                }
            },
            "set_rotation", [](SceneNode& o, core::math::Quaternion q) {
                if (auto* par = o.getParent()) {
                    o.setRotation(par->getRotation().inverse() * q);
                } else {
                    o.setRotation(q);
                }
            },
            // set_final_position: Diesel SceneNode method (present on lights and other nodes) that
            // places the node at a final WORLD position, like set_position. Weapon lasers call it
            // every frame on their World:create_light lights.
            "set_final_position", [](SceneNode& o, core::math::Vector3 p) {
                if (auto* par = o.getParent()) {
                    o.setPosition(par->getRotation().inverse().rotate(p - par->getPosition()));
                } else {
                    o.setPosition(p);
                }
            },
            // set_local_position/set_local_rotation set the local transform
            // directly (no decomposition), matching Diesel's set_local_*.
            "set_local_position", &SceneNode::setPosition,
            "set_local_rotation", &SceneNode::setRotation,
            // Sequence object-visibility ops (CoreSequenceManager ObjectElement)
            // call obj:set_visibility(bool); render gates each mesh on its node.
            "set_visibility", [](SceneNode& o, sol::variadic_args va) {
                const bool v = va.size() > 0 && va[0].is<bool>() ? va[0].as<bool>() : true;
                o.setVisible(v);
            },
            "visibility", &SceneNode::isVisible,
            "set_enabled", [](SceneNode& o, sol::variadic_args va) {
                const bool e = va.size() > 0 && va[0].is<bool>() ? va[0].as<bool>() : true;
                o.setEnabled(e);
            },
            "enabled", &SceneNode::isEnabled,
            "name", &SceneNode::getName,
            "oobb", &SceneNode::oobb,
            "alive", [](SceneNode&) { return true; },
            // Projection-light setup (CoreWorldDefinition:_setup_projection_light) probes a light
            // object's properties() string for "omni" and pushes a projection texture. We have no
            // light objects, so properties() is empty (omni=false) and set_projection_texture no-ops.
            "properties", [](SceneNode&) -> std::string { return ""; },
            "set_projection_texture", [](SceneNode&, sol::variadic_args) {},
            // Light object configuration (CoreWorldDefinition:_setup_lights). A unit's light objects
            // are resolved via get_object, which for our incomplete object trees falls back to the
            // unit root (this SceneNode). We have no light subsystem, so these are no-op setters and
            // near_range reports 0 — lights just don't render, but world load proceeds.
            "set_enable", [](SceneNode&, sol::variadic_args) {},
            "set_color", [](SceneNode&, sol::variadic_args) {},
            "set_near_range", [](SceneNode&, sol::variadic_args) {},
            "set_far_range", [](SceneNode&, sol::variadic_args) {},
            "near_range", [](SceneNode&) -> float { return 0.0f; },
            "set_spot_angle_start", [](SceneNode&, sol::variadic_args) {},
            "set_spot_angle_end", [](SceneNode&, sol::variadic_args) {},
            "set_multiplier", [](SceneNode&, sol::variadic_args) {},
            "set_specular_multiplier", [](SceneNode&, sol::variadic_args) {},
            "set_falloff_exponent", [](SceneNode&, sol::variadic_args) {},
            "set_clipping_values", [](SceneNode&, sol::variadic_args) {},
            // children(): child object nodes (e.g. light_obj:children() in sequences). Returns a
            // 1-indexed table of the object's child Object3Ds.
            "children", [](SceneNode& o, sol::this_state ts) {
                sol::state_view l(ts);
                sol::table t = l.create_table();
                int i = 1;
                for (auto& c : o.children()) t[i++] = c.get();
                return t;
            }
        );

        // Light: an SceneNode that also carries the shading parameters. The method set is the one
        // the game's own Lua actually uses on lights (menu scenes, level lighting, sequences):
        // set_enable/set_color/set_multiplier/set_far_range dominate, with the spot cone and
        // falloff following. Values are stored and read back faithfully; nothing here renders —
        // the renderer is the consumer of this state.
        lua.new_usertype<world::Light>(
            "Light",
            sol::no_constructor,
            "enable", [](world::Light& l, sol::variadic_args va) -> sol::optional<bool> {
                // Diesel's enable() is both getter and setter depending on arity, and script uses
                // both forms — light:enable() to read, light:enable(false) to switch off.
                if (va.size() >= 1 && va[0].get_type() == sol::type::boolean) {
                    l.setEnable(va[0].as<bool>());
                    return sol::nullopt;
                }
                return l.enable();
            },
            "set_enable", [](world::Light& l, const bool e) { l.setEnable(e); },
            "color", &world::Light::color,
            "set_color", [](world::Light& l, const core::math::Vector3& c) { l.setColor(c); },
            "multiplier", &world::Light::multiplier,
            "set_multiplier", [](world::Light& l, const float m) { l.setMultiplier(m); },
            "specular_multiplier", &world::Light::specularMultiplier,
            "set_specular_multiplier", [](world::Light& l, const float m) { l.setSpecularMultiplier(m); },
            "near_range", &world::Light::nearRange,
            "set_near_range", [](world::Light& l, const float r) { l.setNearRange(r); },
            "far_range", &world::Light::farRange,
            "set_far_range", [](world::Light& l, const float r) { l.setFarRange(r); },
            "falloff_exponent", &world::Light::falloffExponent,
            "set_falloff_exponent", [](world::Light& l, const float f) { l.setFalloffExponent(f); },
            "spot_angle_start", &world::Light::spotAngleStart,
            "set_spot_angle_start", [](world::Light& l, const float a) { l.setSpotAngleStart(a); },
            "spot_angle_end", &world::Light::spotAngleEnd,
            "set_spot_angle_end", [](world::Light& l, const float a) { l.setSpotAngleEnd(a); },
            // Global/unit light linking is a no-op here (feeder links the sun light to the underlay
            // object tree, which our stub has no separate light nodes for).
            "link", [](world::Light&, sol::variadic_args) {},
            "unlink", [](world::Light&) {},
            sol::base_classes, sol::bases<SceneNode>()
        );

        auto unitType = lua.new_usertype<GameObject>(
            "Unit",
            sol::no_constructor,
            sol::base_classes, sol::bases<SceneNode>()        );
            // GameObject == GameObject compares the UNITS, not the userdata boxes. Every hand-over (luaUnit)
            // creates a fresh shared_ptr userdata, so without this the shipped idiom
            // `attacker_unit == managers.player:player_unit()` (playeractiontriggerhappy,
            // playeractiontagteam, playeractionshockandawe) and `unit == self._unit` guards were
            // always false. Diesel compares the unit record itself.
            unitType[sol::meta_function::equal_to] = [](const GameObject& a, const GameObject& b) { return &a == &b; };

            // Generic extension dispatch — faithful to Diesel's native GameObject __index (the original engine →
            // per-name closure the original engine → extension looked up by name hash). Extension accessors
            // (unit:brain(), unit:base(), unit:movement(), ...) are NOT hardcoded here: for any string
            // key that isn't a registered method, return an accessor closure that fetches the stored
            // extension of that name (nil if the unit has none — call sites guard with `if unit:x()`).
            // The names come from each .unit's <extension name="...">, so this works for ANY Diesel
            // game without listing extensions in C++.
            unitType[sol::meta_function::index] =
                [](sol::object /*self*/, sol::stack_object key, sol::this_state ts) -> sol::object {
                    if (key.get_type() != sol::type::string) return sol::lua_nil;
                    std::string name = key.as<std::string>();
                    // type_name is a plain string field (Diesel's CoreClass.type_name reads it and
                    // guards like `unit.type_name == "GameObject"` / character_name_by_unit depend on it) —
                    // return the string, not an extension-accessor closure.
                    if (name == "type_name")
                        return sol::make_object(sol::state_view(ts), std::string("Unit"));
                    return sol::make_object(sol::state_view(ts),
                        [name](GameObject& u) -> sol::object { return getExtension(u, name); });
                };
            unitType["name"] = &GameObject::getName;
            // Diesel's Unit:position/set_position operate on the ORIENTATION OBJECT (the rp_* node),
            // not the model root. We keep geometry composed through the root and translate at the
            // boundary: reads report the node, writes move the root so the node lands where asked.
            // Doing this only at spawn was not enough — anything that re-set a position (mission,
            // network, visual states) put the root back on the raw value, and the unit alternated
            // between the two placements from frame to frame, which is what the flickering was.
            const auto orientationDelta = [](GameObject& u) -> core::math::Vector3 {
                const SceneNode* o = u.orientationObject();
                if (!o || o == &u) return {0.f, 0.f, 0.f};
                return o->getPosition() - u.getPosition();
            };
            unitType["position"] = [](GameObject& u) {
                return world::orientationWorldPosition(u, u.orientationObject());
            };
            // A unit with a character mover walks by having Lua set a desired position each frame
            // (PlayerStandard:_update_movement -> movement():set_position). Route it through the mover
            // so walls/ground collide, and the unit lands on the resolved position. Large jumps
            // (respawns/teleports) bypass collision. Units without a mover set directly.
            unitType["set_position"] = [orientationDelta](GameObject& u, const core::math::Vector3& p) {
                // Linked active unit: native public setters write the orientation object relative
                // to its ACTUAL current parent (the parent bone), not through the stale GameObject root.
                if (u.linkTransformActive() && u.hasExternallyParentedRoots()
                    && u.orientationObject() != &u) {
                    world::setObjectWorldPosition(*u.orientationObject(), p);
                    return;
                }
                // Target for the ROOT so the orientation node ends up at p.
                const core::math::Vector3 d = orientationDelta(u);
                const core::math::Vector3 rootTarget = p - d;
                auto it = s_movers.find(&u);
                if (it != s_movers.end() && it->second) {
                    const core::math::Vector3 cur = u.getPosition();
                    const float dx = rootTarget.x - cur.x, dy = rootTarget.y - cur.y,
                                dz = rootTarget.z - cur.z;
                    if (dx*dx + dy*dy + dz*dz > 500.f*500.f) {   // teleport
                        it->second->setPosition(rootTarget);
                        it->second->resetSampling();
                        u.setPosition(rootTarget);
                    } else {
                        u.setPosition(it->second->collideMove(rootTarget));
                        moverDebugLogBlocker(*it->second);
                    }
                } else {
                    u.setPosition(rootTarget);
                }
            };
            const auto publicUnitRotation = [](GameObject& u) {
                return world::orientationWorldRotation(u, u.orientationObject());
            };
            unitType["rotation"] = publicUnitRotation;
            unitType["set_rotation"] = [](GameObject& u, const core::math::Quaternion& r) {
                if (u.linkTransformActive() && u.hasExternallyParentedRoots()
                    && u.orientationObject() != &u) {
                    world::setObjectWorldRotation(*u.orientationObject(), r);
                    return;
                }
                world::setOrientationWorldRotation(u, u.orientationObject(), r);
            };
            // GameObject-specific local transform getters/setters (native transform node; distinct from
            // public position/rotation which target the orientation_object). Linked attachments
            // (ECM jammer, cutscene units, weapon grips) use set_local_* in parent-object space.
            unitType["local_position"] = [](GameObject& u) { return u.localPosition(); };
            unitType["local_rotation"] = [](GameObject& u) { return u.localRotation(); };
            unitType["set_local_position"] = [](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u) || va.size() < 1 || !va[0].is<core::math::Vector3>()) return;
                u.setLocalPosition(va[0].as<core::math::Vector3>());
            };
            unitType["set_local_rotation"] = [](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u) || va.size() < 1 || !va[0].is<core::math::Quaternion>())
                    return;
                u.setLocalRotation(va[0].as<core::math::Quaternion>());
            };
            unitType["m_position"] = [](GameObject& u, sol::variadic_args va) -> core::math::Vector3 {
                core::math::Vector3 p = u.getPosition();
                if (va.size() >= 1 && va[0].is<core::math::Vector3>())
                    va[0].as<core::math::Vector3&>() = p;
                return p;
            };
            unitType["m_rotation"] = [](GameObject& u, sol::variadic_args va) -> core::math::Quaternion {
                core::math::Quaternion r = u.getRotation();
                if (va.size() >= 1 && va[0].is<core::math::Quaternion>())
                    va[0].as<core::math::Quaternion&>() = r;
                return r;
            };
            // Public GameObject position/rotation above target orientation_object. Raw m_position /
            // m_rotation remain the root-space accessors for code that explicitly asks for them.
            unitType["get_object"] = [](GameObject& u, core::Idstring name) -> SceneNode* {
                // Native Unit:get_object is a recursive tree search starting at the unit root and
                // returns nil on a miss. Returning the unit root as a fallback broke callers that
                // probe optional attachment objects: CopDamage:set_pickup does
                //   if unit:get_object(Idstring("g_acc_"..id)) then obj:set_visibility(false) end
                // and the fallback root matched the guard, hiding the whole character whenever a
                // pickup was dropped (death / intimidation tie). Optional objects must be nil so
                // `if obj then` skips them like the original engine.
                return u.getObject(name);
            };
            // Unit:set_visibility(object_name, visible) toggles ONE named object in the unit's tree.
            // This is the op sequences use to open/close doors and swap costume parts
            // (CoreSequenceManager ObjectElement: env.dest_unit:set_visibility(Idstring(name), vis)).
            // GameObject inherits SceneNode's single-argument set_visibility(bool) through sol::bases, so
            // without this overload the two-argument call landed on a binding expecting one bool and
            // the sequence silently changed nothing. The 1-arg form is kept for the inherited use.
            unitType["set_visibility"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() >= 2 && va[0].is<core::Idstring>()) {
                    const bool vis = va[1].as<bool>();
                    // Groups first: the name is usually a <graphic_group>, not an SceneNode. A door's
                    // "sawicongroup" holds its saw/lockpick icon plates, and a sequence hides them
                    // when the door no longer offers that interaction. Resolving only objects made
                    // every such call a silent no-op and left the icons on screen.
                    // A group toggle sets the GROUP's own visibility, never the members' node
                    // flags. Those are two independent states in the original (the <graphics> list
                    // vs. the node's visibility byte), combined at
                    // draw time. Writing through to the members, as this did, wiped the per-object
                    // state that <graphics enabled=> seeded and that <object> sequence ops set: one
                    // set_visibility("character", false) on a criminal flattened all ~41 of its
                    // objects, and the four that should stay on could never come back.
                    if (u.graphicGroup(va[0].as<core::Idstring>().raw_hash())) {
                        u.setGraphicGroupVisible(va[0].as<core::Idstring>().raw_hash(), vis);
                        return;
                    }
                    // Not a group: fall back to a single named object. A name that matches neither
                    // is not an error — the original engine's lookup walks its list and simply
                    // returns when it finds nothing, so silence here is the correct behaviour.
                    //
                    // SceneNode::getObject only walks m_children — it never crosses into a LINKED
                    // child GameObject's own SceneNode tree (GameObject::linkChild keeps m_linkedChildren as a
                    // separate list, never merged into m_children). A weapon assembled from several
                    // linked part-units (body/slide/magazine, each its own GameObject) calling
                    // weapon_root:set_visibility("g_slide_lod1", false) to hide a non-selected sight
                    // variant would silently no-op if that node belongs to a linked child's tree —
                    // A per-unit name registry populated at GameObject::link time resolves this in
                    // the engine (the linked child's SceneNode is baked into the PARENT's own
                    // object list), so the engine's version of this call reaches linked children.
                    // Search linked children (recursively, they can nest) before giving up.
                    std::function<SceneNode*(GameObject&, const core::Idstring&)> findRecursive =
                        [&](GameObject& unit, const core::Idstring& name) -> SceneNode* {
                        if (SceneNode* found = unit.getObject(name)) return found;
                        for (GameObject* child : unit.linkedChildren())
                            if (child)
                                if (SceneNode* found = findRecursive(*child, name))
                                    return found;
                        return nullptr;
                    };
                    SceneNode* o = findRecursive(u, va[0].as<core::Idstring>());
                    if (o) {
                        o->setVisible(vis);
                    }
                    return;
                }
                if (va.size() >= 1 && va[0].get_type() == sol::type::boolean) {
                    const bool vis = va[0].as<bool>();
                    u.setVisible(vis);
                }
            };
            // Enumerate the unit's objects of a given type.
            //
            // "light" answers from the unit's parsed Light sections. Returning an empty list here
            // is NOT harmless: MenuSceneManager:_change_workbench_room_lights loops
            // `while loaded_lights < 5` over the result and only leaves once it has found five
            // named lights, so an empty list froze the whole game on entering the armour menu.
            //
            // Other types (notably "material", asked for by MaskExt:apply_blueprint to push
            // tint_color variables) are still unexposed and yield an empty list, which those
            // callers do handle — they loop and skip, so the mask renders untinted.
            unitType["get_objects_by_type"] = [](GameObject& u, sol::this_state ts,
                                                 sol::variadic_args va) {
                sol::state_view l(ts);
                sol::table out = l.create_table();
                if (!va.size()) return out;

                uint64_t typeHash = 0;
                if (const sol::object a = va[0]; a.is<core::Idstring>())
                    typeHash = a.as<core::Idstring>().raw_hash();
                else if (a.get_type() == sol::type::string)
                    typeHash = core::math::Hash64::hashString(a.as<std::string>(), 0);

                static const uint64_t kLight = core::math::Hash64::hashString("light", 0);
                if (typeHash != kLight) return out;

                int n = 1;
                for (world::Light* light : u.lights())
                    if (light) out[n++] = light;
                return out;
            };
            unitType["oobb"] = &GameObject::oobb;
            // orientation_object: the SceneNode named by the .object's
            // <diesel orientation_object="..">  (e.g. "rp_crazy_lion_mask"/"rp_wpn_*"), parsed
            // at spawn and resolved from the unit's child tree; falls back to the unit root.
            unitType["orientation_object"] = [](GameObject& u) -> SceneNode* { return u.orientationObject(); };
            // (orientationObject() returns the rp_* reference node, used by Unit:link 3-arg
            //  alignment; the mask's rp node does NOT carry a Z->Y conversion, so the mask roll
            //  is a separate model up-axis issue.)
            // NOTE: no `alive` stub here. It used to be registered as a constant `true` and then
            // overwritten further down with the real GameObject::isLive check — correct only by virtue of
            // the assignment order, and silently reverted to "every stale handle is alive" by any
            // reordering. Diesel guards on `alive(unit)` almost everywhere, so that regression would
            // be both severe and hard to trace. Single definition only, at the isLive site.
            // Unit:id() is the NETWORK id, and -1 specifically means "not network-synced" — Lua
            // branches on that constant (WorldDefinition:_project_assign_unit_data,
            // CoreUnitDamage:_check_send_sync_proximity_activation, DOTManager:add_doted_enemy,
            // CriminalsManager:get_any_unit). Returning a flat 0 claimed every unit in the world
            // was synced under id 0, so those guards took the wrong branch everywhere. The wire-id
            // registry holds the truth and keeps UINT16_MAX separate from valid wire id0.
            unitType["id"] = [](GameObject& u) -> int {
                const uint16_t wire = core::manager::UnitNetworkManager::instance().wireIdOf(&u);
                return wire != core::manager::UnitNetworkManager::kInvalidUnitId ? static_cast<int>(wire) : -1;
            };
            // Editor UnitData (ScriptUnitData). Almost every .unit declares
            // <extension name="unit_data" class="ScriptUnitData">, and instantiateUnitExtensions
            // already builds a REAL instance of that Lua class for it (metatable set, vars applied,
            // init() called) — stored in s_unit_extensions same as "base"/"damage"/etc. Prefer that
            // real instance over the synthetic table below: scriptunitdata.lua's ScriptUnitData
            // defines actual methods (add_destroy_listener/remove_destroy_listener chief among
            // them), and this binding used to shadow it with a plain field bag that has none.
            // PlayerInventory:equip_shield falls back from unit:base() (shields declare no "base")
            // to exactly unit:unit_data():add_destroy_listener(...), tests
            // `listener_class.add_destroy_listener` first, and errors out ("Shield unit lacks
            // destroy listener") and aborts the equip when it's missing — which it always was
            // against the synthetic table, so the shield unit spawned but never linked onto the
            // player. The same gap breaks anything else driven by a destroy-listener on
            // unit_data() (ScriptUnitData:destroy fires _destroy_listener_holder, e.g. a shot lock
            // prop opening its door the instant it dies instead of waiting for a later poll).
            //
            // A ~300-unit minority (loose cash/paper props etc.) declares no unit_data extension at
            // all; for those s_unit_extensions has no "unit_data" entry and we keep the old lazy
            // per-unit bag so unconditional `unit:unit_data().field = x` writes on them still work.
            unitType["unit_data"] = [](GameObject& u, sol::this_state ts) -> sol::object {
                if (sol::object ext = getExtension(u, "unit_data"); ext.is<sol::table>())
                    return ext;
                auto it = s_unitData.find(&u);
                if (it == s_unitData.end())
                    it = s_unitData.emplace(&u, sol::state_view(ts).create_table()).first;
                return it->second;
            };
            unitType["author"] = [](GameObject&) -> std::string { return ""; };
            // effect_spawner(name): per-unit effect-spawner lookup used by sequences. We have no
            // effect-spawner objects; sequences guard with `if effect_spawner then`, so returning nil
            // makes the method exist and the effect branch skip cleanly.
            // editable_gui(): per-unit editable-text-GUI extension (_setup_editable_gui). Guarded by
            // `if not unit:editable_gui() then return end`, so nil makes the method exist and the
            // editable-GUI setup skip cleanly.
            // decal_surface(): per-unit decal-surface extension (DecalMeshElement sequences). Guarded
            // by `if not decal_surface then ... return end`, so nil makes the method exist and the
            // decal sequence skip cleanly (we have no decal system).
            // ladder(): per-unit ladder extension (_setup_ladder). Guarded by `if not unit:ladder()
            // then ... return end`, so nil makes the method exist and ladder data load skip cleanly.
            // zipline(): per-unit zipline extension (_setup_zipline). Guarded by `if not unit:zipline()
            // then return end`, so nil makes the method exist and zipline data load skip cleanly.
            // brain(): per-unit AI brain extension (enemies/civilians). All call sites guard with
            // `if unit:brain() then unit:brain():set_spawn_ai(...) end`, so nil makes the method exist
            // and AI setup skip cleanly (we have no AI brain simulation).
            // material(name): a render material handle MaterialElement sequences tweak
            // (set_variable/set_diffuse_color/set_glossiness/...). We don't expose live material params,
            // so return a stub whose setters are no-ops (sequence applies cleanly, no visual change)
            // and getters return nil. Guarded by `if material then` in the corpus.
            unitType["material"] = [](GameObject&, sol::this_state ts, sol::variadic_args) -> sol::table {
                sol::table m = sol::state_view(ts).create_table();
                m.set_function("set_variable",        [](sol::variadic_args) {});
                m.set_function("set_diffuse_color",   [](sol::variadic_args) {});
                m.set_function("set_glossiness",      [](sol::variadic_args) {});
                m.set_function("set_render_template", [](sol::variadic_args) {});
                m.set_function("set_time",            [](sol::variadic_args) {});
                // Material time-animation control: MaterialElement:set_material_state does
                // material[state](material, ...) with state in {stop, play, pause}
                // (MaterialElement.TIMER_STATE_MAP). We don't animate materials — no-ops.
                m.set_function("stop",                [](sol::variadic_args) {});
                m.set_function("play",                [](sol::variadic_args) {});
                m.set_function("pause",               [](sol::variadic_args) {});
                m.set_function("diffuse_color",       [](sol::variadic_args) -> sol::object { return sol::lua_nil; });
                m.set_function("diffuse_color_alpha", [](sol::variadic_args) { return 1.0; });
                return m;
            };
            // ---- Bulk stubs for the remaining native getters and per-unit extension accessors the
            // corpus calls (gathered from Lua usage + the unit method table). Extension accessors
            // (weapon/vehicle/carry_data/...) return nil — call sites guard with `if unit:x() then`;
            // native getters return sensible neutral values. These cover units/extensions we don't
            // simulate so mission/sequence/AI code resolves instead of hitting nil-method crashes.
            // Extension accessors -> nil:
            // Table-returning getters -> empty table:
            // anim_groups(): the unit's own <animation_group> names, in `.object` declaration
            // order. CoreUnitDamage:save/load walks this to store each group's playhead; while it
            // answered an empty table the loop never ran, so door/mechanism animation state was
            // never captured into (or restored from) the save/sync blob. Each entry is an Idstring,
            // which anim_time/anim_is_playing accept and hash by raw value.
            unitType["anim_groups"] = [](GameObject& u, sol::this_state ts) -> sol::table {
                sol::state_view l(ts);
                sol::table t = l.create_table();
                int i = 1;
                for (const uint64_t h : u.animGroupOrder()) t[i++] = core::Idstring(h);
                return t;
            };
            unitType["extensions"] = [](GameObject&, sol::this_state ts) -> sol::table { return sol::state_view(ts).create_table(); };
            // unit:raycast(...) — same query language as World:raycast (parseRayQuery/runRayQuery),
            // but implicitly ignoring the calling unit itself, matching Diesel's per-unit raycast
            // convention (a unit's own ground/vision rays must not hit its own body). This binding
            // was missing entirely, which matters a lot more than a missing method usually would:
            // CopMovement:upd_ground_ray calls `self._unit:raycast(..., "ray_type", "walk")` EVERY
            // FRAME to find the real floor under an AI unit's feet, blending toward the hit height.
            // With no such method the call errored every frame (caught upstream, so no crash was
            // visible), ground correction never ran, and AI position height stayed pinned to
            // NavTracker:field_z() — the nav room's bilinear-interpolated CORNER height — forever.
            // That's coarse per-room data, not the real floor mesh, so anywhere it disagrees with
            // actual geometry (stairs, ramps, small floor dips/rises) the unit walks in air or
            // through the floor. This is the fix for that.
            unitType["raycast"] = [](GameObject& u, sol::this_state ts, sol::variadic_args va) -> sol::object {
                RayQuery q = parseRayQuery(va);
                if (!q.valid) return q.report ? sol::make_object(ts, false) : sol::object(sol::lua_nil);
                q.ignore.push_back(&u);
                const auto hits = runRayQuery(q);
                // "report" (copdamage.lua suppression/spotting checks): plain boolean, not the hit
                // table -- same contract as World:raycast's report flag.
                if (q.report) {
                    for (const auto& h : hits)
                        if (world::RayCastService::filterHit(h, q)) return sol::make_object(ts, true);
                    return sol::make_object(ts, false);
                }
                for (const auto& h : hits)
                    if (sol::object e = makeRayHit(ts, h, q); e.valid()) return e;
                // PETROL_NAV_DEBUG: CopMovement:upd_ground_ray is this binding's main caller
                // (ray_type "walk"), and "still floats/clips through the floor" after unit:raycast
                // started existing means the MISS is happening somewhere past that — either no
                // physics geometry there at all, or geometry present but filtered out by ray_type/
                // slot_mask/ignore. Print which, capped, so a run pinpoints it instead of another
                // guess.
                static const bool navDebug = std::getenv("PETROL_NAV_DEBUG") != nullptr;
                if (navDebug) {
                    bool wantsWalk = false;
                    static const uint64_t kWalk = core::math::Hash64::hashString("walk", 0);
                    for (const uint64_t rt : q.rayTypes) if (rt == kWalk) wantsWalk = true;
                    if (wantsWalk) {
                        static unsigned n = 0;
                        if (++n <= 60) {
                            std::printf("[navray] MISS #%u unit='%s' from(%.1f,%.1f,%.1f) to(%.1f,%.1f,%.1f) "
                                        "raw_hits=%zu\n",
                                        n, u.getName().tostring().c_str(), q.from.x, q.from.y, q.from.z,
                                        q.to.x, q.to.y, q.to.z, hits.size());
                            for (const auto& h : hits) {
                                GameObject* hu = GameObject::byBody(h.body);
                                const auto* rec = hu ? hu->bodyById(h.body) : nullptr;
                                const auto* meta = (hu && rec)
                                    ? diesel::physicsMetadata().findBody(*hu, h.body) : nullptr;
                                bool hasWalk = false;
                                if (meta) {
                                    hasWalk = std::find(meta->rayTypes.begin(), meta->rayTypes.end(), kWalk) != meta->rayTypes.end();
                                    if (std::find(meta->removedRayTypes.begin(), meta->removedRayTypes.end(), kWalk)
                                        != meta->removedRayTypes.end()) hasWalk = false;
                                }
                                std::printf("   body %u unit='%s' hasWalkRayType=%d point.z=%.1f\n",
                                            h.body, hu ? hu->getName().tostring().c_str() : "-", hasWalk, h.point.z);
                            }
                        }
                    }
                }
                return sol::lua_nil;
            };
            // Unit:find_units - same volume query as World:find_units (same parser and argument index).
            // Shipped Lua calls it from
            // coresequencemanager:do_area_damage, so an empty answer silently disabled area damage.
            unitType["find_units"] = [](GameObject&, sol::this_state ts, sol::variadic_args va) -> sol::table {
                return findUnitsTable(ts, va);
            };
            // get_objects(pattern): named SceneNode descendants whose name matches the wildcard
            // pattern ("*", "g_*", "gfx_*", ...). The unit root itself is not an object entry.
            unitType["get_objects"] = [](GameObject& u, sol::this_state ts, sol::variadic_args va) -> sol::table {
                sol::state_view l(ts);
                sol::table out = l.create_table();
                if (va.size() < 1) return out;
                const std::string pattern = nameStringOf(va[0]);
                if (pattern.empty()) return out;
                int n = 1;
                std::function<void(SceneNode&)> visit = [&](SceneNode& node) {
                    for (const auto& child : node.children()) {
                        if (!child) continue;
                        const std::string name = child->getName().s();
                        if (wildcardMatch(pattern, name)) out[n++] = child.get();
                        visit(*child);
                    }
                };
                visit(u);
                return out;
            };
            // get_units_by_type(type): linked child units matching the requested type name.
            unitType["get_units_by_type"] = [](GameObject& u, sol::this_state ts, sol::variadic_args va) -> sol::table {
                sol::state_view l(ts);
                sol::table out = l.create_table();
                if (va.size() < 1) return out;
                const std::string wanted = nameStringOf(va[0]);
                if (wanted.empty()) return out;
                int n = 1;
                for (GameObject* c : u.linkedChildren()) {
                    if (!c || !GameObject::isLive(c)) continue;
                    if (wanted == "*" || c->typeName() == wanted) out[n++] = luaUnit(c);
                }
                return out;
            };
            // used_texture_names(): unique texture resource paths referenced by the unit's meshes.
            unitType["used_texture_names"] = [](GameObject& u, sol::this_state ts, sol::variadic_args) -> sol::table {
                sol::state_view l(ts);
                sol::table out = l.create_table();
                std::unordered_set<std::string> seen;
                int n = 1;
                for (auto& mi : u.getMeshes())
                    for (auto& am : mi.atomMaterials)
                        for (const auto& [slot, path] : am.textures) {
                            (void)slot;
                            if (path.empty() || !seen.insert(path).second) continue;
                            out[n++] = path;
                        }
                return out;
            };
            // Vector/Rotation getters:
            // velocity(): the active mover's commanded velocity when there is one, otherwise the
            // unit's first dynamic body's linear velocity.
            unitType["velocity"] = [](GameObject& u) -> core::math::Vector3 {
                if (const auto it = s_movers.find(&u); it != s_movers.end() && it->second)
                    return it->second->velocity();
                auto& phys = physics::PhysicsWorld::instance();
                if (!phys.ready()) return {};
                for (auto& b : u.physicsBodies()) {
                    if (b.keyframed || b.bodyId == physics::INVALID_BODY) continue;
                    if (phys.getBodyMotionType(b.bodyId) != physics::MotionType::Dynamic) continue;
                    return phys.getBodyLinearVelocity(b.bodyId);
                }
                return {};
            };
            // A unit with a mover reports the mover's measured velocity. Returning a
            // flat zero here was not a harmless stub: PlayerStandard rebuilds _last_velocity_xy from
            // this value EVERY frame, so the walk always accelerated from a standstill and bottomed
            // out on that function's 100 u/s floor — no acceleration, and walk (350) and run (575)
            // felt identical. Units without a mover keep the neutral zero.
            unitType["sampled_velocity"] = [](GameObject& u) {
                const auto it = s_movers.find(&u);
                return it != s_movers.end() && it->second ? it->second->sampledVelocity()
                                                          : core::math::Vector3();
            };
            // get_active_mover_offset(): capsule centre above the feet; 0 without an active mover.
            unitType["get_active_mover_offset"] = [](GameObject& u) -> double {
                const auto it = s_movers.find(&u);
                if (it == s_movers.end() || !it->second) return 0.0;
                if (const auto ov = s_moverOffsets.find(&u); ov != s_moverOffsets.end())
                    return static_cast<double>(ov->second);
                return static_cast<double>(it->second->height() * 0.5f);
            };
            unitType["get_animation_delta_position"] = [](GameObject& u, sol::variadic_args) { return u.animationDeltaPosition(); };
            unitType["get_animation_delta_rotation"] = [](GameObject& u, sol::variadic_args) { return u.animationDeltaRotation(); };
            // Numeric getters -> 0:
            // Unit:mass() — the mass of the unit's dynamic body. Returned 0 before, which silently
            // disabled every caller of the `unit:push(unit:mass(), ...)` idiom.
            unitType["mass"] = [](GameObject& u) -> double {
                auto& phys = physics::PhysicsWorld::instance();
                if (!phys.ready()) return 0.0;
                for (auto& b : u.physicsBodies()) {
                    if (b.keyframed || b.bodyId == physics::INVALID_BODY) continue;
                    const float m = phys.getBodyMass(b.bodyId);
                    if (m > 0.f) return m;
                }
                return 0.0;
            };
            unitType["bounding_sphere_radius"] = [](GameObject& u) -> double {
                return static_cast<double>(u.cullRadius());
            };
            // get_body_index(ids_name) -> 0-based index of that body in the unit's body list,
            // -1 when the unit has no body of that name. The lookup searches the unit's
            // body-name map and answers -1 on a miss. Damage paths (copdamage, sentrygundamage,
            // husk*damage) use the index to
            // say WHICH body was hit, and coresequencemanager:set_cat_state2 keys per-body state by
            // it — a constant 0 collapsed every body of a unit onto index 0.
            unitType["get_body_index"] = [](GameObject& u, sol::variadic_args va) -> int {
                if (va.size() < 1) return -1;
                uint64_t nameHash = 0;
                if (va[0].is<core::Idstring>())   nameHash = va[0].as<core::Idstring>().raw_hash();
                else if (va[0].is<std::string>()) nameHash = core::math::Hash64::hashString(va[0].as<std::string>(), 0);
                else return -1;
                const auto& bodies = u.physicsBodies();
                for (size_t i = 0; i < bodies.size(); ++i)
                    if (bodies[i].nameHash == nameHash) return static_cast<int>(i);
                return -1;
            };
            unitType["atom_count"] = [](GameObject&, sol::variadic_args) { return 0; };
            unitType["nr_models"] = [](GameObject&) { return 0; };
            unitType["vertex_count"] = [](GameObject&, sol::variadic_args) { return 0; };
            unitType["triangle_count"] = [](GameObject&, sol::variadic_args) { return 0; };
            unitType["geometry_memory_use"] = [](GameObject&, sol::variadic_args) { return 0; };
            unitType["lod_dist"] = [](GameObject&, sol::variadic_args) { return 0.0; };
            // Boolean getters -> false:
            unitType["occluded"] = [](GameObject&) { return false; };
            unitType["has_material_assigned"] = [](GameObject& u, sol::variadic_args va) -> bool {
                if (va.size() < 1) return false;
                const uint64_t want = nameHashOf(va[0]);
                if (!want) return false;
                for (auto& mi : u.getMeshes())
                    for (auto& am : mi.atomMaterials)
                        if (am.materialNameHash == want) return true;
                return false;
            };
            unitType["is_category"] = [](GameObject&, sol::variadic_args) { return false; };
            unitType["is_model_instance"] = [](GameObject&, sol::variadic_args) { return false; };
            unitType["is_usable"] = [](GameObject&, sol::variadic_args) { return false; };
            unitType["ammo_full"] = [](GameObject&, sol::variadic_args) { return false; };
            // String getters -> empty:
            unitType["model_name"] = [](GameObject&, sol::variadic_args) -> std::string { return ""; };
            unitType["model_filename"] = [](GameObject&, sol::variadic_args) -> std::string { return ""; };
            unitType["unit_filename"] = [](GameObject&, sol::variadic_args) -> std::string { return ""; };
            unitType["diesel_filename"] = [](GameObject&, sol::variadic_args) -> std::string { return ""; };
            unitType["last_export_source"] = [](GameObject&, sol::variadic_args) -> std::string { return ""; };
            // Action methods -> no-op:
            unitType["warp"] = [](GameObject&, sol::variadic_args) {};
            unitType["play_at"] = [](GameObject&, sol::variadic_args) {};
            unitType["clear"] = [](GameObject&, sol::variadic_args) {};
            unitType["check_state"] = [](GameObject&, sol::variadic_args) {};
            unitType["add_unit"] = [](GameObject&, sol::variadic_args) {};
            unitType["add_page"] = [](GameObject&, sol::variadic_args) {};
            unitType["add_ammo_to_pool"] = [](GameObject&, sol::variadic_args) {};
            unitType["add_water_collision_callback"] = [](GameObject&, sol::variadic_args) {};
            unitType["remove_water_collision_callback"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_value"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_keyframed"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_mask_offset"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_morph_target_expressions"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_extension_update"] = [](GameObject& u, sol::variadic_args va) { setExtUpdate(u, va); };
            unitType["_unmount"] = [](GameObject&, sol::variadic_args) {};
            // mission_element_data() / ai_editor_data(): per-unit field-bag extensions written during
            // assign_unit_data (unit:mission_element_data().script = ..., unit:ai_editor_data()[k]=v).
            // Persistent per-unit tables (cleared on swap) just like unit_data/wire_data.
            unitType["mission_element_data"] = [](GameObject& u, sol::this_state ts) -> sol::table {
                auto it = s_missionElementData.find(&u);
                if (it == s_missionElementData.end())
                    it = s_missionElementData.emplace(&u, sol::state_view(ts).create_table()).first;
                return it->second;
            };
            unitType["ai_editor_data"] = [](GameObject& u, sol::this_state ts) -> sol::table {
                auto it = s_aiEditorData.find(&u);
                if (it == s_aiEditorData.end())
                    it = s_aiEditorData.emplace(&u, sol::state_view(ts).create_table()).first;
                return it->second;
            };
            // mission_element(): per-unit mission-element extension (declared in the .unit of
            // mission-marker units like motion_path_marker, not on ordinary game units).
            // preplanninghelper.lua does `local me = unit:mission_element(); if me ~= nil then`,
            // so it must be a real-extension-or-nil accessor like mission_door_device/timer_gui
            // below — NOT an always-truthy fake object. An always-truthy stub here previously made
            // every unit report a mission_element, which is wrong on any unit that isn't one.
            // No hardcoding needed: the generic GameObject __index fallback (registered above) already
            // resolves any unlisted name to getExtension(u, name), so simply not registering this
            // key gives the correct behavior. This entry is a no-op kept only as documentation.
            // mission_door_device() / timer_gui(): per-unit extensions on spawned mission-door props
            // (MissionDoor:spawn). Called unguarded (:set_parent_data, :set_can_jam). An extension
            // accessor must answer nil when the unit has no such extension, and Diesel branches on
            // exactly that. gen_interactable_drill_small declares only unit_data, damage, base,
            // interaction and timer_gui — no mission_door_device — so
            //   local can_place = not unit:mission_door_device() or unit:mission_door_device():can_place()
            // must take the `not nil` branch and yield true. A stub that fakes a missing extension
            // (always-truthy) is worse than no stub: it inverts every `if unit:xxx() then` guard in
            // the corpus — here it flipped can_place to false, i.e. every placement ran the
            // "cannot place" path.
            //
            // The real TimerGui extension is a Lua class built at spawn; when the unit has one it
            // must win over any fake stand-in — a no-op set_can_jam/no start previously made a
            // drill's <function extension="timer_gui" function="start"> element fail to resolve and
            // die quietly, so the drill never started its timer or switched on its repair
            // interaction. interactionext.lua:2668 guards with
            // `if unit:timer_gui() and unit:timer_gui():is_visible()`, which a truthy stub turns
            // into a false positive on every unit in the level that has no timer at all.
            //
            // Neither needs registering here: the generic GameObject __index fallback above already
            // resolves any unlisted name to getExtension(u, name), which is exactly this behavior.
            // wire_data: another per-unit Diesel extension (ScriptWireData), a field bag used by
            // _create_wires_unit (only .slack across the whole corpus). Same persistent-table model
            // as unit_data.
            unitType["wire_data"] = [](GameObject& u, sol::this_state ts) -> sol::table {
                auto it = s_wireData.find(&u);
                if (it == s_wireData.end())
                    it = s_wireData.emplace(&u, sol::state_view(ts).create_table()).first;
                return it->second;
            };
            unitType["editor_id"] = [](GameObject& u) {
                return static_cast<int64_t>(diesel::DieselUnitRegistry::instance()->editorId(&u));
            };
            unitType["set_editor_id"] = [](GameObject& u, sol::object id) {
                if (id.is<int64_t>())
                    diesel::DieselUnitRegistry::instance()->setEditorId(
                        &u, static_cast<uint64_t>(id.as<int64_t>()));
            };
            // (period:int, near, radius, far:float), no return; writes only those four fields (the LOD
            // counter is not reset).
            // Lenient like lua_tointeger/lua_tonumber (missing or non-numeric arguments read as 0).
            unitType["set_animation_lod"] = [](GameObject& u, sol::variadic_args va) {
                const auto num = [&](size_t i) {
                    return i < va.size() && va[i].is<double>() ? va[i].as<double>() : 0.0;
                };
                u.setAnimationLod(static_cast<int>(num(0)), static_cast<float>(num(1)),
                                  static_cast<float>(num(2)), static_cast<float>(num(3)));
            };
            // _setup_disable_shadow: toggle shadow casting. No shadow pass here, so no-op.
            unitType["set_shadows_disabled"] = [](GameObject&, sol::variadic_args) {};
            // Native GameObject action/setter methods (from the original unit method table the original engine) that
            // drive physics / bodies / constraints / movers / render-templates we don't simulate.
            // Bound as no-ops: not performing the action is safe (the alternative is a nil-method
            // crash mid-sequence). Getters/accessors that must return real objects are added
            // separately with correct stubs.
            unitType["set_animations_enabled"] = [](GameObject& u, sol::variadic_args va) {
                const bool enabled = va.size() == 0 || va[0].get_type() != sol::type::boolean
                    ? true : va[0].as<bool>();
                u.setAnimationsEnabled(enabled);
            };
            unitType["set_animatable_enabled"] = [](GameObject&, sol::variadic_args) {};
            // set_object_visibility(name, visible): toggles one named object node in the unit's tree.
            unitType["set_object_visibility"] = [](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u) || va.size() < 2) return;
                const uint64_t h = nameHashOf(va[0]);
                if (!h) return;
                bool vis = true;
                if (va[1].get_type() == sol::type::boolean) vis = va[1].as<bool>();
                else if (va[1].get_type() == sol::type::nil || va[1].get_type() == sol::type::none) vis = false;
                if (SceneNode* node = findUnitObjectRecursive(u, core::Idstring(h)))
                    node->setVisible(vis);
            };
            // Unit:set_driving(mode) — NOT a no-op: "animation" hands the unit's transform to the
            // root track for the length of a scripted act, which is the only thing that carries an
            // AI along an act (CopActionAct never sets a position itself). See AnimationDriving.hpp
            // and GameObject::updateAnimation. Stubbing this is what left scripted AI running on the spot.
            unitType["set_driving"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() < 1 || va[0].get_type() != sol::type::string) return;
                u.setDrivingMode(world::parseDrivingMode(va[0].as<std::string_view>(), u.drivingMode()));
            };
            // Unit:driving() - getter returns the stored driving mode name.
            unitType["driving"] = [](GameObject& u) -> std::string {
                return std::string(world::drivingModeName(u.drivingMode()));
            };
            // Unit:set_velocity(v) — set the dynamic body's linear velocity outright.
            unitType["set_velocity"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() < 1 || !va[0].is<core::math::Vector3>()) return;
                auto& phys = physics::PhysicsWorld::instance();
                if (!phys.ready()) return;
                const core::math::Vector3 v = va[0].as<core::math::Vector3>();
                for (auto& b : u.physicsBodies()) {
                    if (b.keyframed || b.bodyId == physics::INVALID_BODY) continue;
                    if (phys.getBodyMotionType(b.bodyId) != physics::MotionType::Dynamic) continue;
                    phys.setBodyVelocity(b.bodyId, v, phys.getBodyAngularVelocity(b.bodyId));
                    return;
                }
            };
            // add_velocity(v): add v to the linear velocity of the unit's first dynamic body.
            unitType["add_velocity"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() < 1 || !va[0].is<core::math::Vector3>()) return;
                auto& phys = physics::PhysicsWorld::instance();
                if (!phys.ready()) return;
                const core::math::Vector3 dv = va[0].as<core::math::Vector3>();
                for (auto& b : u.physicsBodies()) {
                    if (b.keyframed || b.bodyId == physics::INVALID_BODY) continue;
                    if (phys.getBodyMotionType(b.bodyId) != physics::MotionType::Dynamic) continue;
                    phys.addBodyLinearVelocityDelta(b.bodyId, dv);
                    return;
                }
            };
            unitType["set_spawn_delayed"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_active_mover_offset"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() < 1 || va[0].get_type() != sol::type::number) return;
                const auto it = s_movers.find(&u);
                if (it == s_movers.end() || !it->second) return;
                s_moverOffsets[&u] = va[0].as<float>();
            };
            unitType["set_animation_timer"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_radius"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() < 1 || va[0].get_type() != sol::type::number) return;
                const float r = va[0].as<float>();
                if (!(r > 0.f)) return;
                if (auto it = s_movers.find(&u); it != s_movers.end() && it->second)
                    it->second->setSize(r, it->second->height());
            };
            unitType["set_separate"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_separate_distance"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_separate_weight"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_body_collision_callback"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() >= 1 && va[0].is<sol::protected_function>())
                    s_bodyCollisionCallbacks[&u] = va[0].as<sol::protected_function>();
                else
                    s_bodyCollisionCallbacks.erase(&u);
            };
            unitType["set_body_activation_callback"] = [](GameObject& unit, sol::optional<sol::protected_function> fn) {
                if (fn && fn->valid()) s_bodyActivityCallbacks[&unit] = {*fn};
                else s_bodyActivityCallbacks.erase(&unit);
            };
            unitType["set_body_enabled_callback"] = [](GameObject&, sol::variadic_args) {};
            unitType["add_body_activation_callback"] = [](GameObject& unit, sol::protected_function fn) {
                if (!fn.valid()) return;
                auto& callbacks = s_bodyActivityCallbacks[&unit];
                if (std::find(callbacks.begin(), callbacks.end(), fn) == callbacks.end())
                    callbacks.push_back(std::move(fn));
            };
            unitType["add_body_enabled_callback"] = [](GameObject&, sol::variadic_args) {};
            unitType["remove_body_activation_callback"] = [](GameObject& unit, sol::protected_function fn) {
                if (const auto it = s_bodyActivityCallbacks.find(&unit); it != s_bodyActivityCallbacks.end()) {
                    std::erase(it->second, fn);
                    if (it->second.empty()) s_bodyActivityCallbacks.erase(it);
                }
            };
            unitType["remove_body_enabled_callback"] = [](GameObject&, sol::variadic_args) {};
            unitType["clear_body_activation_callbacks"] = [](GameObject& unit) {
                s_bodyActivityCallbacks.erase(&unit);
            };
            unitType["clear_body_enabled_callbacks"] = [](GameObject&, sol::variadic_args) {};
            // Joints: CoreSequenceManager ConstraintElement calls these with the constraint name
            // (an Idstring or a plain string). switch_to_ragdoll enables the character's joints
            // right as the ragdoll bodies go dynamic; freeze_ragdoll disables them again. Before,
            // these were no-ops, so enabling the bodies produced a pile of unconnected limbs.
            const auto constraintNameHash = [](const sol::object& a) -> uint64_t {
                if (a.is<core::Idstring>()) return a.as<core::Idstring>().raw_hash();
                if (a.is<std::string>()) return core::math::Hash64::hashString(a.as<std::string>(), 0);
                return 0;
            };
            unitType["enable_constraint"] = [constraintNameHash](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u) || va.size() < 1) return;
                const uint64_t h = constraintNameHash(va[0]);
                if (h) u.enableConstraint(h);
            };
            unitType["disable_constraint"] = [constraintNameHash](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u) || va.size() < 1) return;
                const uint64_t h = constraintNameHash(va[0]);
                if (h) u.disableConstraint(h);
            };
            unitType["enable_constraint_group"] = [](GameObject&, sol::variadic_args) {};
            unitType["disable_constraint_group"] = [](GameObject&, sol::variadic_args) {};
            unitType["remove_constraint"] = [constraintNameHash](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u) || va.size() < 1) return;
                const uint64_t h = constraintNameHash(va[0]);
                if (h) u.removeConstraint(h);
            };
            unitType["switch_body_on"] = [](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u) || va.size() < 1) return;
                const uint64_t h = nameHashOf(va[0]);
                if (!h) return;
                const uint32_t id = u.bodyIdByName(h);
                if (id != physics::INVALID_BODY) setUnitBodyEnabled(u, id, true, true);
            };
            unitType["switch_body_off"] = [](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u) || va.size() < 1) return;
                const uint64_t h = nameHashOf(va[0]);
                if (!h) return;
                const uint32_t id = u.bodyIdByName(h);
                if (id != physics::INVALID_BODY) setUnitBodyEnabled(u, id, false, true);
            };
            unitType["switch_body_on_with_no_velocity"] = [](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u) || va.size() < 1) return;
                const uint64_t h = nameHashOf(va[0]);
                if (!h) return;
                const uint32_t id = u.bodyIdByName(h);
                if (id != physics::INVALID_BODY) setUnitBodyEnabled(u, id, true, false);
            };
            unitType["update_render_templates"] = [](GameObject&, sol::variadic_args) {};
            unitType["refresh_object_materials"] = [](GameObject&, sol::variadic_args) {};
            unitType["reload_anim_state_machine"] = [](GameObject&, sol::variadic_args) {};
            unitType["release_animation"] = [](GameObject&, sol::variadic_args) {};
            // activate_mover(mover_id, velocity): create the character mover at the unit's feet.
            // mover() returns it; stepMovers() advances it each frame and writes the position back.
            unitType["activate_mover"] = [](GameObject& u, sol::variadic_args va) {
                // activate_mover(MOVER_STAND / MOVER_DUCK, velocity): Diesel SWAPS the capsule for a
                // shorter or taller one and PlayerStandard crouches purely through this call
                // (the mover is looked up by name-Idstring in the unit's own table). The
                // geometry comes from the .unit's <movers>, NOT from constants here: the player is
                // size="60 60 165" standing and "60 60 80" ducking, i.e. radius 30 either way.
                static const uint64_t kStand = core::Idstring("stand").raw_hash();
                uint64_t wantedId = kStand;
                if (va.size() && va[0].is<core::Idstring>())
                    wantedId = va[0].as<core::Idstring>().raw_hash();

                // An unknown mover id falls back to `stand`, as before. A unit that declares no
                // <movers> at all keeps CharacterMover's defaults, which ARE the player's capsule.
                const auto& unitMovers =
                    diesel::DieselUnitMetadataRegistry::instance()->movers(u.getName().raw_hash());
                const UnitMoverSpec* spec = findUnitMover(unitMovers, wantedId);
                if (!spec && wantedId != kStand) spec = findUnitMover(unitMovers, kStand);

                const auto applyShape = [spec, wantedId](DieselCharacterMover& mv) {
                    if (!spec) return;
                    // Trace every capsule SWAP. "The camera goes up and down while crouching" is
                    // most likely PlayerStandard toggling stand/duck every frame (its _can_stand
                    // probe flickering), and that is indistinguishable from a mover bug without
                    // seeing whether the swap itself repeats. Only prints when the height actually
                    // changes, so a steady crouch is silent and a toggle is a stream.
                    static const bool trace = std::getenv("PETROL_MOVER_DEBUG") != nullptr;
                    if (trace && mv.height() != spec->height) {
                        static unsigned n = 0;
                        if (++n <= 60)
                            std::printf("[moverswap] #%u id=%llu h %.1f -> %.1f feet.z=%.2f\n",
                                        n, (unsigned long long)wantedId, mv.height(), spec->height,
                                        mv.position().z);
                    }
                    mv.setSize(spec->radius, spec->height);
                    // Only if the file actually SAID one. UnitMoverSpec::maxFloorAngle defaults to
                    // 0 — which is also what floatAttr yields for a malformed value — and
                    // setMaxFloorAngle stores the cosine, so 0 degrees becomes walkableNormalZ 1.0:
                    // "walkable" then means a normal of exactly straight up and nothing in a real
                    // level qualifies. The character would be permanently airborne and fall through
                    // the world. A <mover> that omits the attribute must instead keep the mover's
                    // own default (cos 70, the player's), so guard the call rather than the parse —
                    // the spec stays a lossless record of what the file said. An explicit
                    // max_floor_angle="0" is deliberately treated the same as an absent one: the
                    // value is unusable either way, and 0 is what floatAttr also yields for a
                    // malformed number, so the two cannot be told apart here anyway.
                    // The upper bound matters just as much: past 90 the cosine goes NEGATIVE, and
                    // since every walkability test is abs(normal.z) >= walkableZ, a vertical WALL
                    // would then count as floor — the opposite failure, and a nastier one. NaN
                    // fails both comparisons and is rejected with it.
                    if (spec->maxFloorAngle > 0.f && spec->maxFloorAngle < 90.f)
                        mv.setMaxFloorAngle(spec->maxFloorAngle);
                    // <mover restitution>: how much of a blocked move is thrown back off the surface.
                    // 0 (the default, and what an absent attribute parses to) means no bounce, which
                    // is what every mover behaved as before this was wired up. Negative is
                    // meaningless and NaN fails the comparison, so both are left at the default.
                    if (spec->restitution > 0.f && spec->restitution <= 1.f)
                        mv.setRestitution(spec->restitution);
                    // <mover max_hard_floor_angle>: the second threshold, combined with the first so the STRICTER
                    // of the two decides walkability. Parsed since the mover spec was written and applied by
                    // nothing until now.
                    if (spec->maxHardFloorAngle > 0.f && spec->maxHardFloorAngle < 90.f)
                        mv.setMaxHardFloorAngle(spec->maxHardFloorAngle);
                    // <mover damping>: the airborne velocity decay. 0 (an absent attribute) keeps
                    // the plain Euler step, so this changes nothing for movers that do not ask.
                    if (spec->damping > 0.f) mv.setDamping(spec->damping);
                    // <mover damp_standing>: the standing-state decay toward the (0,0,-100) pull.
                    if (spec->dampStanding > 0.f) mv.setDampStanding(spec->dampStanding);
                    // <mover push_force>: how hard the character shoves `pushed_by_mover` props it
                    // walks into. Parsed since the spec was written, applied by nothing until now.
                    if (spec->pushForce > 0.f) mv.setPushForce(spec->pushForce);
                    // <mover mass>: half of the push impulse, and parsed by nobody until now.
                    if (spec->mass > 0.f) mv.setMass(spec->mass);
                    // <mover uphill_cost>: uphill slope speed tradeoff. 0 keeps full horizontal
                    // speed on climbs (the duck mover declares 0); the standing mover uses 0.2.
                    mv.setUphillCost(spec->uphillCost);
                    // <mover high_quality>: chooses the multi-plane crease solver variant.
                    mv.setHighQuality(spec->highQuality);
                };

                u.setControllerActive(true);
                const uint64_t ownerToken =
                    static_cast<uint64_t>(static_cast<uint32_t>(u.id())) + 1ull;
                if (auto it = s_movers.find(&u); it != s_movers.end() && it->second) {
                    applyShape(*it->second);   // feet stay put, only the capsule changes
                    it->second->setOwnerToken(ownerToken);
                    s_moverOffsets.erase(&u);
                    return;
                }
                auto mv = std::make_unique<DieselCharacterMover>();
                mv->setPosition(u.getPosition());
                mv->setOwnerToken(ownerToken);
                mv->resetSampling();
                applyShape(*mv);
                // Seed the mover's personal ignore set with the unit's OWN bodies so the sweep
                // never snags on the character's own collision. (Most of these live on the Moving
                // layer the mover already skips, but a unit-with-mover that owns a static body
                // would otherwise self-block.)
                std::vector<physics::BodyId> own;
                for (const auto& body : u.physicsBodies())
                    if (body.bodyId != physics::INVALID_BODY) own.push_back(body.bodyId);
                mv->setIgnoredBodies(std::move(own));
                s_movers[&u] = std::move(mv);
                s_moverOffsets.erase(&u);
            };
            // kill_mover(): drop the character mover and stop being mover-driven. Two callers matter
            // and neither is a death: CopMovement:post_init calls it at SPAWN (AI characters are
            // driven by set_driving("script") over the nav mesh, never by a capsule), and the player
            // states call it when handing control to something else (arrested, bleedout, turret).
            // As a no-op it left a stepped mover behind and, more importantly, no way for the engine
            // to tell a mover-driven unit from one that merely declares <movers> — see
            // GameObject::setControllerActive and the readback in Scene::update.
            unitType["kill_mover"] = [](GameObject& u, sol::variadic_args) {
                u.setControllerActive(false);
                s_movers.erase(&u);
                s_moverOffsets.erase(&u);
                s_moverCollisionCallbacks.erase(&u);
            };

            // unit:timer() / unit:animation_timer() — gameplay times itself against these, e.g.
            // RaycastWeaponBase:start_shooting_allowed():
            //   self._next_fire_allowed <= self._unit:timer():time()
            // Without them unit:timer() was nil and every shot threw "attempt to index a nil value",
            // so start_shooting_allowed() failed and the weapon never fired.
            unitType["timer"] = [](GameObject& u, sol::this_state ts) -> sol::object {
                if (const auto it = s_unitTimers.find(&u); it != s_unitTimers.end() && it->second.valid())
                    return it->second;
                auto* tm = core::TimerManager::instance();
                return tm ? sol::make_object(sol::state_view(ts), &diesel::timers::game(*tm)) : sol::lua_nil;
            };
            unitType["set_timer"] = [](GameObject& u, sol::object t) { s_unitTimers[&u] = std::move(t); };
            unitType["animation_timer"] = [](GameObject& u, sol::this_state ts) -> sol::object {
                if (const auto it = s_unitAnimTimers.find(&u); it != s_unitAnimTimers.end() && it->second.valid())
                    return it->second;
                auto* tm = core::TimerManager::instance();
                return tm ? sol::make_object(sol::state_view(ts), &diesel::timers::gameAnimation(*tm)) : sol::lua_nil;
            };
            unitType["set_animation_timer"] = [](GameObject& u, sol::object t) { s_unitAnimTimers[&u] = std::move(t); };
            // warp_to(rotation, position): teleport without collision; warp_to_floor(rotation,
            // position) raycasts down from pos+100 to pos-200 and lands on the first hit.
            unitType["warp_to"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() < 2 || !va[0].is<core::math::Quaternion>()
                    || !va[1].is<core::math::Vector3>()) return;
                applyUnitWarp(u, va[0].as<core::math::Quaternion>(),
                              va[1].as<core::math::Vector3>());
            };
            unitType["warp_to_floor"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() < 2 || !va[0].is<core::math::Quaternion>()
                    || !va[1].is<core::math::Vector3>()) return;
                const core::math::Quaternion rot = va[0].as<core::math::Quaternion>();
                core::math::Vector3 pos = va[1].as<core::math::Vector3>();
                auto& phys = physics::PhysicsWorld::instance();
                if (phys.ready()) {
                    const core::math::Vector3 from(pos.x, pos.y, pos.z + 100.f);
                    const core::math::Vector3 to(pos.x, pos.y, pos.z - 200.f);
                    std::unordered_set<physics::BodyId> own;
                    for (const auto& b : u.physicsBodies())
                        if (b.bodyId != physics::INVALID_BODY) own.insert(b.bodyId);
                    for (const auto& hit : phys.raycastAll(from, to)) {
                        if (own.count(hit.body)) continue;
                        pos = hit.point;
                        break;
                    }
                }
                applyUnitWarp(u, rot, pos);
            };
            unitType["disable_rendering_permanent"] = [](GameObject& u, sol::variadic_args) {
                if (GameObject::isLive(&u)) u.disableRenderingPermanent();
            };
            // activate_graphic_group(name): switch the unit to that display set. Sequences use it to
            // change a prop's whole appearance — a drill spawns showing its placement outline and
            // swaps to the full model once placed. As a no-op every group stayed drawn at once, so
            // the drill was fully visible before the player ever put it down.
            unitType["activate_graphic_group"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() > 0 && va[0].is<core::Idstring>()) {
                    u.activateGraphicGroup(va[0].as<core::Idstring>().raw_hash());
                }
            };
            unitType["set_approximate_orientation"] = [](GameObject&, sol::variadic_args) {};
            // Unit:push(mass, velocity) / Unit:push_at(mass, velocity, point) — Diesel's way of
            // launching a physics unit: an impulse of `mass * velocity`, at the centre of mass or at
            // a given world point. This is how a thrown bag is thrown.
            //
            // These were NO-OP STUBS, which is why a thrown bag never moved: the bag's dynamic body
            // was simulating correctly, it just never received the throw. (The other half — nothing
            // read a dynamic body's transform back onto its unit — is fixed in Scene.cpp.)
            //
            // The impulse goes to the unit's first DYNAMIC body, the same one that drives the unit.
            const auto pushBody = [](GameObject& u, float mass, const core::math::Vector3& vel,
                                     const core::math::Vector3* at) {
                auto& phys = physics::PhysicsWorld::instance();
                if (!phys.ready() || mass <= 0.f) return;
                for (auto& b : u.physicsBodies()) {
                    if (b.keyframed || b.bodyId == physics::INVALID_BODY) continue;
                    if (phys.getBodyMotionType(b.bodyId) != physics::MotionType::Dynamic) continue;
                    const core::math::Vector3 impulse(vel.x * mass, vel.y * mass, vel.z * mass);
                    if (at) phys.addBodyImpulseAtPoint(b.bodyId, impulse, *at);
                    else    phys.addBodyImpulse(b.bodyId, impulse);
                    return;
                }
            };
            // Argument shapes vary across the corpus (some callers pass only a velocity), so read
            // them tolerantly rather than refusing to throw the bag over a signature mismatch.
            unitType["push"] = [pushBody](GameObject& u, sol::variadic_args va) {
                if (va.size() >= 2 && va[0].is<float>() && va[1].is<core::math::Vector3>())
                    pushBody(u, va[0].as<float>(), va[1].as<core::math::Vector3>(), nullptr);
                else if (va.size() >= 1 && va[0].is<core::math::Vector3>())
                    pushBody(u, 1.f, va[0].as<core::math::Vector3>(), nullptr);
            };
            unitType["push_at"] = [pushBody](GameObject& u, sol::variadic_args va) {
                if (va.size() >= 3 && va[0].is<float>() && va[1].is<core::math::Vector3>()
                    && va[2].is<core::math::Vector3>()) {
                    const core::math::Vector3 at = va[2].as<core::math::Vector3>();
                    pushBody(u, va[0].as<float>(), va[1].as<core::math::Vector3>(), &at);
                } else if (va.size() >= 2 && va[0].is<float>()
                           && va[1].is<core::math::Vector3>()) {
                    pushBody(u, va[0].as<float>(), va[1].as<core::math::Vector3>(), nullptr);
                }
            };
            // sound_source(): unit audio emitter. No audio playback subsystem here, so return a stub
            // exposing the methods sequences call on it (post_event / set_rtpc / set_switch).
            unitType["sound_source"] = [](GameObject&, sol::this_state ts) -> sol::table {
                // Full no-audio sound-source stub. Sequences (WwiseElement) drive these on the
                // per-unit source: post_event/set_position/set_orientation/stop/set_switch/set_rtpc/
                // delete/link across the corpus.
                sol::table ss = sol::state_view(ts).create_table();
                ss.set_function("post_event",      [](sol::variadic_args) {});
                ss.set_function("set_rtpc",        [](sol::variadic_args) {});
                ss.set_function("set_switch",      [](sol::variadic_args) {});
                ss.set_function("set_position",    [](sol::variadic_args) {});
                ss.set_function("set_orientation", [](sol::variadic_args) {});
                ss.set_function("stop",            [](sol::variadic_args) {});
                ss.set_function("link",            [](sol::variadic_args) {});
                ss.set_function("delete",          [](sol::variadic_args) {});
                return ss;
            };
            // the engine's Node:key (the reference) returns a unique per-instance
            // integer handle (lazy global counter), NOT the unit type. Using the
            // name hash made all instances of a type share a key, so hiding one
            // lobby/henchman character overwrote the main character's entry in
            // _character_visibilities. Return the per-instance id instead.
            unitType["key"] = [](GameObject& u) { return u.id(); };
            unitType["set_visible"] = [](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u)) return;
                const bool v = va.size() > 0 && va[0].is<bool>() ? va[0].as<bool>() : true;
                u.setVisible(v);
            };
            unitType["set_enabled"] = [](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u)) return; // stale Lua handle to a freed unit
                bool e = va.size() > 0 && va[0].is<bool>() ? va[0].as<bool>() : true;
                u.setEnabled(e);
            };
            // Report real liveness (overrides SceneNode's always-true alive for units), so Diesel's
            // pervasive `if alive(unit)` guards skip units freed out from under their Lua handles.
            unitType["alive"] = [](GameObject& u) { return GameObject::isLive(&u); };
            // Sequence <material_config> op: swap the unit's material_config and
            // re-resolve each mesh's template+textures from it (arg0 = config path,
            // Idstring or string; trailing args are sync/callback/prio, ignored).
            // Current material_config hash as an Idstring (0 until one is applied).
            // CosmeticsWeaponBase compares this against the target config and only
            // re-applies on change, so returning the last-applied hash avoids redundant
            // swaps and matches set_material_config's bookkeeping.
            unitType["material_config"] = [](GameObject& u) { return core::Idstring(u.lastMaterialOverride()); };
            unitType["set_material_config"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() < 1) return;
                const sol::object cfg = va[0];
                uint64_t h = 0;
                if (cfg.is<core::Idstring>()) h = cfg.as<core::Idstring>().raw_hash();
                else if (cfg.is<std::string>()) h = core::math::Hash64::hashString(cfg.as<std::string>(), 0);
                if (h) core::Scene::instance()->applyMaterialOverride(u, h);
            };
            unitType["visible"] = &GameObject::isVisible;
            unitType["enabled"] = &GameObject::isEnabled;
            // set_moving([bool]): toggles the unit's "moving" flag. Diesel default=1
            // (set_moving() with no args = true). The movement extension reads this
            // to decide whether to apply locomotion deltas.
            unitType["set_moving"] = [](GameObject& u, sol::variadic_args va) {
                bool v = true; // default: no arg = true
                if (va.size() > 0 && va[0].get_type() == sol::type::boolean)
                    v = va[0].as<bool>();
                else if (va.size() > 0 && va[0].get_type() == sol::type::number)
                    v = va[0].as<int>() != 0;
                u.setMoving(v);
            };
            // moving: read-only property, returns the moving flag.
            unitType["moving"] = [](GameObject& u) { return u.isMoving(); };
            // set_slot(slot_int): stores a slot mask bit on the unit.
            unitType["set_slot"] = [](GameObject& u, sol::variadic_args va) {
                if (!GameObject::isLive(&u)) return;
                if (va.size() > 0 && va[0].get_type() == sol::type::number)
                    diesel::slotManager().setSlot(&u, va[0].as<int>());
            };
            // the engine Unit:link signatures:
            // unit:link(object_name, child_unit [, child_object_name])
            // unit:link(child_unit)
            // Re-parent child_unit under this unit so the enable tree
            // (MenuSceneManager:_set_unit_enabled_tree, which walks children)
            // hides a character together with its mask/weapon units. The child's
            // world position is set by the caller (the menu snaps masks to the
            // head object), so linking is purely structural here.
            unitType["link"] = [](GameObject& u, sol::variadic_args va) {
                // link(parent_obj_name, child_unit [, child_obj_name]) or link(child_unit).
                // The child follows the parent's named object (bone); if a child object name
                // is given, that child locator is aligned onto the parent bone. Capture the
                // first object name as the parent bone, the second as the child object, and
                // the GameObject arg as the child.
                GameObject* child = nullptr;
                uint64_t parentBone = 0, childObj = 0;
                auto nameHash = [](const sol::object& a) -> uint64_t {
                    if (a.is<core::Idstring>()) return a.as<core::Idstring>().raw_hash();
                    if (a.is<std::string>()) return core::math::Hash64::hashString(a.as<std::string>(), 0);
                    return 0;
                };
                for (size_t i = 0; i < va.size(); i++) {
                    const sol::object a = va[i];
                    if (a.is<GameObject*>()) { if (!child) child = a.as<GameObject*>(); }
                    else if (const uint64_t h = nameHash(a)) {
                        if (!parentBone) parentBone = h; else if (!childObj) childObj = h;
                    }
                }
                if (!child || !GameObject::isLive(child) || child == &u) return;
                // Native dispatcher validates named objects in their owning units before calling
                // the link core; a failed lookup is a no-op (no parent/child relation recorded).
                SceneNode* parentObject = nullptr;
                SceneNode* childLocator = nullptr;
                if (parentBone) {
                    parentObject = u.getObject(core::Idstring(parentBone));
                    if (!parentObject) return;
                }
                if (childObj) {
                    childLocator = child->getObject(core::Idstring(childObj));
                    if (!childLocator) return;
                }
                child->linkTo(&u, parentObject, childLocator);
            };
            unitType["unlink"] = [](GameObject& u) { u.unlinkFromParent(); };
            unitType["parent"] = [](GameObject& u, sol::this_state ts) -> sol::object {
                if (GameObject* p = u.linkedParent())
                    return sol::make_object(sol::state_view(ts), luaUnit(p));
                return sol::nil;
            };
            unitType["children"] = [](GameObject& u, sol::this_state ts) {
                sol::state_view l(ts);
                sol::table t = l.create_table();
                int i = 1;
                for (GameObject* c : u.linkedChildren()) t[i++] = luaUnit(c);
                return t;
            };
            // body(name|index) -> the unit's physics body, backed by the real Jolt body created
            // from the unit's .object <bodies>. Returns a cached Lua handle per (unit, body) so
            // :set_extension()/:extension() persist and repeated calls yield the same body (as
            // PlayerDamage:init / CoreUnitDamage expect). Position/enabled route to the Jolt body.
            s_unitBodyLookup = [](GameObject& u, sol::this_state ts, sol::variadic_args va) -> sol::object {
                std::string name;
                uint64_t nameHash = 0;
                uint32_t bodyId   = 0xFFFFFFFFu;
                bool resolved     = false;

                if (va.size() >= 1) {
                    if (va[0].get_type() == sol::type::number) {
                        // Diesel indexes bodies 0-based straight into the unit's body vector and
                        // answers nil past the end (the original engine: the number branch
                        // bounds-checks against (end-begin)>>3, then returns begin[i], else 0).
                        // We used to synthesize the *name* "body_<i>" and hash it, which matched
                        // nothing yet still handed back a handle carrying an invalid body id —
                        // so every sequence element that walks bodies operated on a phantom.
                        const auto idx = static_cast<long long>(va[0].as<double>());
                        const auto& bodies = u.physicsBodies();
                        if (idx < 0 || idx >= static_cast<long long>(bodies.size()))
                            return sol::nil;
                        const auto& rec = bodies[static_cast<size_t>(idx)];
                        name = rec.name; nameHash = rec.nameHash; bodyId = rec.bodyId;
                        resolved = true;
                    }
                    else if (va[0].is<std::string>())    name = va[0].as<std::string>();
                    else if (va[0].is<core::Idstring>()) {
                        const auto id = va[0].as<core::Idstring>();
                        for (const auto& rec : u.physicsBodies()) {
                            if (rec.nameHash != id.raw_hash()) continue;
                            name = rec.name; nameHash = rec.nameHash; bodyId = rec.bodyId;
                            resolved = true;
                            break;
                        }
                        if (!resolved) return sol::nil;
                    }
                }
                if (!resolved) nameHash = core::math::Hash64::hashString(name, 0);

                auto cacheKey = std::make_pair(&u, nameHash);
                if (auto it = s_bodyHandles.find(cacheKey); it != s_bodyHandles.end())
                    return it->second;

                if (!resolved) bodyId = u.bodyIdByName(nameHash);
                sol::state_view l(ts);
                sol::table b = l.create_table();
                // The physics id, carried on the handle so a raycast's "ignore_body" can resolve a
                // Lua body back to the body it must skip. PlayerStandard:_can_stand needs exactly
                // this: on hitting a body it re-casts with that body ignored, and without the id
                // the re-cast returns the same hit forever.
                b["_body_id"] = bodyId;
                b.set_function("set_extension", [](sol::table self, sol::object ext) { self["_ext"] = ext; });
                // REVERTED AGAIN - even returning the real per-unit s_unit_extensions table (shared
                // object identity) broke level init:
                // coresequencemanager.lua's run_sequence trigger got a `dest_unit_damage_ext` that
                // exists but lacks `get_unit_element`, and the level came up with 0 active cameras.
                // Something reads body:extension() expecting EITHER nil (skip) OR the specific extension
                // object itself (not the {damage=..., movement=..., ...} bag) — the exact shape the
                // real engine hands back evidently isn't just "the unit's extensions dict" in every
                // caller's eyes, or there is a second, different code path this doesn't account for.
                // Back to always-nil (the only behaviour confirmed NOT to break anything) until this
                // gets root-caused properly instead of guessed at again.
                //
                // Compatibility shim: CoreUnitDamage puts a CoreBodyDamage instance in
                // extension().damage, but PlayerDamage overwrites the player's inflict_reciever body
                // with PlayerBodyDamage, which only defines damage_fire. RaycastWeaponBase:on_collision
                // assumes any body with a damage extension answers damage_bullet/damage_damage/
                // damage_bullet_type and threw when cop bullets hit the player. Keep those methods
                // callable as no-ops on any damage object that lacks them; the subsequent
                // character_damage path still applies the actual bullet damage to the player.
                b.set_function("extension", [](sol::table self) -> sol::object {
                    sol::object ext = self["_ext"];
                    if (ext.is<sol::table>()) {
                        sol::table extTbl = ext.as<sol::table>();
                        sol::object dmgObj = extTbl["damage"];
                        if (dmgObj.is<sol::table>()) {
                            sol::table dmg = dmgObj.as<sol::table>();
                            for (const char* name : {"damage_bullet", "damage_damage", "damage_bullet_type"}) {
                                sol::object fn = dmg[name];
                                if (!fn.valid() || fn.get_type() != sol::type::function)
                                    dmg[name] = [](sol::variadic_args) {};
                            }
                        }
                    }
                    return ext;
                });
                b.set_function("key",           [nameHash]() { return std::to_string(nameHash); });
                b.set_function("active", [bodyId]() {
                    return physics::PhysicsWorld::instance().isBodyAwake(bodyId);
                });
                b.set_function("name",          [name]() { return core::Idstring(name); });
                b.set_function("position",      [bodyId]() -> core::math::Vector3 {
                    core::math::Vector3 p; core::math::Quaternion q;
                    physics::PhysicsWorld::instance().getBodyTransform(bodyId, p, q);
                    return p;
                });
                b.set_function("m_position",    [bodyId](sol::variadic_args) -> core::math::Vector3 {
                    core::math::Vector3 p; core::math::Quaternion q;
                    physics::PhysicsWorld::instance().getBodyTransform(bodyId, p, q);
                    return p;
                });
                b.set_function("rotation",      [bodyId]() -> core::math::Quaternion {
                    core::math::Vector3 p; core::math::Quaternion q;
                    physics::PhysicsWorld::instance().getBodyTransform(bodyId, p, q);
                    return q;
                });
                // Native body enable (bit 1) vs unit enable (bit 2): actor exists iff both bits are
                // set. Enabling a previously disabled body creates a fresh actor at the reference
                // node's current world pose, zeroes velocities, and (for set_enabled, not
                // enable_with_no_velocity) transfers the cached animation-derived linear+angular
                // velocity. Disabling destroys the actor while keeping cached pose history.
                const auto setBodyEnabledNative = [up = &u, bodyId](bool e, bool refreshVelocity) {
                    setUnitBodyEnabled(*up, bodyId, e, refreshVelocity);
                };
                b.set_function("set_enabled",   [setBodyEnabledNative](sol::object, bool e) {
                    setBodyEnabledNative(e, true);
                });
                b.set_function("enable_with_no_velocity", [setBodyEnabledNative](sol::variadic_args) {
                    setBodyEnabledNative(true, false);
                });
                // mass()/push_at(): CopDamage:_spawn_head_gadget does
                // `local body = unit:body(0); body:push_at(body:mass(), dir*speed, pos)` directly on
                // the BODY handle, not the unit — Unit:mass()/push_at() already existed but this
                // table had neither, so every head-gadget spawn (helmet/hat knocked off a dead cop)
                // crashed the update loop with "attempt to call method 'mass' (a nil value)".
                b.set_function("mass",          [bodyId]() -> double {
                    auto& phys = physics::PhysicsWorld::instance();
                    return phys.ready() && bodyId != physics::INVALID_BODY ? phys.getBodyMass(bodyId) : 0.0;
                });
                b.set_function("push_at",       [bodyId](sol::object, sol::variadic_args va) {
                    auto& phys = physics::PhysicsWorld::instance();
                    if (!phys.ready() || bodyId == physics::INVALID_BODY) return;
                    if (va.size() < 2 || !va[0].is<float>() || !va[1].is<core::math::Vector3>()) return;
                    const float mass = va[0].as<float>();
                    if (mass <= 0.f) return;
                    const core::math::Vector3 vel = va[1].as<core::math::Vector3>();
                    const core::math::Vector3 impulse(vel.x * mass, vel.y * mass, vel.z * mass);
                    if (va.size() >= 3 && va[2].is<core::math::Vector3>())
                        phys.addBodyImpulseAtPoint(bodyId, impulse, va[2].as<core::math::Vector3>());
                    else
                        phys.addBodyImpulse(bodyId, impulse);
                });
                b.set_function("push",          [bodyId](sol::object, sol::variadic_args va) {
                    auto& phys = physics::PhysicsWorld::instance();
                    if (!phys.ready() || bodyId == physics::INVALID_BODY) return;
                    if (va.size() < 2 || !va[0].is<float>() || !va[1].is<core::math::Vector3>()) return;
                    const float mass = va[0].as<float>();
                    if (mass <= 0.f) return;
                    const core::math::Vector3 vel = va[1].as<core::math::Vector3>();
                    phys.addBodyImpulse(bodyId, core::math::Vector3(vel.x * mass, vel.y * mass, vel.z * mass));
                });
                // velocity(): PlayerStandard:_chk_floor_moving_pos calls this on the body under
                // the ground ray to detect a moving floor (lift/train). Static level bodies
                // report zero, which is the answer that keeps the player on solid ground.
                b.set_function("velocity",      [bodyId]() -> core::math::Vector3 {
                    return physics::PhysicsWorld::instance().getBodyLinearVelocity(bodyId);
                });
                b.set_function("angular_velocity", [bodyId]() -> core::math::Vector3 {
                    return physics::PhysicsWorld::instance().getBodyAngularVelocity(bodyId);
                });
                b.set_function("set_collisions_enabled", [](sol::variadic_args) {});
                // The motion type lives in TWO places and both must move together: Jolt decides how
                // the body simulates, and the unit's own PhysicsBody record decides what
                // Scene::update does with it each frame (teleport onto the attach node, or read the
                // simulated result back onto the unit). Updating only Jolt is what left ragdolls
                // hanging in the air — see GameObject::setBodyKeyframed.
                b.set_function("set_keyframed", [up = &u, bodyId](sol::object, sol::variadic_args) {
                    auto& phys = physics::PhysicsWorld::instance();
                    const auto motion = phys.getBodyMotionType(bodyId);
                    if (motion == physics::MotionType::Kinematic) {
                        if (GameObject::isLive(up)) up->setBodyKeyframed(bodyId, true);
                        return; // native set_keyframed on already-keyframed body is a no-op
                    }
                    phys.setBodyMotionType(bodyId, physics::MotionType::Kinematic);
                    if (GameObject::isLive(up)) up->setBodyKeyframed(bodyId, true);
                });
                b.set_function("set_velocity", [bodyId](sol::object, const core::math::Vector3& v) {
                    // Native set_velocity writes linear velocity only; angular stays untouched.
                    physics::PhysicsWorld::instance().setBodyLinearVelocity(bodyId, v);
                });
                b.set_function("set_angular_velocity", [bodyId](sol::object, const core::math::Vector3& w) {
                    physics::PhysicsWorld::instance().setBodyAngularVelocity(bodyId, w);
                });
                // Collision-script: CarryInteractionExt tags a thrown bag's bodies so its
                // set_body_collision_callback fires on impact (explode / take fall damage). A
                // non-empty tag arms the body in the physics world; the empty tag disarms it.
                b.set_function("set_collision_script_tag", [up = &u, bodyId](sol::object, sol::object t) {
                    static const uint64_t kEmpty = core::Idstring("").raw_hash();
                    const uint64_t tag = t.is<core::Idstring>() ? t.as<core::Idstring>().raw_hash()
                                       : t.is<std::string>()
                                             ? core::math::Hash64::hashString(t.as<std::string>(), 0)
                                             : kEmpty;
                    if (!GameObject::isLive(up)) return;
                    for (auto& rec : up->physicsBodies())
                        if (rec.bodyId == bodyId) {
                            if (auto* meta = diesel::physicsMetadata().findBody(*up, bodyId))
                                meta->collisionScriptTag = tag;
                            break;
                        }
                    physics::PhysicsWorld::instance().setBodyCollisionScript(bodyId, tag != kEmpty);
                });
                b.set_function("set_collision_script_filter", [up = &u, bodyId](sol::object, sol::object f) {
                    if (!GameObject::isLive(up)) return;
                    const float speed = f.is<double>() ? static_cast<float>(f.as<double>()) : -1.f;
                    for (auto& rec : up->physicsBodies())
                        if (rec.bodyId == bodyId) {
                            if (auto* meta = diesel::physicsMetadata().findBody(*up, bodyId))
                                meta->collisionScriptFilterSpeed = speed;
                            break;
                        }
                });
                b.set_function("set_collision_script_quiet_time", [up = &u, bodyId](sol::object, sol::object q) {
                    const float qt = q.is<double>() ? static_cast<float>(q.as<double>()) : 0.f;
                    if (!GameObject::isLive(up)) return;
                    for (auto& rec : up->physicsBodies())
                        if (rec.bodyId == bodyId) {
                            if (auto* meta = diesel::physicsMetadata().findBody(*up, bodyId))
                                meta->collisionScriptQuietTime = qt;
                            break;
                        }
                });
                // The rest of Diesel's Body surface. Sequences drive doors
                // and destructibles through BodyElement, whose FUNC_MAP calls these directly —
                // body:add_ray_type / remove_ray_type / set_collides_with_mover / set_pushed_by_mover
                // / set_mover / set_motion / interpolate. A missing one is not a silent no-op: the
                // call hits nil, the sequence aborts mid-way, and the door stays shut.
                // Ray types and the mover flag are backed by real per-body state; the motion ones
                // have no counterpart while bodies are keyframed, so they are honest no-ops.
                {
                    auto rayTypeHash = [](const sol::object& t) -> uint64_t {
                        if (t.is<core::Idstring>()) return t.as<core::Idstring>().raw_hash();
                        if (t.is<std::string>()) return core::math::Hash64::hashString(t.as<std::string>(), 0);
                        return 0ull;
                    };
                    b.set_function("add_ray_type", [up = &u, bodyId, rayTypeHash](sol::object, sol::object t) {
                        const uint64_t h = rayTypeHash(t);
                        if (!h || !GameObject::isLive(up)) return;
                        for (auto& rec : up->physicsBodies()) {
                            if (rec.bodyId != bodyId) continue;
                            auto* meta = diesel::physicsMetadata().findBody(*up, bodyId);
                            if (!meta) return;
                            std::erase(meta->removedRayTypes, h);
                            if (std::find(meta->rayTypes.begin(), meta->rayTypes.end(), h) == meta->rayTypes.end())
                                meta->rayTypes.push_back(h);
                            return;
                        }
                    });
                    b.set_function("remove_ray_type", [up = &u, bodyId, rayTypeHash](sol::object, sol::object t) {
                        const uint64_t h = rayTypeHash(t);
                        if (!h || !GameObject::isLive(up)) return;
                        for (auto& rec : up->physicsBodies()) {
                            if (rec.bodyId != bodyId) continue;
                            auto* meta = diesel::physicsMetadata().findBody(*up, bodyId);
                            if (!meta) return;
                            std::erase(meta->rayTypes, h);
                            if (std::find(meta->removedRayTypes.begin(), meta->removedRayTypes.end(), h)
                                == meta->removedRayTypes.end())
                                meta->removedRayTypes.push_back(h);
                            return;
                        }
                    });
                    b.set_function("set_collides_with_mover", [up = &u, bodyId](sol::object, bool on) {
                        if (!GameObject::isLive(up)) return;
                        for (auto& rec : up->physicsBodies())
                            if (rec.bodyId == bodyId) {
                                if (auto* meta = diesel::physicsMetadata().findBody(*up, bodyId))
                                    meta->collidesWithMover = on;
                                // Push the flag into physics too: the body keeps its layer, so the
                                // mover's sweep/overlap/ground query only honour a mid-game flip
                                // through this transparency set (a sequence opening a door leaf, etc.).
                                physics::PhysicsWorld::instance().setBodyMoverCollision(bodyId, on);
                                return;
                            }
                    });
                    b.set_function("collides_with_mover", [up = &u, bodyId](sol::variadic_args) -> bool {
                        if (!GameObject::isLive(up)) return true;
                        return diesel::physicsMetadata().collidesWithMover(*up, bodyId);
                    });
                    b.set_function("collisions_enabled", [](sol::variadic_args) { return true; });
                    b.set_function("set_pushed_by_mover", [bodyId](sol::object, bool on) {
                        physics::PhysicsWorld::instance().setBodyTakesMoverForce(bodyId, on);
                    });
                    b.set_function("set_mover",           [](sol::variadic_args) {});
                    b.set_function("set_motion",          [](sol::variadic_args) {});
                    b.set_function("set_dynamic", [up = &u, bodyId](sol::object, sol::variadic_args) {
                        auto& phys = physics::PhysicsWorld::instance();
                        const auto oldMotion = phys.getBodyMotionType(bodyId);
                        if (oldMotion == physics::MotionType::Dynamic) {
                            // Native set_dynamic on an already-dynamic body is a complete no-op:
                            // no pose sync, no velocity seed, no history changes.
                            if (GameObject::isLive(up)) up->setBodyKeyframed(bodyId, false);
                            return;
                        }
                        phys.setBodyMotionType(bodyId, physics::MotionType::Dynamic);
                        if (GameObject::isLive(up)) {
                            up->setBodyKeyframed(bodyId, false);
                            auto* rec = up->physicsBodyById(bodyId);
                            if (rec && phys.isBodyActive(bodyId)) {
                                core::math::Vector3 targetPos;
                                core::math::Quaternion targetRot;
                                up->bodyTargetTransform(*rec, targetPos, targetRot);
                                if (oldMotion == physics::MotionType::Static) {
                                    // fixed -> dynamic recreates fresh zero-velocity actor
                                    phys.setBodyLinearVelocity(bodyId, {0.f, 0.f, 0.f});
                                    phys.setBodyAngularVelocity(bodyId, {0.f, 0.f, 0.f});
                                }
                                // keyframed -> dynamic: clear kinematic, place at reference pose;
                                // Jolt keeps the kinematic MoveKinematic velocity, no explicit seed.
                                phys.setBodyTransform(bodyId, targetPos, targetRot);
                            }
                        }
                    });
                    b.set_function("set_fixed", [up = &u, bodyId](sol::object, sol::variadic_args) {
                        auto& phys = physics::PhysicsWorld::instance();
                        if (phys.getBodyMotionType(bodyId) == physics::MotionType::Static) {
                            if (GameObject::isLive(up)) up->setBodyKeyframed(bodyId, false);
                            return;
                        }
                        phys.setBodyMotionType(bodyId, physics::MotionType::Static);
                        // Static bodies are neither driven by a node nor simulated; leaving the
                        // record keyframed would teleport them onto their attach node forever.
                        if (GameObject::isLive(up)) up->setBodyKeyframed(bodyId, false);
                    });
                    b.set_function("interpolate",         [](sol::variadic_args) {});
                    b.set_function("set_disable_collision_with_unit", [](sol::variadic_args) {});
                }
                // Real state queries: CopActionHurt:_start_ragdoll zeroes velocity only on dynamic
                // bodies, and shotgun pushes / explosions check enabled() and dynamic() before
                // applying impulses. Hard-coded stubs made those loops never fire.
                b.set_function("enabled",       [bodyId]() -> bool {
                    auto& phys = physics::PhysicsWorld::instance();
                    return phys.ready() && phys.isBodyActive(bodyId);
                });
                b.set_function("dynamic",       [bodyId]() -> bool {
                    auto& phys = physics::PhysicsWorld::instance();
                    return phys.ready()
                        && phys.getBodyMotionType(bodyId) == physics::MotionType::Dynamic;
                });
                b.set_function("keyframed",     [bodyId]() -> bool {
                    auto& phys = physics::PhysicsWorld::instance();
                    return phys.ready()
                        && phys.getBodyMotionType(bodyId) == physics::MotionType::Kinematic;
                });
                b.set_function("fixed",         [bodyId]() -> bool {
                    auto& phys = physics::PhysicsWorld::instance();
                    return phys.ready()
                        && phys.getBodyMotionType(bodyId) == physics::MotionType::Static;
                });
                b.set_function("animated_velocity", [up = &u, bodyId]() -> core::math::Vector3 {
                    auto& phys = physics::PhysicsWorld::instance();
                    if (!phys.ready()) return {};
                    if (GameObject::isLive(up)) {
                        if (const auto* rec = up->bodyById(bodyId)) {
                            if (!rec->keyframed && phys.isBodyActive(bodyId))
                                return phys.getBodyLinearVelocity(bodyId);
                            world::AnimationBodyVelocity v;
                            if (rec->animMotion.computeVelocity(v)) return v.linear;
                        }
                    }
                    return {};
                });
                b.set_function("animated_angular_velocity", [up = &u, bodyId]() -> core::math::Vector3 {
                    auto& phys = physics::PhysicsWorld::instance();
                    if (!phys.ready()) return {};
                    if (GameObject::isLive(up)) {
                        if (const auto* rec = up->bodyById(bodyId)) {
                            if (!rec->keyframed && phys.isBodyActive(bodyId))
                                return phys.getBodyAngularVelocity(bodyId);
                            world::AnimationBodyVelocity v;
                            if (rec->animMotion.computeVelocity(v)) return v.angular;
                        }
                    }
                    return {};
                });
                b.set_function("alive",         []() { return true; });
                b.set_function("unit",          [up = &u]() { return luaUnit(up); });
                // root_object(): ExplosionManager anchors a projected decal in this object's
                // local space. A keyframed body's attach node is the closest port analogue to
                // Diesel's body root; bodies without one belong to the GameObject root itself.
                b.set_function("root_object", [up = &u, bodyId]() -> SceneNode* {
                    if (!GameObject::isLive(up)) return nullptr;
                    const auto* rec = up->bodyById(bodyId);
                    if (rec && rec->attachNodeHash) {
                        if (SceneNode* node = up->getObject(core::Idstring(rec->attachNodeHash)))
                            return node;
                    }
                    return up;
                });
                // Ray types decide WHICH queries a body answers: a wall may stop a bullet while an
                // ai_vision blocker only cuts line of sight. Read from <body ray_type=..
                // remove_ray_type=..>. PlayerStandard:_can_stand also asks collides_with_mover
                // directly, which used to throw and abort the whole movement update.
                b.set_function("has_ray_type", [up = &u, bodyId](sol::object, sol::object t) -> bool {
                    const auto* rec = up->bodyById(bodyId);
                    if (!rec) return false;
                    const uint64_t h = t.is<core::Idstring>() ? t.as<core::Idstring>().raw_hash()
                                     : t.is<std::string>()
                                           ? core::math::Hash64::hashString(t.as<std::string>(), 0)
                                           : 0ull;
                    if (!h) return false;
                    // Not named either way: Diesel's only base default ray type is "body" — every
                    // other type (bullet, ai_vision, vis_graph, camera, sound, walk, bulletproof,
                    // equipment_placement, editor...) has to be explicitly add_ray_type'd by a
                    // template. physics_settings.physics_settings confirms this: "body" is never
                    // add_ray_type'd anywhere, only ever removed (editor, camera, water, fence,
                    // graph_blocker, lock_only, foliage, mover_blocker) — so it must be on by
                    // default. Defaulting everything ELSE to true as well made mover_blocker (an
                    // invisible wall: collides_with_mover=true, remove_ray_type="body camera walk
                    // bullet") answer true for "ai_vision"/"bulletproof" too, since it never
                    // declares either — so RaycastWeaponBase.collect_hits (raycastweaponbase.lua:786)
                    // stopped every bullet on it despite "bullet" being explicitly removed. The
                    // ray-type set itself lives in the DieselPhysicsMetadata sidecar, whose
                    // answersRayType implements this same rule.
                    return diesel::physicsMetadata().answersRayType(*up, bodyId, h);
                });
                // center_of_mass(): GameplayCentralManager:physics_push measures impact distances
                // against it on every bullet hit. We have no inertia tensor, so the body's origin
                // is the honest approximation — and infinitely better than throwing mid-shot.
                b.set_function("center_of_mass", [bodyId](sol::variadic_args) -> core::math::Vector3 {
                    core::math::Vector3 p; core::math::Quaternion q;
                    physics::PhysicsWorld::instance().getBodyTransform(bodyId, p, q);
                    return p;
                });
                b.set_function("collides_with_mover", [up = &u, bodyId](sol::variadic_args) -> bool {
                    return diesel::physicsMetadata().collidesWithMover(*up, bodyId);
                });
                b.set_function("add_ray_type",    [](sol::variadic_args) {});
                b.set_function("set_ray_type",    [](sol::variadic_args) {});
                b.set_function("remove_ray_type", [](sol::variadic_args) {});
                // activate_tag/deactivate_tag: named triggers a ragdoll body fires when Jolt wakes
                // it up / puts it to sleep, read back by CopActionHurt:_start_ragdoll to register
                // this body's wake/sleep tag in self._root_act_tags. Diesel defaults both to the
                // empty Idstring; a missing method (not just a missing tag) crashed the ragdoll
                // path outright — "attempt to call method 'activate_tag' (a nil value)" — so every
                // hit cop that should have gone limp threw instead. State kept on the handle table
                // itself so it's consistent across the s_bodyHandles cache.
                b["_activate_tag"] = core::Idstring(std::string());
                b["_deactivate_tag"] = core::Idstring(std::string());
                b.set_function("activate_tag", [](sol::table self) -> core::Idstring {
                    return self["_activate_tag"];
                });
                b.set_function("set_activate_tag", [bodyId, unit = &u](sol::table self, sol::object tag) {
                    setBodyActivityTag(self, "_activate_tag", tag, bodyId, unit);
                });
                b.set_function("deactivate_tag", [](sol::table self) -> core::Idstring {
                    return self["_deactivate_tag"];
                });
                b.set_function("set_deactivate_tag", [bodyId, unit = &u](sol::table self, sol::object tag) {
                    setBodyActivityTag(self, "_deactivate_tag", tag, bodyId, unit);
                });
                s_bodyHandles[cacheKey] = b;
                return b;
            };
            unitType["body"] = [](GameObject& u, sol::this_state ts, sol::variadic_args va) -> sol::object {
                return s_unitBodyLookup(u, ts, va);
            };
            // Paired with the numeric body() path above — do not restore one without the other.
            // While this answered 0, every `for i = 1, unit:num_bodies()` loop in
            // coresequencemanager (4114, 6063, 6473) had an empty range, so all body-driven
            // sequence elements silently did nothing.
            unitType["num_bodies"] = [](GameObject& u) { return static_cast<int>(u.physicsBodies().size()); };
            unitType["find_bodies"] = [](GameObject&, sol::this_state ts, sol::variadic_args va) -> sol::table {
                return findBodiesTable(ts, va);
            };
            // anim_play(ids_name[, speed]) / anim_play_loop(ids_name, ...): the unit's own
            // <animations> groups (weapon bolt recoil, doors, lights) resolve first; the global
            // .animation_subset map is the fallback. Returns clip duration.
            unitType["anim_play"] = [](GameObject& u, sol::variadic_args va) -> float {
                return va.size() ? playUnitAnim(u, va[0], false) : 0.f;
            };
            unitType["anim_play_loop"] = [](GameObject& u, sol::variadic_args va) -> float {
                return va.size() ? playUnitAnim(u, va[0], true) : 0.f;
            };
            // anim_play_to(ids_name, length, speed): play at `speed` and STOP AT `length`, holding
            // that pose. Diesel keeps the mark in the animation player rather than discarding it,
            // together with a play-once mode. We used to drop it and run the whole
            // clip, which is invisible for a one-way clip but wrong for a two-way one: a door's
            // anim_open_close opens AND closes in a single clip, so a level placing a door in its
            // open state got it swung shut again — the "door should be open at spawn" bug.
            unitType["anim_play_to"] = [](GameObject& u, sol::variadic_args va) -> float {
                if (!va.size()) return 0.f;
                float endTime = -1.f, speed = 1.f;
                if (va.size() >= 2 && va[1].get_type() == sol::type::number)
                    endTime = static_cast<float>(va[1].as<double>());
                if (va.size() >= 3 && va[2].get_type() == sol::type::number)
                    speed = static_cast<float>(va[2].as<double>());
                if (const uint64_t nh = animNameHash(va[0]); nh && u.hasAnimGroup(nh))
                    return u.playAnimGroup(nh, false, speed, u.animGroupTime(nh), endTime);
                return playUnitAnim(u, va[0], false, speed);
            };
            // anim_set_time(ids_name, time): seek/pose a group anim at `time` (weapon reload
            // start offsets). Falls back to a plain play for subset clips (no seek API there).
            unitType["anim_set_time"] = [](GameObject& u, sol::variadic_args va) -> float {
                if (!va.size()) return 0.f;
                if (const uint64_t nh = animNameHash(va[0]); nh && u.hasAnimGroup(nh)) {
                    float t = 0.f;
                    if (va.size() >= 2 && va[1].is<double>()) t = static_cast<float>(va[1].as<double>());
                    u.setAnimGroupTime(nh, t);
                    return u.animGroupLength(nh);
                }
                return playUnitAnim(u, va[0], false);
            };
            // anim_stop(ids_name): stop the NAMED group anim if the unit has one (RaycastWeaponBase
            // stops 'recoil' before replaying it); with no group by that name, stop the unit's
            // whole state machine (the old no-arg behaviour some callers rely on).
            unitType["anim_stop"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size())
                    if (const uint64_t nh = animNameHash(va[0]); nh && u.hasAnimGroup(nh)) {
                        u.stopAnimGroup(nh);
                        return;
                    }
                u.animStateMachine().stop();
            };
            unitType["anim_length"] = [](GameObject& u, sol::variadic_args va) -> float {
                if (!va.size()) return 0.f;
                if (const uint64_t nh = animNameHash(va[0]); nh && u.hasAnimGroup(nh))
                    return u.animGroupLength(nh);
                const uint64_t p = resolveAnimPathHash(u, va[0]);
                if (!p) return 0.f;
                auto clip = render::AnimationStateMachine::loadClip(p);
                return clip ? clip->duration : 0.f;
            };
            // anim_is_playing([ids_name]): honour the NAME. The old form ignored its argument and
            // answered u.hasAnimation() — "is anything animating" — which is true for as long as
            // the unit animates anything at all, so a caller polling one clip's end never saw it
            // finish. That is what kept WaitingForPlayersCamera alive for the whole heist.
            unitType["anim_is_playing"] = [](GameObject& u, sol::variadic_args va) -> bool {
                if (!va.size()) return u.hasAnimation();
                const uint64_t nh = animNameHash(va[0]);
                if (!nh) return u.hasAnimation();
                // A unit-local <animations> group answers from the active-group list; anything else
                // was routed to the state machine by anim_play as a named clip, so ask whether THAT
                // clip is still playing. The old `animStateMachine().active()` was the name-blind
                // "is anything animating" answer — permanently true for a unit looping any idle,
                // which kept WaitingForPlayersCamera holding its viewport and hid the level via the
                // portal manager. Match the engine: key by name, go false when the clip ends.
                if (u.hasAnimGroup(nh)) return u.isAnimGroupPlaying(nh);
                const uint64_t pathHash = resolveAnimPathHash(u, va[0]);
                return pathHash && u.animStateMachine().isClipPlaying(pathHash);
            };
            // anim_time(ids_name): playhead of that clip. Was a constant 0 that ignored the name —
            // the same defect as the old anim_is_playing. CoreSequenceManager does
            // `end_time = dest_unit:anim_time(name) + duration`, so a frozen 0 made every animation
            // sequence element time its duration from the clip's start rather than its current
            // position, ending early whenever the clip was already part-way through.
            unitType["anim_time"] = [](GameObject& u, sol::variadic_args va) -> float {
                if (!va.size()) return 0.f;
                const uint64_t nh = animNameHash(va[0]);
                return nh && u.hasAnimGroup(nh) ? u.animGroupTime(nh) : 0.f;
            };
            // play_redirect(redirect): the state machine resolves the redirect (redirect → state →
            // first <anim>) and crossfades to that clip; it falls back to a direct subset/anim name.
            // Returns the entered state's name as an Idstring, matching Diesel (a failed redirect
            // yields the EMPTY Idstring, not nil - which is why the `if not redir_res` guards in
            // huskplayermovement are dead code in the original too).
            // This return value is not decorative: every caller feeds it straight back in as the
            // first argument of set_parameter/set_speed. While we returned the integer 0 here, that
            // 0 was what set_parameter picked up as the parameter VALUE, so every menu pose was set
            // to weight 0 and the mixloop menu state fell back to its first <anim> — one idle clip
            // for every pose. Keep this a non-number.
            unitType["play_redirect"] = [](GameObject& u, sol::variadic_args va) -> core::Idstring {
                if (!va.size()) return core::Idstring(std::string());
                uint64_t redirectHash = 0;
                if (va[0].is<core::Idstring>()) redirectHash = va[0].as<core::Idstring>().raw_hash();
                else if (va[0].is<std::string>())
                    redirectHash = core::math::Hash64::hashString(va[0].as<std::string>(), 0);
                // Native play_redirect/play_state parse arg2 as float seconds (nil/non-number -> 0).
                float atTime = 0.f;
                if (va.size() >= 2 && va[1].get_type() == sol::type::number)
                    atTime = va[1].as<float>();
                const uint64_t entered = u.animStateMachine().playRedirect(redirectHash, atTime);
                return entered ? core::Idstring(entered) : core::Idstring(std::string());
            };
            // play_state(name [, at_time]): enter the named anim STATE directly. Reached from
            // CopMovement:play_state / PlayerMovement:play_state / CivilianBase:post_init
            // (civilianbase.lua:21 -> "civilian/spawn/loop"). Diesel returns the entered state's
            // name as an Idstring, Idstring("") on failure -- the Lua wrappers all guard on
            // `result ~= Idstring("")`. The second arg `at_time` is absolute seconds into the
            // target state/clip; native State::start converts it to a wrapped normalized phase.
            unitType["play_state"] = [](GameObject& u, sol::variadic_args va) -> core::Idstring {
                if (!va.size()) return core::Idstring(std::string());
                uint64_t nameHash = 0;
                if (va[0].is<core::Idstring>())     nameHash = va[0].as<core::Idstring>().raw_hash();
                else if (va[0].is<std::string>())   nameHash = core::math::Hash64::hashString(va[0].as<std::string>(), 0);
                float atTime = 0.f;
                if (va.size() >= 2 && va[1].get_type() == sol::type::number)
                    atTime = va[1].as<float>();
                const uint64_t entered = u.animStateMachine().playState(nameHash, atTime);
                return entered ? core::Idstring(entered) : core::Idstring(std::string());
            };
            unitType["set_extension_update_enabled"] = [](GameObject& u, sol::variadic_args va) { setExtUpdate(u, va); };
            unitType["mover"] = [](GameObject& u) -> DieselCharacterMover* {
                auto it = s_movers.find(&u);
                return it != s_movers.end() ? it->second.get() : nullptr;
            };
            // find_warp_position(max_iter, step_dt, max_speed, step_bias, target)
            //   -> found, best_position (no values when the unit has no active mover)
            unitType["find_warp_position"] = [](GameObject& u, sol::this_state ts,
                                                sol::variadic_args va) -> sol::variadic_results {
                const auto it = s_movers.find(&u);
                if (it == s_movers.end() || !it->second) return {};
                if (va.size() < 5 || va[0].get_type() != sol::type::number ||
                    va[1].get_type() != sol::type::number ||
                    va[2].get_type() != sol::type::number ||
                    va[3].get_type() != sol::type::number ||
                    !va[4].is<core::math::Vector3>())
                    return {};
                const int maxIter = va[0].as<int>();
                const float stepDt = va[1].as<float>();
                const float maxSpeed = va[2].as<float>();
                const float stepBias = va[3].as<float>();
                const core::math::Vector3 target = va[4].as<core::math::Vector3>();
                const float zOffset = [&]() {
                    if (const auto ov = s_moverOffsets.find(&u); ov != s_moverOffsets.end())
                        return ov->second;
                    return it->second->height() * 0.5f;
                }();
                const auto prediction = it->second->findWarpPosition(
                    maxIter, stepDt, maxSpeed, stepBias, target, zOffset);
                sol::variadic_results out;
                out.push_back(sol::make_object(ts, prediction.found));
                out.push_back(sol::make_object(ts, prediction.position));
                return out;
            };
            // find_warp_jump_position(max_iter, step_dt, max_speed, jump_velocity, target)
            //   -> found, best_position (no values when the unit has no active mover)
            unitType["find_warp_jump_position"] = [](GameObject& u, sol::this_state ts,
                                                     sol::variadic_args va) -> sol::variadic_results {
                const auto it = s_movers.find(&u);
                if (it == s_movers.end() || !it->second) return {};
                if (va.size() < 5 || va[0].get_type() != sol::type::number ||
                    va[1].get_type() != sol::type::number ||
                    va[2].get_type() != sol::type::number ||
                    !va[3].is<core::math::Vector3>() ||
                    !va[4].is<core::math::Vector3>())
                    return {};
                const int maxIter = va[0].as<int>();
                const float stepDt = va[1].as<float>();
                const float maxSpeed = va[2].as<float>();
                const core::math::Vector3 jumpVelocity = va[3].as<core::math::Vector3>();
                const core::math::Vector3 target = va[4].as<core::math::Vector3>();
                const float zOffset = [&]() {
                    if (const auto ov = s_moverOffsets.find(&u); ov != s_moverOffsets.end())
                        return ov->second;
                    return it->second->height() * 0.5f;
                }();
                const auto prediction = it->second->findWarpJumpPosition(
                    maxIter, stepDt, maxSpeed, jumpVelocity, target, zOffset);
                sol::variadic_results out;
                out.push_back(sol::make_object(ts, prediction.found));
                out.push_back(sol::make_object(ts, prediction.position));
                return out;
            };
            unitType["set_body_collision_callback"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() >= 1 && va[0].is<sol::protected_function>())
                    s_bodyCollisionCallbacks[&u] = va[0].as<sol::protected_function>();
                else
                    s_bodyCollisionCallbacks.erase(&u);
            };
            unitType["set_mover_collision_callback"] = [](GameObject& u, sol::variadic_args va) {
                if (va.size() >= 1 && va[0].is<sol::protected_function>())
                    s_moverCollisionCallbacks[&u] = va[0].as<sol::protected_function>();
                else
                    s_moverCollisionCallbacks.erase(&u);
            };
            unitType["set_destructible_collision_callback"] = [](GameObject&, sol::variadic_args) {};
            unitType["set_animatable_enabled"] = [](GameObject&, sol::variadic_args) {};
            unitType["digital_gui"] = [](GameObject&, sol::this_state ts, sol::variadic_args) -> sol::object { return makeNullObject(ts); };
            unitType["digital_gui_upper"] = [](GameObject&, sol::this_state ts, sol::variadic_args) -> sol::object { return makeNullObject(ts); };
            // type: returns the unit type name ("unit", "player", etc.).  Scripts compare
            // this to select behaviour (e.g. unit:type() == "player").
            unitType["type"] = [](GameObject& u) -> std::string { return u.typeName(); };
            // activate / deactivate / active: Diesel unit activation flag.
            // Deactivated units are skipped by update and rendering.
            unitType["activate"] = [](GameObject& u) { u.activate(); };
            unitType["deactivate"] = [](GameObject& u) { u.deactivate(); };
            unitType["active"] = [](GameObject& u) { return u.active(); };
            // slot: returns the unit's slot mask (-1 = no slot).
            unitType["slot"] = [](GameObject& u) {
                return world::objectMembership().categoryOf(&u);
            };
            // in_slot(mask_or_slot): true if the unit's slot index has its bit set. Takes either a
            // SlotMask or a bare slot index, the same as everything else consuming slots.
            unitType["in_slot"] = [](GameObject& u, sol::variadic_args va) -> bool {
                if (va.size() > 0)
                    return world::objectMembership().matches(&u, resolveSlotMask(va[0]));
                return false;
            };
            unitType["anim_state_machine"] = [](GameObject& u, sol::this_state ts) {
                sol::state_view l(ts);
                sol::table sm = l.create_table();
                // The menu drives the character pose via set_parameter(<blend>, "<pose>", <weight>) — the
                // pose is the STRING arg ("husk_rifle1" etc.). Forward each string pose to the unit's
                // state machine, which maps it through the blend weights and crossfades to it.
                GameObject* up = &u;
                // Parameter API (spec S9.1). The machine owns the semantics; this layer
                // only decodes the varargs. Classify on get_type() rather than is<std::string>():
                // Lua coerces numbers to strings, so that check would read a trailing value as a name.
                const auto idOf = [](const sol::object& a) -> uint64_t {
                    if (a.is<core::Idstring>()) return a.as<core::Idstring>().raw_hash();
                    if (a.get_type() == sol::type::string)
                        return core::math::Hash64::hashString(a.as<std::string>(), 0);
                    return 0;
                };
                // (name, value) pairs of `va` over [from, to): a pair needs a string name followed by a
                // number; anything else is skipped.
                using ParamPair = std::pair<std::string, float>;
                const auto pairsOf = [](const sol::variadic_args& va, size_t from, size_t to) {
                    std::vector<ParamPair> out;
                    for (size_t i = from; i + 1 < to; i += 2) {
                        const sol::object n = va[i], v = va[i + 1];
                        if (n.get_type() == sol::type::string && v.get_type() == sol::type::number)
                            out.emplace_back(n.as<std::string>(), v.as<float>());
                    }
                    return out;
                };
                // set_parameter(state, name1, v1 [, name2, v2 ...]). Menu poses (husk_rifle1 etc.) arrive
                // through this same call but are not driven by a state when none is playing — there the
                // parameter IS the pose, so keep crossfading to it. Inside a state the state machine owns
                // clip choice; overriding it here would fight the weighted selection.
                sm["set_parameter"] = [up, idOf, pairsOf](sol::table, sol::variadic_args va) {
                    if (va.size() < 1) return;
                    auto& asm_ = up->animStateMachine();
                    const uint64_t state = idOf(va[0]);
                    for (const auto& [name, value] : pairsOf(va, 1, va.size())) {
                        asm_.setSegmentParameter(state, core::math::Hash64::hashString(name, 0), value);
                        if (value != 0.f && !asm_.inState())
                            asm_.setParameter(name, core::math::Hash64::hashString(name, 0));
                    }
                };
                // set_parameter_soft(state, name1, v1, ..., blend) or (state, blend, name1, v1, ...):
                // a string after the state means blend is LAST. One-shot lerp, no time; no "t" handling.
                sm["set_parameter_soft"] = [up, idOf, pairsOf](sol::table, sol::variadic_args va) {
                    if (va.size() < 3) return;
                    const bool blendLast = va[1].get_type() == sol::type::string;
                    const sol::object bo = va[blendLast ? va.size() - 1 : 1];
                    if (bo.get_type() != sol::type::number) return;
                    const float blend = bo.as<float>();
                    auto& asm_ = up->animStateMachine();
                    const uint64_t state = idOf(va[0]);
                    const auto pairs = blendLast ? pairsOf(va, 1, va.size() - 1) : pairsOf(va, 2, va.size());
                    for (const auto& [name, value] : pairs)
                        asm_.setSegmentParameterSoft(state, core::math::Hash64::hashString(name, 0), value, blend);
                };
                // segment_state(segment) -> the STATE currently active in that segment, as an
                // Idstring (nil if none) — Diesel's real contract, now backed by the actual
                // per-segment tracking (see AnimationStateMachine::segmentState). Was a permanent
                // nil stub before segments existed; huskplayermovement.lua feeds the result straight
                // into a follow-up set_parameter(state, name, value) call and logs it on a failed
                // redirect.
                sm["segment_state"] = [up](sol::table, sol::this_state ts, sol::variadic_args va) -> sol::object {
                    uint64_t segHash = 0;
                    if (va.size() > 0 && va[0].is<core::Idstring>()) segHash = va[0].as<core::Idstring>().raw_hash();
                    else if (va.size() > 0 && va[0].is<std::string>())
                        segHash = core::math::Hash64::hashString(va[0].as<std::string>(), 0);
                    else return sol::nil;
                    const uint64_t state = up->animStateMachine().segmentState(segHash);
                    if (!state) return sol::nil;
                    return sol::make_object(sol::state_view(ts), core::Idstring(state));
                };
                // set_callback_object(self): copmovement.lua:437. The method has one call site in the
                // cop/ally/player corpus, and no caller reads a return value or otherwise depends on
                // this method firing anything. Meanwhile this port already has a
                // SEPARATE, real, working mechanism that drives the actual shipped need:
                // instantiateUnitExtensions' setKeyEventHandler (registered above) implements Diesel's
                // real <key> state-enter/exit/trigger dispatch to
                // unit:<class_name>():<callback>(...), which is what fires all 24 CopMovement:anim_clbk_*
                // methods copmovement.lua actually defines. Given no confirmed native behavior to port
                // and an already-working substitute serving every real caller, staying a no-op here is
                // the correct, examined conclusion — not an unexamined gap.
                sm["set_callback_object"] = [](sol::table, sol::variadic_args) {};
                // Global anim blend params (stance/gender/suppression etc.) — CopMovement drives these.
                // set_global(name, value): the machine-wide blend weights a state's <anim weight=..>
                // entries select on — they are the `<global name=.. value="0"/>` declarations at the
                // top of the .animation_state_machine. PlayerStandard:set_animation_weapon_hold pushes
                // the equipped weapon through here, so with this stubbed out every weighted state fell
                // back to its first <anim> and every weapon was held like the first one listed (an M4).
                // Also carries mask_equip, steelsight_weight, projectile_* and the melee globals.
                // Fed into the same value map as set_parameter — that map is what selectMixClips reads.
                // set_global(name, value) — no segment, but classify the same way as set_parameter:
                // is<std::string>() also accepts a number (Lua coerces), which would read the value
                // as the name.
                sm["set_global"] = [up, pairsOf](sol::table, sol::variadic_args va) {
                    // set_global(name1, v1, ...): overwrites EXISTING machine globals only (the
                    // <global> declarations at the top of the .animation_state_machine); an
                    // undeclared name is ignored. PlayerStandard:set_animation_weapon_hold pushes the
                    // equipped weapon through here; also mask_equip, steelsight_weight, melee globals.
                    for (const auto& [name, value] : pairsOf(va, 0, va.size()))
                        up->animStateMachine().setGlobal(name, value);
                };
                // set_global_soft(name1, v1, ..., blend) or (blend, name1, v1, ...).
                sm["set_global_soft"] = [up, pairsOf](sol::table, sol::variadic_args va) {
                    if (va.size() < 3) return;
                    const bool blendLast = va[0].get_type() == sol::type::string;
                    const sol::object bo = va[blendLast ? va.size() - 1 : 0];
                    if (bo.get_type() != sol::type::number) return;
                    const float blend = bo.as<float>();
                    const auto pairs = blendLast ? pairsOf(va, 0, va.size() - 1) : pairsOf(va, 1, va.size());
                    for (const auto& [name, value] : pairs)
                        up->animStateMachine().setGlobalSoft(name, value, blend);
                };
                // get_global(name): CopActionHurt:init decides the hurt variant from
                // `machine:get_global("female")`. 0 on a miss.
                sm["get_global"] = [up](sol::table, sol::variadic_args va) -> float {
                    if (!va.size() || va[0].get_type() != sol::type::string) return 0.f;
                    return up->animStateMachine().getGlobal(
                        core::math::Hash64::hashString(va[0].as<std::string>(), 0));
                };
                // play_raw(name [, params]) (spec S12.1): creates a runtime state named
                // after its clip and enters it (CoreCutsceneCast:evaluate, play_raw(anim) with no
                // params). Only the keys `type` ("once"/"loop" -> single clip, anything else ->
                // timeblend), `blend_set` and `t` are read. Returns the state name Idstring, or
                // Idstring("") when the machine is disabled / the enter is refused.
                sm["play_raw"] = [up](sol::table, sol::variadic_args va) -> core::Idstring {
                    uint64_t nameHash = 0;
                    std::string display;
                    if (va.size() > 0 && va[0].is<core::Idstring>()) nameHash = va[0].as<core::Idstring>().raw_hash();
                    else if (va.size() > 0 && va[0].get_type() == sol::type::string) {
                        display = va[0].as<std::string>();
                        nameHash = core::math::Hash64::hashString(display, 0);
                    }
                    render::RawStateParams params;
                    if (va.size() > 1 && va[1].get_type() == sol::type::table) {
                        const sol::table t = va[1].as<sol::table>();
                        const sol::object type = t["type"], blendSet = t["blend_set"], tv = t["t"];
                        if (type.get_type() == sol::type::string) params.type = type.as<std::string>();
                        if (blendSet.get_type() == sol::type::string)
                            params.blendSet = core::math::Hash64::hashString(blendSet.as<std::string>(), 0);
                        if (tv.get_type() == sol::type::number) params.t = tv.as<float>();
                    }
                    const uint64_t entered = up->animStateMachine().playRaw(nameHash, params, display);
                    return entered ? core::Idstring(entered) : core::Idstring(std::string());
                };
                // is_playing(state): the state is the current state of its own segment.
                sm["is_playing"] = [up](sol::table, sol::variadic_args va) -> bool {
                    uint64_t h = 0;
                    if (va.size() > 0 && va[0].is<core::Idstring>()) h = va[0].as<core::Idstring>().raw_hash();
                    else if (va.size() > 0 && va[0].get_type() == sol::type::string)
                        h = core::math::Hash64::hashString(va[0].as<std::string>(), 0);
                    return h && up->animStateMachine().isPlaying(h);
                };
                // config(): the machine definition's description. states() lists a state object per
                // name (duplicates included, as play_raw appends again); state(name) returns one.
                // A state object offers name() and animations() (member clip Idstrings; slot 10).
                sm["config"] = [up](sol::table, sol::this_state ts) -> sol::table {
                    sol::state_view l(ts);
                    auto makeState = [up, l](uint64_t nameHash) mutable {
                        sol::table s = l.create_table();
                        s["name"] = [nameHash](sol::table) { return core::Idstring(nameHash); };
                        s["animations"] = [up, nameHash](sol::table, sol::this_state ts2) {
                            sol::state_view l2(ts2);
                            sol::table out = l2.create_table();
                            size_t i = 1;
                            for (const uint64_t clip : up->animStateMachine().stateAnimations(nameHash))
                                out[i++] = core::Idstring(clip);
                            return out;
                        };
                        return s;
                    };
                    sol::table cfg = l.create_table();
                    cfg["states"] = [up, makeState](sol::table, sol::this_state ts2) mutable {
                        sol::state_view l2(ts2);
                        sol::table out = l2.create_table();
                        size_t i = 1;
                        for (const uint64_t name : up->animStateMachine().stateNames())
                            out[i++] = makeState(name);
                        return out;
                    };
                    cfg["state"] = [up, makeState](sol::table, sol::this_state ts2, sol::variadic_args va) mutable -> sol::object {
                        uint64_t h = 0;
                        if (va.size() > 0 && va[0].is<core::Idstring>()) h = va[0].as<core::Idstring>().raw_hash();
                        else if (va.size() > 0 && va[0].get_type() == sol::type::string)
                            h = core::math::Hash64::hashString(va[0].as<std::string>(), 0);
                        if (!h || !up->animStateMachine().hasState(h)) return sol::nil;
                        return sol::make_object(sol::state_view(ts2), makeState(h));
                    };
                    return cfg;
                };
                // stop_segment(segment): retire only the requested layer. Full-body actions first
                // stop upper_body so its armed pose cannot overwrite the action's hand tracks.
                sm["stop_segment"] = [up](sol::table, sol::variadic_args va) {
                    if (!va.size()) return;
                    uint64_t segment = 0;
                    if (va[0].is<core::Idstring>()) segment = va[0].as<core::Idstring>().raw_hash();
                    else if (va[0].get_type() == sol::type::string)
                        segment = core::math::Hash64::hashString(va[0].as<std::string>(), 0);
                    if (segment) up->animStateMachine().stopSegment(segment);
                };
                // enabled/set_enabled(bool): CopActionHurt:_start_ragdoll calls
                // machine:set_enabled(false) right before switching the unit over to ragdoll physics
                // — Diesel stops evaluating the state machine so it quits fighting the simulated
                // bones. A missing method here threw "attempt to call method 'set_enabled' (a nil
                // value)" right inside force_ragdoll, i.e. every cop that should have gone limp threw
                // instead. Native keeps a persistent flag: disabling pauses evaluation without
                // discarding segment state, while stop() remains the separate destructive API.
                sm["set_enabled"] = [up](sol::table, sol::variadic_args va) {
                    const bool enabled = va.size() == 0 || va[0].get_type() != sol::type::boolean
                                             ? true : va[0].as<bool>();
                    up->animStateMachine().setEnabled(enabled);
                };
                sm["enabled"] = [up](sol::table) { return up->animStateMachine().enabled(); };
                // Shared arg-decode: the first variadic arg as a state/segment name hash, accepting
                // either the Idstring play_redirect/segment_state hand back or a bare string. Every
                // method below (set_speed/get_speed/segment_relative_time/segment_real_time/
                // state_name_to_index) keys off exactly this shape.
                auto firstHash = [](const sol::variadic_args& va) -> uint64_t {
                    if (va.size() == 0) return 0;
                    const sol::object a = va[0];
                    if (a.is<core::Idstring>()) return a.as<core::Idstring>().raw_hash();
                    if (a.is<std::string>()) return core::math::Hash64::hashString(a.as<std::string>(), 0);
                    return 0;
                };
                // set_root_blending(bool): the animator's root_blending byte. Default TRUE: the flagged
                // root group goes through the ordinary crossfade-weighted composite. CopMovement:
                // set_root_blend passes false while a cop walks/dodges/acts, which switches the root
                // group to the DELTA composite (summed, un-normalised deltas); true restores it.
                sm["set_root_blending"] = [up](sol::table, sol::variadic_args va) {
                    const bool enabled = va.size() == 0 ? true : va[0].as<bool>();
                    up->animStateMachine().setRootBlending(enabled);
                };
                // set_speed(state, speed) / get_speed(state): copmovement.lua:1003,2508 and :992 —
                // playback-rate multiplier of the redirect/segment whose CURRENT state is `state` (the
                // Idstring play_redirect/segment_state returned), used for the reload-speed multiplier
                // and an upper-body replay resync. Was a literal no-op / hardcoded 1.f
                // (WorldBinding.cpp, pre-fix) — reload/redirect playback speed was silently dropped.
                // Now backed by a real per-layer speed multiplier on AnimationBlender (Task 5).
                sm["set_speed"] = [up, firstHash](sol::table, sol::variadic_args va) {
                    const uint64_t stateHash = firstHash(va);
                    if (!stateHash || va.size() < 2 || va[1].get_type() != sol::type::number) return;
                    up->animStateMachine().setStateSpeed(stateHash, va[1].as<float>());
                };
                // get_parameter(state, name): the override of the segment currently playing `state`;
                // numeric 0.0 on a miss.
                sm["get_parameter"] = [up, firstHash](sol::table, sol::variadic_args va) -> float {
                    const uint64_t state = firstHash(va);
                    if (va.size() < 2 || !state) return 0.f;
                    const sol::object name = va[1];
                    const uint64_t nameHash = name.is<core::Idstring>() ? name.as<core::Idstring>().raw_hash()
                        : name.is<std::string>() ? core::math::Hash64::hashString(name.as<std::string>(), 0)
                        : 0;
                    return nameHash ? up->animStateMachine().getSegmentParameter(state, nameHash) : 0.f;
                };
                sm["get_speed"] = [up, firstHash](sol::table, sol::variadic_args va) -> float {
                    const uint64_t stateHash = firstHash(va);
                    if (!stateHash) return 1.f;
                    return up->animStateMachine().stateSpeed(stateHash);
                };
                // segment_relative_time(segment): copmovement.lua:988 — normalized [0,1) playhead
                // position within SEGMENT `segment` (e.g. Idstring("upper_body")), read before a
                // redirect so the upper-body replay can resync to the same point. Was hardcoded 0.f, so
                // the resync never actually resynced.
                sm["segment_relative_time"] = [up, firstHash](sol::table, sol::variadic_args va) -> float {
                    const uint64_t segHash = firstHash(va);
                    if (!segHash) return 0.f;
                    // Pure query — segmentRelativeTime is lookup-only, so this never inserts `segHash`
                    // into m_segmentOrder ahead of ensureOwnLoaded's real pre-seed pass.
                    return up->animStateMachine().segmentRelativeTime(segHash);
                };
                // segment_real_time(segment): copactionwalk.lua:1521, copactionidle.lua:202,
                // copactionact.lua:1963, copactionhealed.lua:70 — anim-state save/load reads the
                // SEGMENT's elapsed real seconds (distinct from segment_relative_time's normalized
                // fraction). Did not exist in this table at all before this fix — calling it threw
                // "attempt to call a nil value" in all four real save/load call sites.
                sm["segment_real_time"] = [up, firstHash](sol::table, sol::variadic_args va) -> float {
                    const uint64_t segHash = firstHash(va);
                    if (!segHash) return 0.f;
                    // Pure query — see segment_relative_time's comment above.
                    return up->animStateMachine().segmentRealTime(segHash);
                };
                // set_animation_time_all_segments(fraction): CopActionWalk:update calls this with
                // 0.5 while blending a walk turn back to centre. Diesel seeks every live layer in
                // every segment to `fraction * that_layer.duration`, so base and upper-body playback stay aligned.
                sm["set_animation_time_all_segments"] = [up](sol::table, sol::variadic_args va) {
                    for (const sol::object value : va) {
                        if (value.get_type() == sol::type::number) {
                            up->animStateMachine().setAnimationTimeAllSegments(value.as<float>());
                            return;
                        }
                    }
                };
                // state_name_to_index(name) / index_to_state_name(index): copactionwalk.lua:1520/1521,
                // copactionidle.lua:200/26, copactionact.lua:1967/2052 — anim-state save/load and
                // redirect-index resolution. Neither existed in this table at all before this fix,
                // throwing "attempt to call a nil value" in real cop/ally save/load code paths. Backed
                // by a sorted-Idstring-hash index AnimationStateMachine builds once from its own state
                // registry - ONE shared sorted array per machine that state_name_to_index
                // binary-searches and index_to_state_name reads directly; a per-instance sorted vector
                // is a faithful analog given this class never shares state registries across units
                // (see AnimationStateMachine's class comment).
                sm["state_name_to_index"] = [up, firstHash](sol::table, sol::variadic_args va) -> int {
                    const uint64_t nameHash = firstHash(va);
                    return nameHash ? up->animStateMachine().stateNameToIndex(nameHash) : -1;
                };
                sm["index_to_state_name"] = [up](sol::table, sol::this_state ts, sol::variadic_args va) -> sol::object {
                    if (va.size() == 0 || va[0].get_type() != sol::type::number) return sol::nil;
                    const uint64_t nameHash = up->animStateMachine().indexToStateName(va[0].as<int>());
                    if (!nameHash) return sol::nil;
                    return sol::make_object(sol::state_view(ts), core::Idstring(nameHash));
                };
                // Animator modifiers (spec S10/S11). machine:force_modifier /
                // allow_modifier / forbid_modifier set the record mode (active = forced, or allowed
                // with a positive reference count), set_modifier_blend is a one-shot fade time and
                // get_modifier returns the persistent modifier object: set_target_x|y|z(dir),
                // set_target_rotation(rot) and blend() (current fade weight) act on the machine's
                // instance, so targets persist until the next setter. All of it is real state that
                // GameObject::updateAnimation's modifier pass solves; there is no synthetic target.
                sm["force_modifier"]  = [up, firstHash](sol::table, sol::variadic_args va) {
                    if (const uint64_t h = firstHash(va)) up->animStateMachine().forceModifier(h);
                };
                sm["allow_modifier"]  = [up, firstHash](sol::table, sol::variadic_args va) {
                    if (const uint64_t h = firstHash(va)) up->animStateMachine().allowModifier(h);
                };
                sm["forbid_modifier"] = [up, firstHash](sol::table, sol::variadic_args va) {
                    if (const uint64_t h = firstHash(va)) up->animStateMachine().forbidModifier(h);
                };
                sm["set_modifier_blend"] = [up, firstHash](sol::table, sol::variadic_args va) {
                    const uint64_t h = firstHash(va);
                    if (!h || va.size() < 2 || va[1].get_type() != sol::type::number) return;
                    up->animStateMachine().setModifierBlend(h, va[1].as<float>());
                };
                sm["get_modifier"] = [up, firstHash](sol::table, sol::this_state ts, sol::variadic_args va) -> sol::object {
                    sol::state_view l(ts);
                    const uint64_t h = firstHash(va);
                    // Never nil: a name the rig does not define still yields an inert object whose
                    // blend() is 0 (CopActionHurt:init and CopActionShoot call it unconditionally).
                    std::shared_ptr<render::ModifierInstance> inst = up->animStateMachine().getModifier(h);
                    sol::table mod = l.create_table();
                    const auto setAxis = [inst](int axis) {
                        return [inst, axis](sol::table, sol::object v) {
                            if (v.is<core::math::Vector3>()) inst->setTargetAxis(axis, v.as<core::math::Vector3>());
                        };
                    };
                    const auto setLookAt = [inst](int axis) {
                        return [inst, axis](sol::table, sol::object v) {
                            if (v.is<core::math::Vector3>()) inst->setTargetLookAt(axis, v.as<core::math::Vector3>());
                        };
                    };
                    mod["set_target_x"] = setAxis(0);
                    mod["set_target_y"] = setAxis(1);
                    mod["set_target_z"] = setAxis(2);
                    mod["set_target_x_look_at"] = setLookAt(0);
                    mod["set_target_y_look_at"] = setLookAt(1);
                    mod["set_target_z_look_at"] = setLookAt(2);
                    mod["set_target_rotation"] = [inst](sol::table, sol::object q) {
                        if (q.is<core::math::Quaternion>()) inst->setTargetRotation(q.as<core::math::Quaternion>());
                    };
                    mod["set_target_position"] = [inst](sol::table, sol::object p) {
                        if (p.is<core::math::Vector3>()) inst->setTargetPosition(p.as<core::math::Vector3>());
                    };
                    // blend() is the current fade weight (callers do `if modifier:blend() > 0 then`,
                    // e.g. CopActionShoot:on_attention) and must be a number.
                    mod["blend"] = [inst](sol::table) { return inst->blend(); };
                    // set_object is a no-op for the script rotator/positioner types.
                    mod["set_object"] = [](sol::table, sol::variadic_args) {};
                    return mod;
                };
                return sm;
            };
            unitType["set_extension"] = [](GameObject& u, const std::string& name, sol::object ext, sol::this_state ts) {
                auto it = s_unit_extensions.find(&u);
                if (it == s_unit_extensions.end()) {
                    s_unit_extensions[&u] = sol::state_view(ts).create_table();
                }
                s_unit_extensions[&u][name] = ext;
            };
            unitType["base"] = [](GameObject& u) -> sol::object { return getExtension(u, "base"); };
            unitType["movement"] = [](GameObject& u) -> sol::object { return getExtension(u, "movement"); };
            unitType["camera"] = [](GameObject& u) -> sol::object { return getExtension(u, "camera"); };
            // Generic extension accessor, same as base/movement/camera: returns the "damage"
            // extension instance declared in the .unit (UnitDamage), or nil when the unit has none.
            // No synthesized stub — Diesel's generic unit:<name>() dispatch does exactly this, and
            // callers branch on `if unit:damage() then`.
            unitType["damage"] = [](GameObject& u) -> sol::object { return getExtension(u, "damage"); };
            unitType["character_damage"] = [](GameObject& u) -> sol::object { return getExtension(u, "character_damage"); };
            unitType["sound"] = [](GameObject& u) -> sol::object { return getExtension(u, "sound"); };
            unitType["contour"] = [](GameObject& u) -> sol::object { return getExtension(u, "contour"); };
            unitType["interaction"] = [](GameObject& u) -> sol::object { return getExtension(u, "interaction"); };
            unitType["network"] = [](GameObject& u) -> sol::object { return getExtension(u, "network"); };
            unitType["inventory"] = [](GameObject& u) -> sol::object { return getExtension(u, "inventory"); };
            unitType["armor_skin"] = [](GameObject& u) -> sol::object { return getExtension(u, "armor_skin"); };
            unitType["animation"] = [](GameObject& u) -> sol::object { return getExtension(u, "animation"); };

        lua.new_usertype<core::manager::UnitManager>(
            "UnitManager",
            sol::no_constructor,
            "set_slot_limited", [](core::manager::UnitManager&, int slot, int limit) {
                diesel::slotManager().setSlotLimited(slot, limit);
            },
            "set_slot_infinite", [](core::manager::UnitManager&, int slot) {
                diesel::slotManager().setSlotInfinite(slot);
            },
            "set_slot_dual_limited", [](core::manager::UnitManager&, int slot, int partnerSlot,
                                        int limit) {
                diesel::slotManager().setSlotDualLimited(slot, partnerSlot, limit);
            },
            "set_slot_timed", [](core::manager::UnitManager&, int slot, float seconds) {
                diesel::slotManager().setSlotTimed(slot, seconds);
            },
            "set_slot_timed_limited", [](core::manager::UnitManager&, int slot, float seconds,
                                         int limit) {
                diesel::slotManager().setSlotTimedLimited(slot, seconds, limit);
            },
            "get_units", [](core::manager::UnitManager& um, sol::this_state ts) {
                sol::state_view l(ts);
                auto& units = um.getUnits();
                sol::table t = l.create_table((int)units.size(), 0);
                for (size_t i = 0; i < units.size(); i++)
                    t[i + 1] = luaUnit(units[i].get());
                return t;
            }
        );

        lua.new_usertype<render::Camera>(
            "Camera",
            sol::no_constructor,
            "set_near_range", &render::Camera::setNearRange,
            "set_far_range", &render::Camera::setFarRange,
            "set_fov", &render::Camera::setFov,
            "fov", &render::Camera::fov,
            "near_range", &render::Camera::nearRange,
            "far_range", &render::Camera::farRange,
            "position", &render::Camera::position,
            "rotation", &render::Camera::rotation,
            "set_position", &render::Camera::setPosition,
            "set_rotation", &render::Camera::setRotation,
            "set_local_position", &render::Camera::setPosition,
            "set_local_rotation", &render::Camera::setRotation,
            "local_position", &render::Camera::position,
            "local_rotation", &render::Camera::rotation,
            "set_width_multiplier", &render::Camera::setWidthMultiplier,
            "set_hmd_tracking", [](render::Camera&, sol::variadic_args) {},
            "alive", &render::Camera::alive,
            // m_position/m_rotation: the OUT-PARAMETER forms, same contract as SceneNode above —
            // Diesel writes the transform INTO the passed Vector3/Rotation and also returns it.
            // ViewportManager:get_current_camera_position() calls camera:m_position(cached_vec)
            // and DISCARDS the return value, so binding these to the plain getters left every
            // Lua consumer of the camera position reading Vector3(0,0,0) forever (HUD waypoint
            // distance/offscreen logic, EnemyManager visibility, environment effects).
            "m_position", [](render::Camera& c, sol::variadic_args va) -> core::math::Vector3 {
                core::math::Vector3 p = c.position();
                if (va.size() >= 1 && va[0].is<core::math::Vector3>())
                    va[0].as<core::math::Vector3&>() = p;
                return p;
            },
            "m_rotation", [](render::Camera& c, sol::variadic_args va) -> core::math::Quaternion {
                core::math::Quaternion r = c.rotation();
                if (va.size() >= 1 && va[0].is<core::math::Quaternion>())
                    va[0].as<core::math::Quaternion&>() = r;
                return r;
            }
        );

        lua.new_usertype<render::PostProcessorEffect>(
            "PostProcessorEffect",
            sol::no_constructor,
            "set_visibility", &render::PostProcessorEffect::setVisibility
        );

        lua.new_usertype<render::Shaker>(
            "Shaker",
            sol::no_constructor,
            "shaker_effect", [](render::Shaker&, sol::this_state, sol::variadic_args) -> sol::object { return sol::nil; },
            "play", [](render::Shaker& s, sol::variadic_args) { return s.play(); },
            "stop", [](render::Shaker& s, sol::variadic_args) { s.stop(); },
            "is_playing", [](render::Shaker& s, sol::variadic_args va) {
                return va.size() >= 1 && va[0].get_type() == sol::type::number
                    && s.isPlaying(static_cast<uint32_t>(va[0].as<double>()));
            },
            "stop_immediately", [](render::Shaker& s, sol::variadic_args va) {
                if (va.size() >= 1 && va[0].get_type() == sol::type::number)
                    s.stopImmediately(static_cast<uint32_t>(va[0].as<double>()));
            },
            // PlayerCamera:set_shaker_parameter(effect, parameter, value) uses this
            // after a stance change. Effects are intentionally not rendered yet, but
            // accepting the full method shape must not abort player state entry.
            "set_parameter", [](render::Shaker&, sol::variadic_args) {},
            "set_timer", [](render::Shaker&, sol::variadic_args) {}
        );

        lua.new_usertype<DieselCharacterMover>(
            "CharacterMover",
            sol::no_constructor,
            "set_velocity", [](DieselCharacterMover& m, const core::math::Vector3& v) { m.setVelocity(v); },
            "velocity",     [](DieselCharacterMover& m) { return m.velocity(); },
            "set_gravity",  [](DieselCharacterMover& m, const core::math::Vector3& g) { m.setGravity(g); },
            // gravity(): PlayerStandard:_check_action_jump reads mover:gravity().z to tell a jump
            // from a zero-g state. Missing, it threw every frame while airborne and aborted the
            // whole movement update.
            "gravity",      [](DieselCharacterMover& m) { return m.gravity(); },
            "position",     [](DieselCharacterMover& m) { return m.position(); },
            "radius",       [](DieselCharacterMover& m) { return m.radius(); },
            "height",       [](DieselCharacterMover& m) { return m.height(); },
            "set_position", [](DieselCharacterMover& m, const core::math::Vector3& p) {
                m.setPosition(p); m.resetSampling();
            },
            // Diesel's jump takes no arguments and applies no impulse — it only unsticks the mover
            // (see DieselCharacterMover::jump). PlayerStandard supplies the 470 u/s itself via
            // set_velocity(jump_vel_z * UP) on the very next line.
            "jump",         [](DieselCharacterMover& m, sol::variadic_args) { m.jump(); },
            "sampled_velocity", [](DieselCharacterMover& m) { return m.sampledVelocity(); },
            "standing",     [](DieselCharacterMover& m) { return m.standing(); },
            "standing_body", [](DieselCharacterMover& m) { return m.standingBody(); },
            "standing_normal", [](DieselCharacterMover& m) { return m.standingNormal(); },
            "surface_velocity", [](DieselCharacterMover& m) { return m.surfaceVelocity(); },
            "surface_angular_velocity", [](DieselCharacterMover& m) {
                return m.surfaceAngularVelocity();
            },
            "set_damping",  [](DieselCharacterMover& m, sol::variadic_args va) {
                if (va.size() >= 1 && va[0].get_type() == sol::type::number)
                    m.setDamping(va[0].as<float>());
            },
            "damping",      [](DieselCharacterMover& m) { return m.damping(); },
            "set_damp_standing", [](DieselCharacterMover& m, sol::variadic_args va) {
                if (va.size() >= 1 && va[0].get_type() == sol::type::number)
                    m.setDampStanding(va[0].as<float>());
            },
            "damp_standing", [](DieselCharacterMover& m) { return m.dampStanding(); },
            "set_uphill_cost", [](DieselCharacterMover& m, sol::variadic_args va) {
                if (va.size() >= 1 && va[0].get_type() == sol::type::number)
                    m.setUphillCost(va[0].as<float>());
            },
            "uphill_cost", [](DieselCharacterMover& m) { return m.uphillCost(); },
            "set_high_quality", [](DieselCharacterMover& m, sol::variadic_args va) {
                if (va.size() >= 1)
                    m.setHighQuality(va[0].as<bool>());
            },
            "high_quality", [](DieselCharacterMover& m) { return m.highQuality(); },
            "set_stiff", [](DieselCharacterMover& m, sol::variadic_args va) {
                m.setStiff(luaTruthy(va));
            },
            "stiff", [](DieselCharacterMover& m) { return m.stiff(); },
            "set_orientation", [](DieselCharacterMover& m, const core::math::Quaternion& q) {
                m.setOrientation(q);
            },
            "orientation", [](DieselCharacterMover& m) {
                return core::math::Quaternion(m.orientation());
            },
            // Lua truthiness: only nil/false re-enable the penetration check; any truthy value
            // (including 0, strings and tables) disables it.
            "set_disable_penetration_check", [](DieselCharacterMover& m, sol::variadic_args va) {
                m.setDisablePenetrationCheck(luaTruthy(va));
            },
            "disable_penetration_check", [](DieselCharacterMover& m) {
                return m.penetrationCheckDisabled();
            }
        );

        lua.new_usertype<render::CameraController>(
            "CameraController",
            sol::no_constructor,
            "set_both", [](render::CameraController& cc, sol::object camObj, sol::object targetObj) {
                if (camObj.is<render::Camera*>())
                    cc.setCamera(camObj.as<render::Camera*>());
                if (targetObj.is<core::math::Vector3>())
                    cc.setTarget(targetObj.as<core::math::Vector3>());
            },
            "set_camera", [](render::CameraController& cc, sol::object posOrCam) {
                if (posOrCam.is<render::Camera*>())
                    cc.setCamera(posOrCam.as<render::Camera*>());
                else if (posOrCam.is<core::math::Vector3>())
                    cc.setCameraPosition(posOrCam.as<core::math::Vector3>());
            },
            "set_target", [](render::CameraController& cc, sol::object posObj) {
                if (posObj.is<core::math::Vector3>())
                    cc.setTarget(posObj.as<core::math::Vector3>());
            },
            "set_default_up", [](render::CameraController& cc, sol::object upObj) {
                if (upObj.is<core::math::Vector3>())
                    cc.setDefaultUp(upObj.as<core::math::Vector3>());
            },
            "set_timer", [](render::CameraController&, sol::variadic_args) {}
        );

        lua.new_usertype<render::Director>(
            "Director",
            sol::no_constructor,
            "shaker", &render::Director::shaker,
            "make_camera", [](render::Director& d, sol::variadic_args va) {
                auto* cc = d.makeCamera();
                if (va.size() > 0 && va[0].is<render::Camera*>()) {
                    auto* cam = va[0].as<render::Camera*>();
                    cc->setCamera(cam);
                    d.setCamera(cam);
                }
                return cc;
            },
            "set_camera", [](render::Director& d, sol::object c) {
                if (c.is<render::Camera*>()) d.setCamera(c.as<render::Camera*>());
            },
            "position_as", [](render::Director& d, sol::object c) {
                if (c.is<render::Camera*>()) d.positionAs(c.as<render::Camera*>());
            },
            "set_update_callback", [](render::Director& d, sol::variadic_args va) {
                if (va.size() > 0 && va[0].get_type() == sol::type::function) {
                    sol::protected_function fn = va[0].as<sol::protected_function>();
                    d.setUpdateCallback([fn]() {
                        auto result = fn();
                        if (!result.valid()) {
                            sol::error err = result;
                            printf("[Director] update_callback error: %s\n", err.what());
                        }
                    });
                }
            },
            "remove_update_callback", [](render::Director& d, sol::variadic_args) {
                d.removeUpdateCallback();
            },
            "update_callback_set_camera_vectors", [](render::Director& d,
                    core::math::Vector3 pos, core::math::Vector3 forward, core::math::Vector3 up) {
                d.setUpdateCameraVectors(pos, forward, up);
            }
        );

        lua.new_usertype<render::Viewport>(
            "WorldViewport",
            sol::no_constructor,
            "camera", &render::Viewport::camera,
            "set_camera", [](render::Viewport& v, sol::object c) {
                if (c.is<render::Camera*>())
                    v.setCamera(c.as<render::Camera*>());
            },
            "director", &render::Viewport::director,
            "update", &render::Viewport::update,
            "render", &render::Viewport::render,
            "set_LOD_active", &render::Viewport::setLodActive,
            "get_post_processor_effect", [](render::Viewport&, sol::this_state ts, sol::variadic_args) {
                return makePostEffect(sol::state_view(ts));
            },
            "set_post_processor_effect", [](render::Viewport&, sol::this_state ts, sol::variadic_args) {
                return makePostEffect(sol::state_view(ts));
            },
            "get_rect", [](render::Viewport&, sol::this_state ts) {
                sol::state_view l(ts);
                sol::table t = l.create_table();
                t["x"] = 0.f; t["y"] = 0.f; t["w"] = 1.f; t["h"] = 1.f;
                t["pw"] = 1920.f; t["ph"] = 1080.f;
                return t;
            },
            "alive", &render::Viewport::alive,
            "destroy", &render::Viewport::destroy,
            "set_dimensions", [](render::Viewport&, sol::variadic_args) {},
            "set_width_mul_enabled", [](render::Viewport&) {}
        );

        // SlotMask is opaque to Lua in Diesel too — it is built by World:make_slot_mask and only
        // ever handed back to engine calls, so it needs no operators. tostring() is ours, for logs.
        lua.new_usertype<SlotMask>(
            "SlotMask",
            sol::no_constructor,
            sol::meta_function::to_string, [](const SlotMask& m) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "SlotMask(0x%llx)",
                              static_cast<unsigned long long>(m.bits));
                return std::string(buf);
            },
            // Masks are NUMBERS in Diesel and Lua does set arithmetic on them:
            //   self._masks.persons_no_players = self._masks.persons - self._masks.players
            // Modelling a mask as userdata (so a mask is distinguishable from a slot index) means
            // those operators have to exist, otherwise SlotManager:init throws on the very first
            // subtraction and takes the whole startup with it — no cutscene, camera, portal or
            // viewport. Subtraction clears the right-hand bits; addition ORs them.
            sol::meta_function::subtraction, [](const SlotMask& a, const sol::object& b) {
                return SlotMask{a.bits & ~resolveSlotMask(b)};
            },
            sol::meta_function::addition, [](const SlotMask& a, const sol::object& b) {
                return SlotMask{a.bits | resolveSlotMask(b)};
            },
            sol::meta_function::equal_to, [](const SlotMask& a, const SlotMask& b) {
                return a.bits == b.bits;
            }
        );

        lua.new_usertype<core::Scene>(
            "World",
            sol::no_constructor,
            "effect_manager", &core::Scene::effectManager,
            "unit_manager", &core::Scene::unitManager,
            "set_raycast_bounds", &core::Scene::setRaycastBounds,
            // raycast(...) / raycast_all(...): Diesel's named-argument collision queries
            //   World:raycast("ray", from, to, "slot_mask", m, "ignore_unit", u)
            // raycast returns the closest hit (or nil); raycast_all returns every hit near-to-far
            // as a list. Bullets go through raycast_all (RaycastWeaponBase.collect_hits), which
            // reads hit.unit / hit.body / hit.position on each entry, so a hit we cannot attribute
            // to a unit is dropped rather than handed over with a nil .unit for the damage code to
            // choke on. An empty list is a legitimate answer: "the bullet hit nothing".
            "raycast", [](core::Scene&, sol::this_state ts, sol::variadic_args va) -> sol::object {
                const RayQuery q = parseRayQuery(va);
                // "report": returns a plain boolean, not the hit table. Every current caller only
                // tests truthiness,
                // so this changes nothing observable for them, but matches the real return type.
                if (!q.valid) return q.report ? sol::make_object(ts, false) : sol::object(sol::lua_nil);
                const auto hits = runRayQuery(q);
                if (q.report) {
                    for (const auto& h : hits)
                        if (world::RayCastService::filterHit(h, q)) return sol::make_object(ts, true);
                    return sol::make_object(ts, false);
                }
                for (const auto& h : hits) {
                    if (sol::object e = makeRayHit(ts, h, q); e.valid()) {
                        // PlayerStandard:_can_stand() is an UPWARD swept sphere (radius ~29-30,
                        // about 110 long). It answers "can I stand up" and returns false when it
                        // HITS — so a false hit forces a crouch, and PlayerStandard:enter re-checks
                        // it on every state entry. Taking damage cycles states, so a flickering
                        // _can_stand shows up as the camera dropping and rising repeatedly, which is
                        // exactly the reported symptom and exactly what [moverswap] recorded (four
                        // capsule swaps in consecutive frames with the feet never moving).
                        //
                        // Misses were already explained by groundRayDebugExplainMiss; this is the
                        // other half — WHAT an upward stand-check hit.
                        static const bool trace = std::getenv("PETROL_MOVER_DEBUG") != nullptr;
                        if (trace && q.sphereCastRadius >= 20.f
                            && (q.to.z - q.from.z) > 50.f
                            && std::abs(q.to.x - q.from.x) < 5.f
                            && std::abs(q.to.y - q.from.y) < 5.f) {
                            static unsigned n = 0;
                            if (++n <= 40) {
                                GameObject* hu = GameObject::byBody(h.body);
                                const auto* hrec = hu ? hu->bodyById(h.body) : nullptr;
                                const auto* hmeta = (hu && hrec)
                                    ? diesel::physicsMetadata().findBody(*hu, h.body) : nullptr;
                                std::printf("[canstand] HIT #%u from(%.1f,%.1f,%.1f) up %.1f r=%.1f "
                                            "-> body=%u('%s') cwm=%d unit='%s' slot=%d point.z=%.1f\n",
                                            n, q.from.x, q.from.y, q.from.z, q.to.z - q.from.z,
                                            q.sphereCastRadius, h.body,
                                            hrec ? hrec->name.c_str() : "?",
                                            hrec ? static_cast<int>(hmeta ? hmeta->collidesWithMover : true) : -1,
                                            hu ? hu->getName().tostring().c_str() : "?",
                                            world::objectMembership().categoryOf(hu),
                                            h.point.z);
                            }
                        }
                        return e;
                    }
                }
                groundRayDebugExplainMiss(q, hits);
                return sol::lua_nil;
            },
            // pick_decal_material(from, to, slot_mask) -> material_name, position, normal.
            // A miss still supplies a material key for footstep foley; only hit geometry is absent.
            // Hits currently use the generic concrete surface.
            "pick_decal_material", [](core::Scene&, sol::this_state ts, sol::variadic_args va)
                    -> sol::variadic_results {
                if (va.size() < 2) return {};
                const sol::object f = va[0], t = va[1];
                if (!f.is<core::math::Vector3>() || !t.is<core::math::Vector3>()) return {};
                const auto hit = physics::PhysicsWorld::instance().raycast(
                    f.as<core::math::Vector3>(), t.as<core::math::Vector3>());
                sol::variadic_results result;
                result.push_back(sol::make_object(ts, hit.hit ? core::Idstring("concrete") : core::Idstring()));
                if (hit.hit) {
                    result.push_back(sol::make_object(ts, hit.point));
                    result.push_back(sol::make_object(ts, hit.normal));
                }
                return result;
            },
            // project_decal(decal_name, position, direction, ignore_unit(s), up_or_nil, normal)
            //   -> redir_name, position, normal
            // Places a decal in the world (blood spatter, bullet holes, explosion scorch — see
            // GamePlayCentralManager/ExplosionManager/FireManager/CoreSequenceManager callers). We
            // have no decal rendering, so this doesn't draw anything, but it MUST return the same
            // three values the real one does: callers destructure `redir_name, pos, norm =
            // World:project_decal(...)` unconditionally (gameplaycentralmanager.lua), and a missing
            // method here (nil) threw "attempt to call method 'project_decal'" every blood-hit.
            // Position/normal are pass-through of what the caller already computed (2nd/6th arg) —
            // unlike pick_decal_material, callers here supply their own hit data rather than asking
            // us to find it; redir_name is just the requested decal name, i.e. "no redirect".
            "project_decal", [](core::Scene&, sol::this_state ts, sol::variadic_args va)
                    -> std::tuple<sol::object, sol::object, sol::object> {
                sol::object name = va.size() > 0 ? va[0].get<sol::object>() : sol::object(sol::lua_nil);
                sol::object pos  = va.size() > 1 ? va[1].get<sol::object>() : sol::object(sol::lua_nil);
                sol::object norm = va.size() > 5 ? va[5].get<sol::object>() : sol::object(sol::lua_nil);
                return std::make_tuple(name, pos, norm);
            },
            "raycast_all", [](core::Scene&, sol::this_state ts, sol::variadic_args va) -> sol::table {
                sol::state_view l(ts);
                sol::table out = l.create_table();
                const RayQuery q = parseRayQuery(va);
                if (!q.valid) return out;
                int i = 1;
                for (const auto& h : runRayQuery(q)) {
                    if (sol::object e = makeRayHit(ts, h, q); e.valid()) out[i++] = e;
                }
                return out;
            },
            // in_view_with_options(pos, near, mid, far): the SECOND gate in EnemyManager's
            //     graphics-LOD pass,
            //     elseif not world_in_view_with_options(Scene, com[i], 0, 120, 18000) then
            //         units[i]:base():set_visibility_state(false)
            // `dist = max(0, min|point - camera_pos| - radius)`;
            // `visible = dist < near || (dist < far && the SPHERE (point, radius) intersects SOME
            // camera's 6-plane frustum)`. Lua consumes ONLY the bool (the 2nd distance return is
            // read nowhere), so this returns a single bool. An unparseable call / no cameras
            // yields `false` (not permissive).
            //
            // The `mid` slot (Lua's 110/120) is a sphere RADIUS, and it is used in BOTH builds.
            // The radius is subtracted from the distance and clamped at 0, and added to every
            // frustum plane's signed distance, making the containment test a sphere test. At
            // EnemyManager's 120 that is the difference between culling a unit at the edge of the
            // screen and keeping it visible.
            "in_view_with_options", [](core::Scene& w, sol::variadic_args va) -> bool {
                const InViewArgs a = parseInViewArgs(va);
                if (!a.hasPoint) return false;
                return core::inViewWithOptions(w.renderCameras(), a.point,
                                               a.minRange, a.radius, a.maxRange).visible;
            },
            // in_view(pos): same body as in_view_with_options, but near/radius/far come from the
            // stored in_view options (set_in_view_options) instead of call args. No shipped enemy
            // caller (enemies always use _with_options); bound for completeness.
            "in_view", [](core::Scene& w, sol::variadic_args va) -> bool {
                const InViewArgs a = parseInViewArgs(va);
                if (!a.hasPoint) return false;
                const core::InViewOptions& o = w.inViewOptions();
                return core::inViewWithOptions(w.renderCameras(), a.point,
                                               o.minRange, o.radius, o.maxRange).visible;
            },
            // set_in_view_options(near, mid): pure setter for the fields in_view() reads. It writes
            // near, writes mid, and re-seeds far to its default
            // (14848). `mid` is the sphere RADIUS in_view then tests with, not a dead slot, so it
            // is stored now instead of discarded. far is still left alone: re-seeding it would
            // silently undo a maxRange the port set elsewhere, and no shipped caller depends on it.
            "set_in_view_options", [](core::Scene& w, sol::variadic_args va) {
                // The two numbers in the arg list are `near` then `mid` (a leading explicit
                // `Scene` is skipped).
                core::InViewOptions o = w.inViewOptions();
                int seen = 0;
                for (size_t i = 0; i < va.size() && seen < 2; ++i) {
                    if (va[i].get_type() != sol::type::number) continue;
                    const auto v = static_cast<float>(va[i].as<double>());
                    if (seen == 0) o.minRange = v; else o.radius = v;
                    ++seen;
                }
                if (seen > 0) w.setInViewOptions(o);
            },
            // occluded(pos, radius): iterates active occlusion volumes and their plane-groups;
            // empty/no-volumes returns visible (1). This engine has
            // no occlusion-volume geometry pipeline -- the
            // faithful stub for "no active volumes" is unconditional true, matching what
            // Unit:occluded already returns. Previously this method wasn't bound at all, which
            // is a real bug distinct from the deferred geometry: enemymanager.lua:338
            // `chk_any_unit_in_slotmask_visible` calls `World:occluded` directly (not the
            // `GameObject.occluded` alias EnemyManager's LOD pass uses at line ~140), so every call
            // into that path errored on a nil method instead of reading permissively visible.
            "occluded", [](core::Scene&, sol::variadic_args) { return true; },
            "load", [](core::Scene& w, const std::string& path, bool b) {
                w.load(path, b);
                diesel::DieselWorldState::instance()->markSceneLoaded(w);
            },
            // World:loaded() is a non-empty loaded-scene check. LightningEffect:start gates on
            // Underlay:loaded() before touching material/light/time, so this must reflect Scene::load.
            "loaded", [](core::Scene& w) {
                return diesel::DieselWorldState::instance()->sceneLoaded(w);
            },
            // Scene/Underlay animation-group clock: 0 for an unknown/corrupt id.
            // Only sun_horizontal is used in script.
            "time", [](core::Scene& w, sol::object id, sol::this_state) -> double {
                auto* state = diesel::DieselWorldState::instance();
                if (id.is<core::Idstring>()) return state->animationTime(w, id.as<core::Idstring>());
                if (id.is<std::string>()) return state->animationTime(w, core::Idstring(id.as<std::string>()));
                return 0.0;
            },
            "set_time", [](core::Scene& w, sol::object id, double t) {
                auto* state = diesel::DieselWorldState::instance();
                if (id.is<core::Idstring>()) state->setAnimationTime(w, id.as<core::Idstring>(), t);
                else if (id.is<std::string>()) state->setAnimationTime(w, core::Idstring(id.as<std::string>()), t);
            },
            "unload_all_units", [](core::Scene& w) {
                diesel::physics_effect::stopAll();
                w.unloadAllUnits();
            },
            // occlusion_manager(): Scene occlusion system (worldholder merges occluders after a
            // statics layer loads: World:occlusion_manager():merge_occluders(5)). We don't do
            // occlusion culling, so return a stub with no-op operations.
            // ---- physic_effect resources (shotgun push, explosion push/rot_accelerate, hub pushes) ----
            "play_physic_effect", [](core::Scene&, sol::this_state ts, sol::variadic_args va) -> sol::object {
                if (va.size() < 2) return sol::make_object(ts, -1);
                const auto nameHash = [](const sol::object& o) -> uint64_t {
                    if (o.is<core::Idstring>()) return o.as<core::Idstring>().raw_hash();
                    if (o.is<std::string>())
                        return core::math::Hash64::hashString(o.as<std::string>(), 0);
                    return 0ull;
                };
                auto parsePrimary = [&](const sol::object& o) {
                    diesel::physics_effect::PrimaryTarget t;
                    if (o.is<GameObject*>()) {
                        GameObject* u = o.as<GameObject*>();
                        if (GameObject::isLive(u)) {
                            t.kind = diesel::physics_effect::PrimaryTarget::Kind::Unit;
                            t.unit = u->weak_from_this();
                        }
                        return t;
                    }
                    if (o.is<core::math::Vector3>()) {
                        t.kind = diesel::physics_effect::PrimaryTarget::Kind::Point;
                        t.position = o.as<core::math::Vector3>();
                        return t;
                    }
                    if (o.get_type() == sol::type::table) {
                        sol::table tbl = o.as<sol::table>();
                        if (const sol::object id = tbl["_body_id"];
                            id.get_type() == sol::type::number) {
                            t.kind = diesel::physics_effect::PrimaryTarget::Kind::Body;
                            t.bodyId = id.as<uint32_t>();
                            if (GameObject* owner = GameObject::byBody(t.bodyId))
                                t.unit = owner->weak_from_this();
                            return t;
                        }
                    }
                    return t;
                };
                auto parseParams = [&](size_t from) {
                    std::vector<diesel::physics_effect::ParamValue> out;
                    for (size_t i = from; i < va.size(); ++i) {
                        const sol::object a = va[i];
                        if (a.get_type() == sol::type::number) {
                            out.push_back(diesel::physics_effect::ParamValue::scalar(a.as<float>()));
                        } else if (a.is<core::math::Vector3>()) {
                            out.push_back(diesel::physics_effect::ParamValue::vec(
                                a.as<core::math::Vector3>()));
                        } else if (a.is<GameObject*>()) {
                            GameObject* u = a.as<GameObject*>();
                            if (GameObject::isLive(u))
                                out.push_back(diesel::physics_effect::ParamValue::unit(
                                    u->weak_from_this()));
                        } else if (a.get_type() == sol::type::table) {
                            sol::table tbl = a.as<sol::table>();
                            if (const sol::object id = tbl["_body_id"];
                                id.get_type() == sol::type::number)
                                out.push_back(diesel::physics_effect::ParamValue::body(
                                    id.as<uint32_t>()));
                        }
                    }
                    return out;
                };
                const uint64_t effectHash = nameHash(va[0]);
                auto primary = parsePrimary(va[1]);
                auto params = parseParams(2);
                uint64_t id = diesel::physics_effect::play(effectHash, primary, params);
                return sol::make_object(ts, id ? static_cast<double>(id) : -1.0);
            },
            "play_physic_effect_on_unit", [](core::Scene&, sol::this_state ts, sol::variadic_args va)
                    -> sol::object {
                if (va.size() < 3) return sol::make_object(ts, -1);
                const auto nameHash = [](const sol::object& o) -> uint64_t {
                    if (o.is<core::Idstring>()) return o.as<core::Idstring>().raw_hash();
                    if (o.is<std::string>())
                        return core::math::Hash64::hashString(o.as<std::string>(), 0);
                    return 0ull;
                };
                std::weak_ptr<GameObject> forced;
                if (va[0].is<GameObject*>()) {
                    GameObject* u = va[0].as<GameObject*>();
                    if (GameObject::isLive(u)) forced = u->weak_from_this();
                }
                diesel::physics_effect::PrimaryTarget primary;
                if (va[2].is<GameObject*>()) {
                    GameObject* u = va[2].as<GameObject*>();
                    if (GameObject::isLive(u)) {
                        primary.kind = diesel::physics_effect::PrimaryTarget::Kind::Unit;
                        primary.unit = u->weak_from_this();
                    }
                } else if (va[2].is<core::math::Vector3>()) {
                    primary.kind = diesel::physics_effect::PrimaryTarget::Kind::Point;
                    primary.position = va[2].as<core::math::Vector3>();
                } else if (va[2].get_type() == sol::type::table) {
                    sol::table tbl = va[2].as<sol::table>();
                    if (const sol::object bid = tbl["_body_id"];
                        bid.get_type() == sol::type::number) {
                        primary.kind = diesel::physics_effect::PrimaryTarget::Kind::Body;
                        primary.bodyId = bid.as<uint32_t>();
                        if (GameObject* owner = GameObject::byBody(primary.bodyId))
                            primary.unit = owner->weak_from_this();
                    }
                }
                std::vector<diesel::physics_effect::ParamValue> params;
                for (size_t i = 3; i < va.size(); ++i) {
                    const sol::object a = va[i];
                    if (a.get_type() == sol::type::number)
                        params.push_back(diesel::physics_effect::ParamValue::scalar(a.as<float>()));
                    else if (a.is<core::math::Vector3>())
                        params.push_back(diesel::physics_effect::ParamValue::vec(
                            a.as<core::math::Vector3>()));
                    else if (a.is<GameObject*>()) {
                        GameObject* u = a.as<GameObject*>();
                        if (GameObject::isLive(u))
                            params.push_back(diesel::physics_effect::ParamValue::unit(
                                u->weak_from_this()));
                    } else if (a.get_type() == sol::type::table) {
                        sol::table tbl = a.as<sol::table>();
                        if (const sol::object bid = tbl["_body_id"];
                            bid.get_type() == sol::type::number)
                            params.push_back(diesel::physics_effect::ParamValue::body(
                                bid.as<uint32_t>()));
                    }
                }
                uint64_t id = diesel::physics_effect::play(nameHash(va[1]), primary, params, forced);
                return sol::make_object(ts, id ? static_cast<double>(id) : -1.0);
            },
            "stop_physic_effect", [](core::Scene&, sol::variadic_args va) {
                if (va.size() < 1) return;
                if (va[0].get_type() == sol::type::number) {
                    diesel::physics_effect::stopById(static_cast<uint64_t>(va[0].as<double>()));
                } else if (va[0].is<core::Idstring>()) {
                    diesel::physics_effect::stopByName(va[0].as<core::Idstring>().raw_hash());
                } else if (va[0].is<std::string>()) {
                    diesel::physics_effect::stopByName(
                        core::math::Hash64::hashString(va[0].as<std::string>(), 0));
                }
            },
            "is_playing_physic_effect", [](core::Scene&, sol::variadic_args va) -> bool {
                if (va.size() < 1) return false;
                if (va[0].get_type() == sol::type::number)
                    return diesel::physics_effect::isPlaying(
                        static_cast<uint64_t>(va[0].as<double>()));
                if (va[0].is<core::Idstring>())
                    return diesel::physics_effect::isPlayingByName(
                        va[0].as<core::Idstring>().raw_hash());
                if (va[0].is<std::string>())
                    return diesel::physics_effect::isPlayingByName(
                        core::math::Hash64::hashString(va[0].as<std::string>(), 0));
                return false;
            },
            "in_physic_effect", [](core::Scene&, sol::variadic_args va) -> bool {
                if (va.size() < 2) return false;
                uint64_t key = 0;
                if (va[0].is<core::Idstring>()) key = va[0].as<core::Idstring>().raw_hash();
                else if (va[0].is<std::string>())
                    key = core::math::Hash64::hashString(va[0].as<std::string>(), 0);
                else if (va[0].get_type() == sol::type::number)
                    key = static_cast<uint64_t>(va[0].as<double>());
                core::math::Vector3 point;
                if (va[1].is<core::math::Vector3>()) {
                    point = va[1].as<core::math::Vector3>();
                } else if (va[1].is<GameObject*>()) {
                    GameObject* u = va[1].as<GameObject*>();
                    if (!GameObject::isLive(u)) return false;
                    point = world::orientationWorldPosition(*u, u->orientationObject());
                } else if (va[1].get_type() == sol::type::table) {
                    sol::table tbl = va[1].as<sol::table>();
                    if (const sol::object bid = tbl["_body_id"];
                        bid.get_type() == sol::type::number) {
                        core::math::Quaternion q;
                        physics::PhysicsWorld::instance().getBodyTransform(
                            bid.as<uint32_t>(), point, q);
                    }
                }
                return diesel::physics_effect::inPhysicEffect(key, point);
            },
            "set_physic_effect_parameter", [](core::Scene&, sol::variadic_args va) {
                if (va.size() < 3) return;
                uint64_t id = 0;
                if (va[0].get_type() == sol::type::number)
                    id = static_cast<uint64_t>(va[0].as<double>());
                else if (va[0].is<core::Idstring>())
                    id = diesel::physics_effect::activeIdByName(
                        va[0].as<core::Idstring>().raw_hash());
                else if (va[0].is<std::string>())
                    id = diesel::physics_effect::activeIdByName(
                        core::math::Hash64::hashString(va[0].as<std::string>(), 0));
                if (!id || va[1].get_type() != sol::type::number) return;
                const int idx = va[1].as<int>();
                if (va[2].get_type() == sol::type::number)
                    diesel::physics_effect::setParameter(
                        id, idx, diesel::physics_effect::ParamValue::scalar(va[2].as<float>()));
                else if (va[2].is<core::math::Vector3>())
                    diesel::physics_effect::setParameter(
                        id, idx, diesel::physics_effect::ParamValue::vec(
                                     va[2].as<core::math::Vector3>()));
            },
            "physic_effect_command", [](core::Scene&, sol::variadic_args) {},
            "occlusion_manager", [](core::Scene&, sol::this_state ts) -> sol::table {
                sol::table om = sol::state_view(ts).create_table();
                om.set_function("merge_occluders",        [](sol::variadic_args) {});
                om.set_function("set_max_occluder_tests", [](sol::variadic_args) {});
                om.set_function("set_enabled",            [](sol::variadic_args) {});
                om.set_function("add_occluder",           [](sol::variadic_args) {});
                return om;
            },
            // No-op: AnimationStateMachine's database lazily scans EVERY .animation_subset in the
            // loaded bundles (re-scanning as bundles load), so anim names resolve without an
            // explicit per-subset registration here.
            "load_animation_subset", [](core::Scene&, sol::object) {},
            "create_camera", [](core::Scene&) -> render::Camera* {
                s_cameras.push_back(std::make_shared<render::Camera>());
                return s_cameras.back().get();
            },
            "delete_camera", [](core::Scene&, sol::object) {},
            "delete_light", [](core::Scene&, sol::object) {},
            "spawn_unit", [](sol::this_state ts, core::Scene& w, sol::variadic_args va) -> std::shared_ptr<GameObject> {
                if (va.size() < 1 || !va[0].is<core::Idstring>())
                    return nullptr;
                core::Idstring name = va[0].as<core::Idstring>();
                core::math::Vector3 pos;
                core::math::Quaternion rot;
                if (va.size() > 1 && va[1].is<core::math::Vector3>()) pos = va[1].as<core::math::Vector3>();
                if (va.size() > 2 && va[2].is<core::math::Quaternion>()) rot = va[2].as<core::math::Quaternion>();
                // Network-aware spawn (x64): server = network id + SpawnUnit broadcast, client =
                // ClientSpawnUnit for network_sync "client" units (others return nil), otherwise local.
                GameObject* unit = scripting::bindings::spawnUnitNetworked(name, pos, rot, [&]() -> GameObject* {
                    GameObject* spawned = w.spawnUnit(name, pos, rot);
                    if (spawned)
                        instantiateUnitExtensions(sol::state_view(ts), *spawned);
                    return spawned;
                });
                // Units reach Lua as shared_ptr (see luaUnit); sol2 unwraps it back to GameObject&/GameObject*
                // for the bindings that take one. Verified in-game — a run with the menu character
                // and its weapon parts produced no type-test failures.
                return luaUnit(unit);
            },
            "delete_unit", &deleteGameplayUnit,
            // find_units_quick([ignore_unit,] <shape> <shape args> [, slot_mask...]) -> list of
            // units. Same shape grammar as find_units/find_bodies (all, sphere, cylinder, box/
            // aabb, obb, capsule, cone, object, unit), but always point-in-shape over unit
            // positions rather than a physics overlap. Trailing slot arguments are folded like
            // World:make_slot_mask, so a NUMBER is a slot INDEX: find_units_quick("all", 14) means
            // slot 14 (items), which is how ElementAreaTrigger finds carry_data loot.
            "find_units_quick", [](core::Scene&, sol::this_state ts, sol::variadic_args va) -> sol::table {
                return findUnitsTable(ts, va);
            },
            // find_units("intersect", "cylinder"|"sphere", ...) / find_bodies(same shapes): the area
            // queries ExplosionManager/FireManager use for splinter decals and blast detection
            // (ExplosionManager:project_decal / :_detect_hits). Both run the real physics overlap —
            // see parseBodyQuery/runBodyQuery above for the decoded native grammar.
            "find_units", [](core::Scene&, sol::this_state ts, sol::variadic_args va) -> sol::table {
                return findUnitsTable(ts, va);
            },
            "find_bodies", [](core::Scene&, sol::this_state ts, sol::variadic_args va) -> sol::table {
                return findBodiesTable(ts, va);
            },
            // Real userdata (world::Light), not a Lua method-table stub: Global._global_light is
            // created once in the menu state and carried across the exec swap by carryGlobal, which
            // only re-boxes usertype values — a function-bearing table was dropped to nil, so
            // LightningEffect:start's Global._global_light:color() would have indexed nil.
            "create_light", [](core::Scene&, sol::variadic_args) -> std::shared_ptr<world::Light> {
                return std::make_shared<world::Light>(
                    core::Idstring("light"), core::math::Vector3(), core::math::Quaternion());
            },
            "set_global_shadow_caster", [](core::Scene&, sol::variadic_args) {},
            "set_reference_camera", [](core::Scene&, sol::variadic_args) {},
            // Material handle: environment feeders drive shading vars through set_variable and the
            // lightning effect saves/restores color0 through get_variable. Store values on the
            // handle so a read-back returns what was written; unknown vars return zero vector.
            "material", [](core::Scene&, sol::this_state ts, sol::variadic_args) {
                sol::state_view l(ts);
                sol::table mat = l.create_table();
                mat["_vars"] = l.create_table();
                mat["set_variable"] = [](sol::table self, sol::object key, sol::object value) {
                    sol::object vars = self["_vars"];
                    if (!vars.is<sol::table>()) return;
                    // String keys: LuaJIT numbers are doubles, and pushing a 64-bit hash as a number
                    // key trips sol2's precision check (stack_push.hpp:328 throws).
                    std::string k;
                    if (key.is<core::Idstring>()) k = std::to_string(key.as<core::Idstring>().raw_hash());
                    else if (key.is<std::string>()) k = key.as<std::string>();
                    else return;
                    vars.as<sol::table>()[k] = value;
                };
                mat["get_variable"] = [](sol::table self, sol::object key, sol::this_state ts2) -> sol::object {
                    sol::object vars = self["_vars"];
                    if (vars.is<sol::table>()) {
                        std::string k;
                        if (key.is<core::Idstring>()) k = std::to_string(key.as<core::Idstring>().raw_hash());
                        else if (key.is<std::string>()) k = key.as<std::string>();
                        if (!k.empty()) {
                            sol::object v = vars.as<sol::table>()[k];
                            if (v.valid() && v.get_type() != sol::type::nil && v.get_type() != sol::type::none)
                                return v;
                        }
                    }
                    return sol::make_object(ts2, core::math::Vector3());
                };
                mat["alive"] = [] { return true; };
                return mat;
            },
            // Navmesh query object for the AI NavigationManager. Real pathfinding is a
            // separate native subsystem we don't have yet; return a stub whose methods are
            // safe no-ops so NavigationManager:init() (and later nav queries) don't crash.
            // Methods live on a metatable used as the class table (__index = mt), so both
            // qf:method() resolves and navigationmanager.lua's
            // getmetatable(quad_field).set_draw_state probe finds a value.
            "quad_field", [](core::Scene& w, sol::this_state ts) -> sol::table {
                sol::state_view l(ts);
                sol::table qf = l.create_table();
                sol::table mt = l.create_table();
                registerQuadField(l, w, mt);
                // split_for_obstacle: CONFIRMED DEAD CODE --
                // zero callers in either build besides its own self-recursion into an object's
                // children, and a corpus-wide grep of the shipped Lua found zero call sites). It
                // computes/caches a world-space AABB from an object's OBB; it does not touch
                // doors, rooms, or segments, and nothing else reads what it caches. Kept as an
                // inert stub -- no replacement/split-table logic is
                // implemented. Returns an empty table: the only shape a defensive
                // `for _, x in ipairs(...)` or plain truthiness check over an unreachable call
                // could need, and nothing in the corpus exercises even that.
                mt["split_for_obstacle"]              = [](sol::this_state ts2, sol::variadic_args) -> sol::table {
                    return sol::state_view(ts2).create_table();
                };
                mt["__index"] = mt;
                qf[sol::metatable_key] = mt;
                return qf;
            },
            "get_object", [](core::Scene& w, core::Idstring id) -> SceneNode* {
                return w.getObject(id);
            },
            // World3D GUI: world-anchored (linked) workspaces are created off this
            // Scene's own Gui, which is drawn in the scene pass (renderWithCamera) so
            // panels get 3D placement/depth — matching the original viewport gui.
            "newgui", [](core::Scene&) -> ui::gui::Gui* {
                return &diesel::worldGui();
            },
            "gui", [](core::Scene&) -> ui::gui::Gui* {
                return &diesel::worldGui();
            },
            // make_slot_mask(slot, ...) -> SlotMask, one bit per slot INDEX. The slot manager uses
            // indices up to 39 (slotmanager.lua: make_slot_mask(1,2,3,...,39)), so the mask is
            // 64-bit. With no arguments Diesel's constructor fills every bit, meaning "any slot".
            "make_slot_mask", [](core::Scene&, sol::variadic_args args) -> SlotMask {
                if (args.size() == 0) return SlotMask{~0ull};
                uint64_t mask = 0;
                for (auto v : args) foldSlotArg(v, mask);
                return SlotMask{mask};
            }
        );

        lua["World"] = core::Scene::instance();
        lua["Underlay"] = core::Scene::instance();

        // Diesel exposes a global `Body` class table (is_body/is_phantom/ray_mode/has_ray_type/...).
        // Scripts pull statics off it, and under strict-globals (corepatchlua) merely READING an
        // undeclared global throws: RaycastWeaponBase.collect_hits caches `Body.has_ray_type`
        // unconditionally, which aborted the whole PlayerStandard:update on every shot.
        // has_ray_type(body, Idstring) asks whether a body carries a ray type ("ai_vision" /
        // "bulletproof") so bullets know what should stop them. Our bodies carry no ray-type metadata,
        // so report false — nothing is treated as vision-blocking or bulletproof.
        sol::table bodyTbl = lua.create_named_table("Body");
        // Body.has_ray_type(body, type) — the function form Lua calls on a hit's body
        // (RaycastWeaponBase.collect_hits uses it to decide whether a wall stops the bullet).
        // Answering a blanket false meant no wall ever counted as bulletproof.
        bodyTbl["has_ray_type"] = [](sol::variadic_args va) -> bool {
            if (va.size() < 2) return false;
            const sol::object self = va[0];
            if (!self.is<sol::table>()) return false;
            sol::table t = self.as<sol::table>();
            if (const sol::object fn = t["has_ray_type"]; fn.is<sol::protected_function>()) {
                const auto r = fn.as<sol::protected_function>()(t, va[1]);
                if (r.valid()) return r.get<bool>();
            }
            return false;
        };

        // EnvironmentShape(pos, size, rot): native shape used by CoreSoundEnvironmentManager to
        // bound a sound-environment area. We have no sound-environment subsystem, so return a stub
        // exposing the only methods the Lua calls on it (link / set_size). Declaring the global also
        // satisfies corepatchlua's strict undeclared-global guard during world load.
        lua["EnvironmentShape"] = [](sol::this_state ts, sol::variadic_args) -> sol::table {
            sol::state_view l(ts);
            sol::table shape = l.create_table();
            shape.set_function("link",     [](sol::variadic_args) {});
            shape.set_function("set_size", [](sol::variadic_args) {});
            return shape;
        };

        // MassUnitManager: native manager for batched static "mass unit" brush geometry. We have no
        // mass-unit subsystem, so stub it as a no-op manager — _create_massunit then loads nothing
        // (the world comes up without batched brush geometry) instead of aborting world creation.
        {
            sol::table mum = lua.create_table();
            auto emptyTable = [](sol::this_state ts, sol::variadic_args) { return sol::state_view(ts).create_table(); };
            mum.set_function("list",             emptyTable);
            mum.set_function("unit_positions",   emptyTable);
            mum.set_function("unit_rotations",   emptyTable);
            mum.set_function("load",             [](sol::variadic_args) {});
            mum.set_function("save",             [](sol::variadic_args) {});
            mum.set_function("delete_all_units", [](sol::variadic_args) {});
            mum.set_function("delete_units",     [](sol::variadic_args) {});
            mum.set_function("set_visibility",   [](sol::variadic_args) {});
            mum.set_function("can_spawn_unit",   [](sol::variadic_args) -> bool { return false; });
            mum.set_function("spawn_unit",       [](sol::variadic_args) { return sol::lua_nil; });
            lua["MassUnitManager"] = mum;
        }

        // Wind: native wind system (foliage/cloth/environment). No wind sim here — setters are
        // no-ops and wind_at() reports zero wind, so _create_environment configures cleanly.
        {
            sol::table wind = lua.create_table();
            wind.set_function("set_direction", [](sol::variadic_args) {});
            wind.set_function("set_tilt",      [](sol::variadic_args) {});
            wind.set_function("set_speed_m_s", [](sol::variadic_args) {});
            wind.set_function("set_enabled",   [](sol::variadic_args) {});
            wind.set_function("wind_at",       [](sol::variadic_args) { return core::math::Vector3{}; });
            lua["Wind"] = wind;
        }

        lua["_create_viewport"] = [](sol::variadic_args) -> render::Viewport* {
            s_viewports.push_back(std::make_shared<render::Viewport>());
            return s_viewports.back().get();
        };
    }
}
