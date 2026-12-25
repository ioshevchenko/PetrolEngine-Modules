#include <unordered_set>
#include "QuadFieldBinding.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "NavSystemAccess.hpp"
#include "diesel/navigation/NavigationSystem.hpp"
#include "diesel/navigation/NavField.hpp"
#include "diesel/navigation/NavTrackerState.hpp"
#include "diesel/navigation/NavSearchService.hpp"
#include "diesel/navigation/CoverField.hpp"
#include "diesel/navigation/ObstacleField.hpp"
#include "diesel/navigation/NavLinkFilter.hpp"
#include "world/Scene.hpp"
#include "world/GameObject.hpp"
#include "world/ObjectMembership.hpp"
#include "world/Manager/UnitManager.h"
#include "core/Math/Vector3.hpp"
#include "core/Math/Hash64.hpp"
#include "core/Idstring.hpp"

namespace scripting::bindings {
namespace {

    // Mission-authored access filters (ElementSpecialObjective's SO_access, among others) arrive
    // as ScriptData STRINGS even when the value is a plain already-combined bitmask written in
    // decimal (e.g. "245760") rather than a single named flag ("teamAI1"). The real engine accepts
    // both shapes; our convert_access_filter_to_number/_to_string previously treated every string
    // as a flag NAME and looked it up in s_navLinkFilter, so a numeric string that matched no name
    // silently resolved to 0 — SO_access=0 then fails almost every check_access_bitmask() subset
    // test against a unit's real (non-zero) access, and the special objective never gets
    // administered. No error anywhere: on_executed still runs to completion. Confirmed against the
    // shipped mission data for short2/stage1 (so_sniper_001 SO_access='15359', so_cop_001..005
    // SO_access='160', team_ai_idle_001..004 SO_access='245760' — all decimal strings, none of
    // them a registered flag name), which lines up with the reported "teammates don't hold
    // position / cops don't patrol / sniper never shows up" symptoms sharing one root cause.
    // Fix: try a full numeric parse first; only fall back to the by-name lookup when the string
    // isn't purely a decimal number.
    static std::uint64_t resolveAccessFilterString(const world::navigation::NavLinkFilter& filter,
                                                    const std::string& s) {
        if (!s.empty()) {
            char* end = nullptr;
            const unsigned long long n = std::strtoull(s.c_str(), &end, 10);
            if (end == s.c_str() + s.size()) return static_cast<std::uint64_t>(n);
        }
        return filter.bitmaskFor(s);
    }

    // Разбор access-маски из Lua в численную конвенцию порта: число как есть, строка —
    // через фильтр имён, таблица строк — OR их битов. Ровно то, что делает
    // convert_access_filter_to_number; вынесено отдельно, потому что detailed_search
    // получает access_pos/access_neg СЫРЫМИ — search_pos_to_pos (navigationmanager.lua:1987)
    // пробрасывает params насквозь, а нормализация живёт только в search_coarse.
    static std::uint64_t accessMaskFromLua(const world::navigation::NavLinkFilter& filter,
                                            const sol::object& a) {
        if (!a.valid()) return 0;
        if (a.get_type() == sol::type::number) return static_cast<std::uint64_t>(a.as<double>());
        if (a.is<std::string>()) return resolveAccessFilterString(filter, a.as<std::string>());
        if (a.is<sol::table>()) {
            std::vector<std::string> names;
            for (auto& kv : a.as<sol::table>())
                if (kv.second.is<std::string>()) names.push_back(kv.second.as<std::string>());
            return filter.maskFor(names);
        }
        return 0;
    }

    // Lua's detailed_search "id" field is a byte string; NavSearchService
    // wants a uint64_t. Hashed into the low 63 bits so it can never collide with an anonymous
    // search's id (below), which always sets the top bit. Deterministic, so abort_detailed_search's
    // later call with the SAME Lua string id hashes to the SAME NavSearchId.
    static world::navigation::NavSearchId hashLuaSearchId(const std::string &s) {
        return std::hash<std::string>{}(s) & 0x7fffffffffffffffULL;
    }

    // A request that omits "id" entirely (default: "none") still needs a NavSearchId to submit
    // under; it just can never be the target of a later
    // abort_detailed_search, since Lua never gets to see this id. Top bit set so it can't collide
    // with a hashed string id.
    static world::navigation::NavSearchId nextAnonymousNavSearchId() {
        static std::atomic<uint64_t> counter{1};
        return counter.fetch_add(1) | 0x8000000000000000ULL;
    }
    // quad_field:setup's quad_grid_size (NavFieldBuilder default 25): room borders and door X/Y
    // (never Z) are stored GRID-quantized on disk — NavigationManager divides by grid_size when
    // SAVING (_create_load_data_from_builder) and relies on the engine multiplying back on load,
    // which is why setup() hands the grid size over separately instead of it being baked into
    // load_nav_data's arrays. Treating those arrays as world units already sent AI flying to
    // grid-sized (~25x too small) coordinates — off the map, through floors and walls.

    // s_navField.findNavSegment() with the last-resort fallback to the lowest known segment id —
    // used everywhere a REAL segment id is required (GroupAIState maps segment ids to areas, and a
    // bogus/hardcoded id has no area, which crashes register_criminal).
    static uint64_t findNavSegOrFallback(const core::math::Vector3& p) {
        const uint64_t seg = s_navField.findNavSegment(p);
        return seg != 0 ? seg : navSys().firstSegment();
    }

    // Только Lua-сторона линка. Вся C++-часть (позиции, сегменты, access, delay) живёт
    // в NavigationSystem; здесь остаётся таблица, которую add_nav_link вернул в Lua,
    // потому что путь обязан отдать обратно ЕЁ ЖЕ — по ней CopActionWalk узнаёт шаг и
    // играет анимацию прохода.
    static std::unordered_map<int64_t, sol::table> s_navLinkObjects;

    // The module keeps its own copy of the room-door list because NavField only exposes a
    // whole-set setDoors() replacement (no per-door append/read accessor). add_door appends
    // here and re-installs the full list; refresh_neighbours re-derives segment adjacency
    // from the same source so the detailed room graph and coarse segment graph stay in sync.
    static std::vector<world::navigation::NavDoor> s_navDoors;

    // Continent key passed to load_nav_data, when the caller supplied one. The port keeps a
    // single loaded topology, but remembering the key lets unload_nav_data/refresh_neighbours
    // ignore calls for a different continent instead of tearing down the current one.
    static std::string s_navContinent;

    // Tracker tables created by makeNavTracker, keyed by handle. The tracker table holds the
    // location script-data table (get_script_data stores it in `_script_data`); keeping the
    // table here lets reset_script_data clear every tracker sharing a resolved room, matching
    // the per-location script-data lifetime even though NavField itself stores only rooms.
    static std::unordered_map<world::navigation::NavTrackerHandle, sol::table> s_navTrackers;

    static float roomHeightAt(const world::navigation::NavRoom& r, float x, float y) {
        const float tx = (r.xPos != r.xNeg) ? (x - r.xNeg) / (r.xPos - r.xNeg) : 0.f;
        const float ty = (r.yPos != r.yNeg) ? (y - r.yNeg) / (r.yPos - r.yNeg) : 0.f;
        const float atXPos = r.heightXpYn + (r.heightXpYp - r.heightXpYn) * ty;
        const float atXNeg = r.heightXnYn + (r.heightXnYp - r.heightXnYn) * ty;
        return atXNeg + (atXPos - atXNeg) * tx;
    }

    // Strict point-in-room lookup with the same XY bounds + 150u floor-height tolerance as
    // NavField::findRoomId, but filtering out disabled/blocked/unknown-segment rooms BEFORE
    // choosing the closest candidate when allowDisabled is false (so a disabled room stacked
    // over an enabled one does not mask it).
    static world::navigation::NavRoomId strictRoomAt(const core::math::Vector3& p,
                                                     bool allowDisabled) {
        const world::navigation::NavRoom* best = nullptr;
        float bestDz = 0.f;
        for (const auto& r : s_navField.rooms()) {
            if (p.x < r.xNeg || p.x > r.xPos || p.y < r.yNeg || p.y > r.yPos) continue;
            if (!allowDisabled) {
                if (!s_navField.hasSegment(r.segment) || !s_navField.isSegmentEnabled(r.segment)
                    || s_navField.isRoomBlocked(r.id))
                    continue;
            }
            const float dz = std::fabs(roomHeightAt(r, p.x, p.y) - p.z);
            if (dz >= 150.f) continue;
            if (best == nullptr || dz < bestDz) {
                best = &r;
                bestDz = dz;
            }
        }
        return best != nullptr ? best->id : 0;
    }

    static void addSegmentDoorEdge(uint64_t seg1, uint64_t seg2,
                                   const core::math::Vector3& mid) {
        if (seg1 == 0 || seg2 == 0 || seg1 == seg2) return;
        world::navigation::NavSegment e1{ seg1 };
        e1.pos = s_navField.segmentPosition(seg1);
        e1.neighbourDoors[seg2].push_back(mid);
        e1.neighbourDoor[seg2] = mid;
        world::navigation::NavSegment e2{ seg2 };
        e2.pos = s_navField.segmentPosition(seg2);
        e2.neighbourDoors[seg1].push_back(mid);
        e2.neighbourDoor[seg1] = mid;
        s_navField.upsertSegment(e1);
        s_navField.upsertSegment(e2);
    }

    static void rebuildSegmentNeighbours() {
        std::unordered_map<uint64_t, world::navigation::NavSegment> bySeg;
        for (const auto& door : s_navDoors) {
            const uint64_t seg1 = s_navField.segmentOfRoom(door.lowRoom);
            const uint64_t seg2 = s_navField.segmentOfRoom(door.highRoom);
            if (seg1 == 0 || seg2 == 0 || seg1 == seg2) continue;
            const core::math::Vector3 mid = (door.lowPos + door.highPos) * 0.5f;
            auto [it1, inserted1] = bySeg.try_emplace(seg1, world::navigation::NavSegment{ seg1 });
            if (inserted1) it1->second.pos = s_navField.segmentPosition(seg1);
            it1->second.neighbourDoors[seg2].push_back(mid);
            it1->second.neighbourDoor[seg2] = mid;
            auto [it2, inserted2] = bySeg.try_emplace(seg2, world::navigation::NavSegment{ seg2 });
            if (inserted2) it2->second.pos = s_navField.segmentPosition(seg2);
            it2->second.neighbourDoors[seg1].push_back(mid);
            it2->second.neighbourDoor[seg1] = mid;
        }
        for (auto& [id, seg] : bySeg) {
            (void)id;
            s_navField.upsertSegment(seg);
        }
    }

    static void clearTrackerScriptData(sol::table& t) {
        if (!t.valid()) return;
        sol::object sd = t["_script_data"];
        if (sd.valid() && sd != sol::lua_nil) t["_script_data"] = sol::lua_nil;
    }

    static void clearAllScriptData() {
        for (auto& [handle, t] : s_navTrackers) {
            (void)handle;
            clearTrackerScriptData(t);
        }
    }

    static void clearScriptDataForRoom(world::navigation::NavRoomId room) {
        if (room == 0) return;
        for (auto& [handle, t] : s_navTrackers) {
            if (!t.valid()) continue;
            if (auto* st = navSys().tracker(handle); st && st->room() == room)
                clearTrackerScriptData(t);
        }
    }

    // Nav segment ids cross the Lua boundary as either the numeric id or its tostring'd form
    // (NavigationManager keys _nav_segments by tostring(id), see find_nav_segment above). 0 = absent/unparseable.
    static uint64_t toSegId(const sol::object& o) {
        if (o.is<std::string>()) { try { return std::stoull(o.as<std::string>()); } catch (...) {} return 0; }
        if (o.get_type() == sol::type::number) return static_cast<uint64_t>(o.as<double>());
        return 0;
    }

    // Builds a quad_field nav tracker table (shared by create_nav_tracker and find_cover, which
    // must hand back a live tracker for its result's COVER_TRACKER slot — CopBrain:
    // search_for_path_to_cover reads cover[3]:field_position() to seed a path search). See
    // create_nav_tracker's own registration below for why position lives on the table, not in a
    // closure capture.
    // Достаёт состояние трекера по хендлу, который makeNavTracker положил в таблицу.
    // nullptr, если таблица не наша или трекер уже уничтожен.
    static world::nav::NavTrackerState* navTrackerStateOf(const sol::table& t) {
        const auto h = t.get_or("_handle", world::navigation::NavTrackerHandle{0});
        return h == 0 ? nullptr : navSys().tracker(h);
    }

    static sol::table makeNavTracker(lua_State* L, const core::math::Vector3& p) {
        sol::table nt = sol::state_view(L).create_table();
        nt["_pos"] = p;
        // Хендл вместо адреса таблицы: NavigationSystem владеет состоянием и ничего
        // не знает про Lua. Для шипленного Lua это просто ещё одно поле рядом с
        // _pos и _destroyed — методы и способность носить произвольные поля не меняются.
        const auto handle = navSys().createTracker(p);
        nt["_handle"] = handle;
        s_navTrackers[handle] = nt;
        nt.set_function("field_position", [](sol::table self) {
            return self.get<core::math::Vector3>("_pos");
        });
        nt.set_function("field_z", [](sol::table self) {
            return self.get<core::math::Vector3>("_pos").z;
        });
        nt.set_function("position", [](sol::table self) {
            return self.get<core::math::Vector3>("_pos");
        });
        nt.set_function("m_position", [](sol::table self, sol::variadic_args va) -> core::math::Vector3 {
            const auto pos = self.get<core::math::Vector3>("_pos");
            if (va.size() >= 1 && va[0].is<core::math::Vector3>())
                va[0].as<core::math::Vector3&>() = pos;
            return pos;
        });
        // A pure read of the STORED room's segment. It does not look the position up again, which
        // is what gives a tracker a stable segment while its unit walks around inside one room,
        // and what stops an off-mesh position from silently reporting a snapped (possibly distant)
        // segment as though it were real. findNavSegOrFallback stays as the fallback for a tracker
        // whose room never resolved at all, so callers still never see the 0 that has no area.
        nt.set_function("nav_segment", [handle](sol::table self) {
            auto* st = navSys().tracker(handle);
            if (st) {
                if (const uint64_t seg = s_navField.segmentOfRoom(st->room()); seg != 0)
                    return std::to_string(seg);
            }
            return std::to_string(findNavSegOrFallback(self.get<core::math::Vector3>("_pos")));
        });
        // lost: "the tracker's live position is currently OFF the resolved navmesh" -- NOT
        // "relocated since spawn". A nearest-on-mesh position is set by `move()` whenever the new
        // position fails to resolve to an enabled room and cleared when it does.
        // `NavField::isPositionOffMesh` is the no-fallback point-in-room test with the
        // enabled-room filter that move() applies -- true iff the live (last-move()'d) position
        // resolves to no *enabled, registered* room (an unknown segment reads off-mesh, never
        // permissive on-mesh).
        // The LATCHED flag is set by move() when a resolve had to snap and cleared when one
        // resolves strictly — no longer a stateless recomputation of the live position.
        // NavTrackerState carries the latch.
        nt.set_function("lost", [handle](sol::table) -> bool {
            auto* st = navSys().tracker(handle);
            return st ? st->lost() : true;   // уничтоженный трекер считается сошедшим с меша
        });
        // move(pos). Only re-runs the room lookup when the stored room no
        // longer contains the position (100u vertical tolerance, NOT the lookup's 150), or, while
        // lost, when the grid cell changes. The stored position always follows.
        nt.set_function("move", [handle](sol::table self, sol::variadic_args va) {
            if (va.size() < 1 || !va[0].is<core::math::Vector3>()) return;
            auto* st = navSys().tracker(handle);
            if (!st) return;
            const core::math::Vector3 p = va[0].as<core::math::Vector3>();
            constexpr float kStoredRoomZTolerance = 100.f;
            const bool inside = s_navField.isPositionInRoom(st->room(), p, kStoredRoomZTolerance);
            if (st->needsResolve(p, inside, navSys().gridSize())) {
                world::nav::NavTrackerState::Resolution res;
                if (!s_navField.isPositionOffMesh(p)) {
                    res = {s_navField.findRoomId(p), false, p};
                } else {
                    const auto snap = s_navField.snapToNearestRoom(p);
                    res = {snap.room, true, snap.position};
                }
                st->applyResolve(p, res, navSys().gridSize());
            }
            st->setPosition(p);
            self["_pos"] = p;
        });
        // Constant true: check_visibility always reports visible.
        nt.set_function("check_visibility", [](sol::variadic_args) { return true; });
        // obstructed: originally wired against NavField::hasSegment, back when applyObstacle marked
        // a whole SEGMENT "obstructed" for hasSegment() to stop reporting. That mechanism was
        // replaced by per-ROOM blocking (blockedRooms_/isRoomBlocked -- see NavField.cpp's
        // applyObstacle) since one obstacle disabling an entire segment broke pathing across real
        // levels; hasSegment() went back to meaning "do we know this segment at all" and no longer
        // reflects obstruction. This call site was missed in that migration -- it always read false
        // once a segment existed, even for a room actively covered by an obstacle, unlike the
        // sibling nav-link `is_obstructed` binding (below), which was correctly migrated to
        // isRoomBlocked. A position whose room can't be resolved at all is reported "unknown", not
        // "obstructed" -- same false-by-default reading used elsewhere in this file.
        nt.set_function("obstructed", [](sol::table self) -> bool {
            const auto roomId = s_navField.findRoomId(self.get<core::math::Vector3>("_pos"));
            return roomId != 0 && s_navField.isRoomBlocked(roomId);
        });
        nt["_destroyed"] = false;
        nt.set_function("alive", [](sol::table self) -> bool {
            return !self.get_or("_destroyed", false);
        });
        return nt;
    }

    // Shared shape of a position-reservation desc table (add/is_position_unreserved both take one;
    // move takes just id+position separately). Fields: position, radius, start_t, expire_t, filter
    // (filter absent = "no filter").
    struct ReservationDesc {
        core::math::Vector3 pos;
        float radius = 0.f, startT = -1.f, expireT = -1.f;
        int filter = 0;
        bool hasFilter = false;
    };
    static ReservationDesc parseReservationDesc(const sol::table& desc) {
        ReservationDesc d;
        if (sol::object p = desc["position"]; p.is<core::math::Vector3>()) d.pos = p.as<core::math::Vector3>();
        if (sol::object r = desc["radius"]; r.get_type() == sol::type::number) d.radius = static_cast<float>(r.as<double>());
        if (sol::object s = desc["start_t"]; s.get_type() == sol::type::number) d.startT = static_cast<float>(s.as<double>());
        if (sol::object e = desc["expire_t"]; e.get_type() == sol::type::number) d.expireT = static_cast<float>(e.as<double>());
        if (sol::object f = desc["filter"]; f.get_type() == sol::type::number) {
            d.filter = static_cast<int>(f.as<double>());
            d.hasFilter = true;
        }
        return d;
    }

    // A CoverCandidateProvider is registered once on NavigationSystem (below, in
    // registerQuadField): the world-scan closure lives there, and each find_cover* call site
    // does navSys().refreshCovers(). Cover geometry has no persistent registration call:
    // register_cover_units is pure Lua bookkeeping over create_nav_tracker/get_script_data, and
    // the WorldDefinition editor-only get_cover_data path never runs at retail runtime -- the
    // slot-36 unit fallback is the ONLY candidate source that ever actually executes, so the
    // provider is the only "register a cover" source this binding has. find_cover's in_nav_seg
    // filter cannot be applied at population time (the provider is shared across queries and
    // doesn't know about a particular one) -- it lives in CoverQuery::allowedSegments, applied
    // inside CoverField::findCover while iterating candidates.
}  // namespace

    // One Lua table per physical cover, reused for the life of that cover.
    //
    // Native's find_cover* return the very table register_cover_units built and parked in the quad
    // field's script_data, and the shipped AI mutates it in place:
    // NavigationManager:reserve_cover does `cover[COVER_RESERVED] = n` and
    // `cover[COVER_RESERVATION] = reservation` on whatever table it was handed, and release_cover
    // reads them back. This binding used to create a FRESH table on every call, so those writes
    // went into a throwaway: a reservation was invisible to every later query, and two cops could
    // be sent to the same cover point indefinitely. Handing back a stable table is what makes the
    // Lua side's own bookkeeping work at all.
    //
    // Keyed on CoverSlot::sourceKey, not on the cover id, because the id is reassigned whenever
    // the candidate set is rebuilt. Cleared with the nav-link objects on world teardown.
    static std::unordered_map<std::uint64_t, sol::table> s_coverTables;

    // COVER_RESERVED is slot 4 of the Lua cover table, written by NavigationManager:reserve_cover.
    // Both cover searches read it inside their candidate loop and skip a reserved cover before any
    // geometry runs, so this is pulled in per query,
    // not when the candidate set is rebuilt — a reservation has to bite immediately, not at the
    // next frame boundary.
    static void syncCoverReservations() {
        s_coverField.updateReservations([](std::uint64_t sourceKey) {
            const auto it = s_coverTables.find(sourceKey);
            if (it == s_coverTables.end() || !it->second.valid()) return false;
            const sol::object r = it->second[4];
            return r.valid() && r != sol::lua_nil
                && (r.get_type() != sol::type::boolean || r.as<bool>());
        });
    }

    static sol::object coverTableFor(sol::this_state ts,
                                     const world::navigation::CoverResult& result) {
        sol::state_view lua(ts);
        auto [it, inserted] = s_coverTables.try_emplace(result.sourceKey);
        if (inserted || !it->second.valid()) it->second = lua.create_table();
        sol::table cover = it->second;
        // Slots 1..3 are refreshed; 4 (COVER_RESERVED) and 5 (COVER_RESERVATION) belong to Lua and
        // are deliberately left alone — overwriting them here would re-introduce the same bug in a
        // subtler form.
        cover[1] = result.position;
        cover[2] = result.forward;
        cover[3] = makeNavTracker(ts, result.position);
        return cover;
    }

    void clearNavLinkObjects() {
        s_navLinkObjects.clear();
        s_coverTables.clear();
        s_navDoors.clear();
        s_navContinent.clear();
        s_navTrackers.clear();
    }

    void registerQuadField(sol::state_view& lua, core::Scene& w, sol::table& mt) {
        (void)lua;
                // find_cover needs the live unit list (cover points are placed "cover"-slot units —
                // see find_cover's own comment below) — captured as a raw pointer, not a reference,
                // since these closures outlive this property-getter call. Safe the same way s_navField
                // et al. already are: NavigationManager re-fetches World:quad_field() fresh on every
                // level/world (re)load, so a stale pointer never survives past the Scene it points at.
                core::Scene* pw = &w;
                // Провайдер кандидатов: живые юниты слота 36. Ставится один раз при регистрации,
                // а не зовётся напрямую из каждого find_cover — так кеширование можно будет
                // добавить внутри NavigationSystem, не трогая этот файл.
                navSys().setCoverCandidateProvider([pw]() {
                    std::vector<world::navigation::CoverSlot> slots;
                    auto* um = pw ? pw->unitManager() : nullptr;
                    if (!um) return slots;
                    for (const auto& uptr : um->getUnits()) {
                        GameObject* u = uptr.get();
                        if (!u || !GameObject::isLive(u)
                            || !world::objectMembership().matches(u, 1ull << 36)) continue;
                        world::navigation::CoverSlot slot;
                        // Deliberate divergence:
                        // NavigationManager:register_cover_units stores
                        // `nav_tracker:field_position()`, not the unit's own position — every
                        // cover is resolved onto the mesh through `create_nav_tracker(pos, true)`
                        // first, where the `true` is the allow-disabled flag snapToNearestRoom now
                        // takes. Reproducing that snap here is a one-line change, but it moves any
                        // cover placed off the mesh, and this port deliberately registers those
                        // through findNavSegOrFallback instead (see below). The nav-probe scenario
                        // that pins max_distance places its far candidate 8000 units off-mesh and
                        // would need a second distant room in the shared fixture before the snap
                        // can go in without losing that coverage.
                        slot.position = u->getPosition();
                        // Per-instance and stable for as long as the cover exists, unlike
                        // CoverSlot::id which is reassigned on every rebuild.
                        slot.sourceKey = static_cast<std::uint64_t>(
                            static_cast<std::uint32_t>(u->id()));
                        slot.direction = u->getRotation().yAxis();
                        slot.segment = findNavSegOrFallback(slot.position);
                        slots.push_back(slot);
                    }
                    return slots;
                });
                // Predicate-style queries return false; everything else is a no-op.
                // check_access_bitmask(self, mask, pos, neg):
                // (neg & mask)==0 && (mask & pos)==pos (mask satisfies every required "pos" bit
                // and none of the excluded "neg" bits). Our access filters are already plain
                // integers end to end (convert_access_filter_to_number/_table below), unlike the
                // real engine's bit-punned-double representation, so a straight integer AND is
                // the correct match for OUR representation.
                mt["check_access_bitmask"]       = [](sol::variadic_args va) -> bool {
                    if (va.size() < 4) return true;
                    auto bits = [](const sol::object& o) -> uint64_t {
                        return o.get_type() == sol::type::number ? static_cast<uint64_t>(o.as<double>()) : 0;
                    };
                    const uint64_t mask = bits(va[1]), pos = bits(va[2]), neg = bits(va[3]);
                    return (neg & mask) == 0 && (mask & pos) == pos;
                };
                // is_nav_segment_blocked(self, id, filter): (segment.blockedMask
                // & filter) != 0. A PER-ACCESS-TYPE bitmask, independent of is_nav_segment_enabled
                // (a segment blocked only for "civilian" stays open for "cop").
                mt["is_nav_segment_blocked"]     = [](sol::variadic_args va) -> bool {
                    if (va.size() < 3) return false;
                    const uint64_t id = toSegId(va[1]);
                    const uint64_t filter = va[2].get_type() == sol::type::number ? static_cast<uint64_t>(va[2].as<double>()) : 0;
                    return id != 0 && s_navField.isSegmentBlocked(id, filter);
                };
                // is_nav_segment_enabled(self, id): reads the segment struct's own
                // enabled byte. Wired to NavField's real per-segment state (set by
                // set_nav_segment_enabled/set_nav_segment_blocked_filter below) instead of the
                // hardcoded false this used to return — which made NavigationManager:set_nav_segment_
                // state() believe every segment was always disabled.
                mt["is_nav_segment_enabled"]     = [](sol::variadic_args va) -> bool {
                    if (va.size() < 2) return true;
                    const uint64_t id = toSegId(va[1]);
                    return id == 0 || s_navField.isSegmentEnabled(id);
                };
                // is_position_unreserved(self, desc). See
                // NavField::isPositionUnreserved for the overlap rule (space + time + filter).
                mt["is_position_unreserved"]     = [](sol::variadic_args va) -> bool {
                    if (va.size() < 2 || !va[1].is<sol::table>()) return true;
                    const ReservationDesc d = parseReservationDesc(va[1].as<sol::table>());
                    return s_navField.isPositionUnreserved(d.pos, d.radius, d.startT, d.expireT, d.filter, d.hasFilter);
                };
                // test_walkability(self, params) -> blocked. CopLogicTravel reads the return value
                // as `local blocked = nav_manager:raycast(params)` — this is the wall-collision
                // check that stops bots from walking through walls. The full room-graph sliding
                // walk is too large to port exactly; NavField::
                // testWalkability reproduces its OUTCOME (stays inside enabled nav rooms end to
                // end, or not) by sampling the straight line — see its comment for the reasoning.
                // params.trace MUST be filled whenever the caller asked for it (passed a non-nil
                // "trace" key): CopLogicTravel._get_pos_on_wall indexes trace[1] on BOTH outcomes,
                // and leaving trace as whatever the caller passed in threw "attempt to index field
                // 'trace' (a boolean value)" and killed the brain update.
                mt["test_walkability"] = [](sol::this_state ts, sol::variadic_args va) -> bool {
                    if (va.size() < 2 || !va[1].is<sol::table>()) return false;
                    sol::state_view l(ts);
                    sol::table params = va[1].as<sol::table>();
                    // pos-first here is a deliberate difference from detailed_search's
                    // strict tracker-only precedence, NOT an inconsistency needing the same fix:
                    // test_walkability's field-precedence rule is:
                    // "tracker_from supplies its live room unless the tracker has a lost/snap point;
                    // an optional pos_from changes only the ray coordinate" — i.e. test_walkability
                    // legitimately reads BOTH keys together (tracker for room, pos_from for the ray),
                    // unlike detailed_search where an existing tracker key makes pos_from unread.
                    auto posOf = [&](const char* posKey, const char* trackerKey) -> std::optional<core::math::Vector3> {
                        if (sol::object p = params[posKey]; p.is<core::math::Vector3>()) return p.as<core::math::Vector3>();
                        if (sol::object t = params[trackerKey]; t.is<sol::table>()) {
                            sol::table tr = t.as<sol::table>();
                            if (sol::object fn = tr["field_position"]; fn.is<sol::protected_function>()) {
                                if (auto r = fn.as<sol::protected_function>()(tr); r.valid())
                                    return r.get<core::math::Vector3>();
                            }
                        }
                        return std::nullopt;
                    };
                    const auto from = posOf("pos_from", "tracker_from");
                    const auto to = posOf("pos_to", "tracker_to");
                    const bool wantTrace = params["trace"].valid() && params["trace"] != sol::lua_nil;
                    if (!from || !to) {
                        if (wantTrace) {
                            sol::table trace = l.create_table();
                            if (to) trace[1] = *to;
                            params["trace"] = trace;
                        }
                        return false;
                    }
                    // allow_entry: real quad_field only consults this when `from` is off-mesh (see
                    // NavField::testWalkability). Defaults to true (permissive) to match sol2's own
                    // default for a bool field the caller omitted — every real caller sets it
                    // explicitly either way.
                    bool allowEntry = true;
                    if (sol::object ae = params["allow_entry"]; ae.get_type() == sol::type::boolean)
                        allowEntry = ae.as<bool>();
                    const auto result = s_navField.testWalkability(*from, *to, allowEntry);
                    if (wantTrace) {
                        sol::table trace = l.create_table();
                        trace[1] = result.tracePos;
                        params["trace"] = trace;
                    }
                    return result.blocked;
                };
                mt["set_draw_state"]                  = [](sol::variadic_args) {};
                // setup(setup_data{quad_grid_size,sector_grid_size}, clbk): NavigationManager:
                // set_load_data initialises the quad field's grid before loading the graph. We only
                // need quad_grid_size — load_nav_data's room borders and door X/Y arrive divided by
                // it (grid-quantized on disk) and must be scaled back to world units. The clbk is a
                // runtime event sink (add_nav_seg_neighbours etc.) not fired at setup — a no-op.
                mt["setup"]                           = [](sol::variadic_args va) {
                    navSys().setGridSize(1.f);
                    if (va.size() >= 2 && va[1].is<sol::table>()) {
                        if (sol::object g = va[1].as<sol::table>()["quad_grid_size"]; g.get_type() == sol::type::number)
                            navSys().setGridSize(static_cast<float>(g.as<double>()));
                    }
                    if (navSys().gridSize() == 0.f) navSys().setGridSize(1.f);
                };
                // load_nav_data(engine_data, continent, offset, rot): the REAL nav-graph handoff —
                // NavigationManager:_send_nav_field_to_engine calls THIS, not set_navfield (an
                // earlier stale reading of navigationmanager.lua treated set_navfield as the live
                // path and load_nav_data as dead; it's the other way around).
                //
                // engine_data does NOT hand us a pre-baked segment graph. It gives raw geometry:
                //   quad_borders_x_pos/x_neg/y_pos/y_neg[i]  — room i's AABB (parallel arrays, 1-based)
                //   door_low_pos/door_high_pos[i]            — door i's two corner positions
                //   door_low_quads/door_high_quads[i]        — the two room indices door i connects
                //   visibility_groups[g] = { quads = {room indices...}, ... }
                //   segments[s] = { unique_id (numeric string), position, vis_groups = {vg indices...} }
                // A room's segment is resolved room -> vis_group (visibility_groups[g].quads contains
                // the room) -> segment (segments[s].vis_groups contains that vis_group). WE are the
                // ones who must turn door-room-pairs into segment adjacency: NavigationManager pulls
                // it back out per segment via nav_segment_neighbours(id) in its own
                // _resolve_segment_neighbours(), which is what its Lua-side coarse search runs on.
                mt["load_nav_data"]                   = [](sol::variadic_args va) {
                    navSys().clearLinks(); s_navLinkObjects.clear();   // see clear_all: links are per-topology
                    s_navDoors.clear();
                    s_navContinent.clear();
                    clearAllScriptData();
                    s_navField.clear();
                    navSys().setFirstSegment(0);
                    if (va.size() < 2 || !va[1].is<sol::table>()) return;
                    if (va.size() >= 3 && va[2].is<std::string>())
                        s_navContinent = va[2].as<std::string>();
                    sol::table ed = va[1].as<sol::table>();
                    auto toU64 = [](const sol::object& o) -> uint64_t {
                        if (o.is<uint64_t>()) return o.as<uint64_t>();
                        if (o.get_type() == sol::type::number) return (uint64_t)o.as<double>();
                        if (o.is<std::string>()) { try { return std::stoull(o.as<std::string>()); } catch (...) {} }
                        return 0;
                    };
                    auto arrTable = [&](const char* key) -> sol::object {
                        sol::object o = ed[key];
                        return o.is<sol::table>() ? o : sol::lua_nil;
                    };

                    // Rooms: quad_borders_* are parallel 1-based arrays, one entry per room.
                    sol::object xPosObj = arrTable("quad_borders_x_pos");
                    sol::object xNegObj = arrTable("quad_borders_x_neg");
                    sol::object yPosObj = arrTable("quad_borders_y_pos");
                    sol::object yNegObj = arrTable("quad_borders_y_neg");
                    std::vector<world::navigation::NavRoom> rooms;
                    // Per-corner floor heights (world Z, NOT grid-scaled — matches door.pos.z,
                    // which the save path also leaves untouched). quad_field's find_nav_segment
                    // bilinear-interpolates these 4 corners and requires
                    // the result within 150 units of the query pos.z, which is how it tells rooms on
                    // different floors of the same building apart despite an identical XY footprint.
                    sol::object hXpYpObj = arrTable("quad_heights_xp_yp");
                    sol::object hXpYnObj = arrTable("quad_heights_xp_yn");
                    sol::object hXnYpObj = arrTable("quad_heights_xn_yp");
                    sol::object hXnYnObj = arrTable("quad_heights_xn_yn");
                    if (xPosObj.valid() && xNegObj.valid() && yPosObj.valid() && yNegObj.valid()) {
                        sol::table xPos = xPosObj.as<sol::table>(), xNeg = xNegObj.as<sol::table>();
                        sol::table yPos = yPosObj.as<sol::table>(), yNeg = yNegObj.as<sol::table>();
                        sol::table hXpYp = hXpYpObj.is<sol::table>() ? hXpYpObj.as<sol::table>() : sol::table();
                        sol::table hXpYn = hXpYnObj.is<sol::table>() ? hXpYnObj.as<sol::table>() : sol::table();
                        sol::table hXnYp = hXnYpObj.is<sol::table>() ? hXnYpObj.as<sol::table>() : sol::table();
                        sol::table hXnYn = hXnYnObj.is<sol::table>() ? hXnYnObj.as<sol::table>() : sol::table();
                        const size_t n = xPos.size();
                        rooms.resize(n);
                        for (size_t i = 1; i <= n; ++i) {
                            world::navigation::NavRoom& r = rooms[i - 1];
                            // Grid-quantized on disk (NavigationManager divides by grid_size when
                            // saving) — scale back to world units.
                            r.xPos = xPos[i].get_or(0.0f) * navSys().gridSize();
                            r.xNeg = xNeg[i].get_or(0.0f) * navSys().gridSize();
                            r.yPos = yPos[i].get_or(0.0f) * navSys().gridSize();
                            r.yNeg = yNeg[i].get_or(0.0f) * navSys().gridSize();
                            r.segment = 0;  // resolved below via vis_group -> segment
                            if (hXpYp.valid()) r.heightXpYp = hXpYp[i].get_or(0.0f);
                            if (hXpYn.valid()) r.heightXpYn = hXpYn[i].get_or(0.0f);
                            if (hXnYp.valid()) r.heightXnYp = hXnYp[i].get_or(0.0f);
                            if (hXnYn.valid()) r.heightXnYn = hXnYn[i].get_or(0.0f);
                        }
                    }

                    // quad(room) index -> vis_group index, from visibility_groups[g].quads.
                    std::unordered_map<uint64_t, uint64_t> quadVisGroup;
                    if (sol::object vgObj = ed["visibility_groups"]; vgObj.is<sol::table>()) {
                        for (auto& kv : vgObj.as<sol::table>()) {
                            if (!kv.second.is<sol::table>()) continue;
                            sol::object quadsObj = kv.second.as<sol::table>()["quads"];
                            if (!quadsObj.is<sol::table>()) continue;
                            const uint64_t vg = toU64(kv.first);
                            for (auto& qkv : quadsObj.as<sol::table>()) quadVisGroup[toU64(qkv.second)] = vg;
                        }
                    }

                    // vis_group index -> segment id, from segments[s].vis_groups. Segment ids arrive
                    // as unique_id (already tostring'd by NavigationManager:_send_nav_field_to_engine).
                    std::unordered_map<uint64_t, uint64_t> visGroupSeg;
                    if (sol::object segsObj = ed["segments"]; segsObj.is<sol::table>()) {
                        for (auto& kv : segsObj.as<sol::table>()) {
                            if (!kv.second.is<sol::table>()) continue;
                            sol::table seg = kv.second.as<sol::table>();
                            const uint64_t id = toU64(seg["unique_id"]);
                            if (id == 0) continue;
                            if (navSys().firstSegment() == 0 || id < navSys().firstSegment()) navSys().setFirstSegment(id);
                            world::navigation::NavSegment ns{ id };
                            if (sol::object posObj = seg["position"]; posObj.is<core::math::Vector3>())
                                ns.pos = posObj.as<core::math::Vector3>();
                            s_navField.upsertSegment(ns);
                            if (sol::object vgsObj = seg["vis_groups"]; vgsObj.is<sol::table>())
                                for (auto& vkv : vgsObj.as<sol::table>()) visGroupSeg[toU64(vkv.second)] = id;
                        }
                    }

                    // Resolve each room's segment: room -> vis_group -> segment.
                    for (size_t i = 1; i <= rooms.size(); ++i) {
                        const auto vgIt = quadVisGroup.find(i);
                        if (vgIt == quadVisGroup.end()) continue;
                        const auto segIt = visGroupSeg.find(vgIt->second);
                        if (segIt == visGroupSeg.end()) continue;
                        rooms[i - 1].segment = segIt->second;
                    }
                    s_navField.setRooms(rooms);
                    // setRooms assigns deterministic one-based NavRoomIds in array order to every
                    // room here (all still id==0 above, never explicitly set) — so room[i-1]'s
                    // assigned id is exactly i, the same 1-based index door_low_quads/door_high_quads
                    // reference. Read the ids back rather than assuming that mapping in the door loop
                    // below, so the door topology always matches what NavField actually stored even
                    // if setRooms' assignment policy ever changes.
                    const auto& loadedRooms = s_navField.rooms();

                    // Doors: each connects two ROOMS (door_low_quads/door_high_quads, 1-based Lua
                    // indices into the room array). Build one NavDoor per accepted entry for the topology-aware
                    // detailed search (findDetailedPath/testWalkability), AND derive the existing
                    // flat segment-neighbour map from the SAME accepted doors — never a separately
                    // filtered set — so the coarse (Lua-facing nav_segment_neighbours) and detailed
                    // (room-graph) topologies can never disagree about which crossings exist.
                    std::vector<world::navigation::NavDoor> doors;
                    // How many accepted doors actually joined two DIFFERENT segments. Doors can
                    // parse perfectly and still leave the coarse graph in pieces if almost all of
                    // them are interior to one segment, so count the ones that carry an edge.
                    std::size_t crossSegmentDoors = 0;
                    sol::object dlpObj = ed["door_low_pos"], dhpObj = ed["door_high_pos"];
                    sol::object dlqObj = ed["door_low_quads"], dhqObj = ed["door_high_quads"];
                    if (dlpObj.is<sol::table>() && dhpObj.is<sol::table>() &&
                        dlqObj.is<sol::table>() && dhqObj.is<sol::table>()) {
                        sol::table dlp = dlpObj.as<sol::table>(), dhp = dhpObj.as<sol::table>();
                        sol::table dlq = dlqObj.as<sol::table>(), dhq = dhqObj.as<sol::table>();
                        const size_t nDoors = dlp.size();
                        doors.reserve(nDoors);
                        for (size_t i = 1; i <= nDoors; ++i) {
                            sol::object p1o = dlp[i], p2o = dhp[i];
                            if (!p1o.is<core::math::Vector3>() || !p2o.is<core::math::Vector3>()) continue;
                            const uint64_t room1 = toU64(dlq[i]), room2 = toU64(dhq[i]);
                            if (room1 == 0 || room2 == 0 ||
                                room1 > loadedRooms.size() || room2 > loadedRooms.size()) continue;
                            // Door X/Y is grid-quantized like the room borders above; Z is stored in
                            // world units already (NavigationManager only divides .x/.y when saving).
                            core::math::Vector3 p1 = p1o.as<core::math::Vector3>();
                            core::math::Vector3 p2 = p2o.as<core::math::Vector3>();
                            p1.x *= navSys().gridSize(); p1.y *= navSys().gridSize();
                            p2.x *= navSys().gridSize(); p2.y *= navSys().gridSize();
                            const world::navigation::NavRoomId lowId = loadedRooms[room1 - 1].id;
                            const world::navigation::NavRoomId highId = loadedRooms[room2 - 1].id;
                            doors.push_back(world::navigation::NavDoor{ lowId, highId, p1, p2 });

                            // Coarse segment adjacency, derived from this exact accepted door.
                            const uint64_t seg1 = loadedRooms[room1 - 1].segment;
                            const uint64_t seg2 = loadedRooms[room2 - 1].segment;
                            if (seg1 == 0 || seg2 == 0 || seg1 == seg2) continue;
                            const core::math::Vector3 mid = (p1 + p2) * 0.5f;
                            world::navigation::NavSegment e1{ seg1 };
                            e1.neighbourDoors[seg2].push_back(mid);
                            e1.neighbourDoor[seg2] = mid;
                            world::navigation::NavSegment e2{ seg2 };
                            e2.neighbourDoors[seg1].push_back(mid);
                            e2.neighbourDoor[seg1] = mid;
                            s_navField.upsertSegment(e1);
                            s_navField.upsertSegment(e2);
                            ++crossSegmentDoors;
                        }
                    }
                    const size_t doorCount = doors.size();
                    s_navDoors = std::move(doors);
                    s_navField.setDoors(s_navDoors);
                    // Coarse-graph health, printed at load. "333 rooms, 548 doors" only says the
                    // arrays parsed; it cannot distinguish a working field from one where the
                    // room -> vis_group -> segment resolution silently left rooms at segment 0, or
                    // where the segment graph came out as disconnected islands. Both look identical
                    // at load and only surface later as an AI that accepts an objective and never
                    // moves, so measure them here where the answer is cheap:
                    //   - a room at segment 0 has no segment identity at all: isPositionOffMesh
                    //     reports it off-mesh (hasSegment(0) is false), so a tracker there is lost
                    //     and NavTracker:nav_segment falls through to the fallback segment -- an
                    //     objective aimed at that room then travels somewhere else entirely.
                    //   - the largest connected component bounds what ANY coarse search can reach.
                    //     Short of "all segments", part of the level is unreachable no matter what
                    //     the detailed search does.
                    std::size_t roomsWithoutSegment = 0;
                    std::unordered_set<std::uint64_t> segs;
                    for (const auto& r : s_navField.rooms()) {
                        if (r.segment == 0) ++roomsWithoutSegment; else segs.insert(r.segment);
                    }
                    std::size_t isolated = 0, largestComponent = 0;
                    std::vector<std::size_t> componentSizes;
                    std::unordered_set<std::uint64_t> seen;
                    for (const std::uint64_t start : segs) {
                        if (s_navField.neighbourDoorsOf(start).empty()) ++isolated;
                        if (!seen.insert(start).second) continue;
                        std::size_t componentSize = 0;
                        std::vector<std::uint64_t> stack{start};
                        while (!stack.empty()) {
                            const std::uint64_t cur = stack.back();
                            stack.pop_back();
                            ++componentSize;
                            for (const auto& neighbour : s_navField.neighbourDoorsOf(cur))
                                if (segs.count(neighbour.first) && seen.insert(neighbour.first).second)
                                    stack.push_back(neighbour.first);
                        }
                        componentSizes.push_back(componentSize);
                        largestComponent = std::max(largestComponent, componentSize);
                    }
                    std::sort(componentSizes.begin(), componentSizes.end(), std::greater<>{});
                    std::printf("[nav] load_nav_data: %zu rooms, %zu doors (%zu cross-segment), "
                                "fallback seg=%llu | %zu segments, %zu rooms with NO segment, "
                                "%zu isolated, largest connected component %zu/%zu",
                                rooms.size(), doorCount, crossSegmentDoors,
                                (unsigned long long)navSys().firstSegment(),
                                segs.size(), roomsWithoutSegment, isolated,
                                largestComponent, segs.size());
                    // Component sizes, largest first. "24 1 1 1 ..." (many singletons) and
                    // "24 10 9" (a few big islands) are different bugs: the first says individual
                    // segments never got a door edge, the second says whole regions are joined only
                    // by something other than doors -- nav links, which the Lua side adds later and
                    // this count deliberately does not see.
                    std::printf(" | seg components:");
                    for (const std::size_t size : componentSizes) std::printf(" %zu", size);
                    // The ROOM graph is the one findDetailedPath searches. A "no route" between two
                    // rooms means precisely that they fell in different entries of this list, so it
                    // is the number that decides whether a failing search is a topology problem or
                    // a filter problem. Printed after the segment figures because the two can
                    // disagree: segments can look fragmented while the rooms under them are fine.
                    const auto roomComponents = s_navField.roomComponentSizes();
                    std::printf(" | room components (%zu):", roomComponents.size());
                    for (std::size_t i = 0; i < roomComponents.size() && i < 12; ++i)
                        std::printf(" %zu", roomComponents[i]);
                    if (roomComponents.size() > 12) std::printf(" ...");
                    std::printf("\n");
                };
                // nav_segment_position(id): the stored centre of that segment (ORIGIN if unknown).
                // id arrives as the string key (see find_nav_segment) but tolerate a number too.
                mt["nav_segment_position"]            = [](sol::this_state ts2, sol::variadic_args va) -> core::math::Vector3 {
                    uint64_t id = 0;
                    if (va.size() >= 2) {
                        if (va[1].is<std::string>()) { try { id = std::stoull(va[1].as<std::string>()); } catch (...) {} }
                        else if (va[1].get_type() == sol::type::number) id = static_cast<uint64_t>(va[1].as<double>());
                    }
                    (void)ts2;
                    return id != 0 ? s_navField.segmentPosition(id) : core::math::Vector3{};
                };
                // set_navfield(self, send_data, clbk): NOT the call the real game makes
                // (NavigationManager:_send_nav_field_to_engine calls
                // load_nav_data, above — this binding predates that finding and is kept only in case
                // some other code path still reaches for the set_navfield name). Parses the same
                // shape load_nav_data ends up with internally, so if it's ever hit it still leaves
                // NavField in a working state.
                mt["set_navfield"]                    = [](sol::variadic_args va) {
                    s_navDoors.clear();
                    s_navContinent.clear();
                    clearAllScriptData();
                    s_navField.clear();
                    navSys().setFirstSegment(0);
                    if (va.size() < 2 || !va[1].is<sol::table>()) return;
                    sol::table sd = va[1].as<sol::table>();
                    // Tolerant numeric conversion: nav_segment/vis_group ids are usually integers, but
                    // some levels key them with strings/Idstrings. Never call as<double>() on a
                    // non-number (sol throws "expected number, received string"); fall back to 0.
                    auto toU64 = [](const sol::object& o) -> uint64_t {
                        if (o.is<uint64_t>()) return o.as<uint64_t>();
                        if (o.get_type() == sol::type::number) return (uint64_t)o.as<double>();
                        return 0;
                    };
                    // Strict variant for values used as ROOM IDENTITY (room table keys, door["rooms"]
                    // endpoints) rather than as plain lookup ids: toU64's "fall back to 0" is safe for
                    // things like a segment/vis_group id (0 there just means "no match" and the code
                    // already treats 0 as invalid), but room/door keys get inserted into roomSeg and
                    // compared for equality against EACH OTHER — silently aliasing every unresolved key
                    // (a non-numeric string, an Idstring, etc.) to the same 0 would let two unrelated
                    // rooms/doors spuriously "resolve" to one another. Returns nullopt instead so
                    // callers can skip the room/door outright rather than risk a false connection.
                    auto toU64Key = [](const sol::object& o) -> std::optional<uint64_t> {
                        if (o.is<uint64_t>()) return o.as<uint64_t>();
                        if (o.get_type() == sol::type::number) return (uint64_t)o.as<double>();
                        if (o.is<std::string>()) {
                            try { return std::stoull(o.as<std::string>()); } catch (...) {}
                        }
                        return std::nullopt;
                    };
                    // A room's nav_segment isn't stored on the room directly — it's resolved through
                    // the room's vis_group: visibility_groups[room.vis_group].seg. Build that map first.
                    std::unordered_map<uint64_t, uint64_t> visGroupSeg;
                    sol::object vgObj = sd["visibility_groups"];
                    if (vgObj.is<sol::table>()) {
                        for (auto& kv : vgObj.as<sol::table>()) {
                            if (!kv.second.is<sol::table>()) continue;
                            sol::table vg = kv.second.as<sol::table>();
                            sol::object seg = vg["seg"];
                            if (seg.valid()) visGroupSeg[toU64(kv.first)] = toU64(seg);
                        }
                    }
                    std::vector<world::navigation::NavRoom> rooms;
                    // Room index (the Lua array key) -> resolved segment, needed below to turn each
                    // door's room pair into both a NavDoor and a segment-to-segment graph edge. The
                    // room's NavRoomId is set explicitly to its Lua key (not left at the setRooms
                    // auto-assign default) so it is stable and independent of sol2's table iteration
                    // order — door["rooms"] references these same Lua keys, and getting the id
                    // wrong here would silently wire a door to the wrong room.
                    std::unordered_map<uint64_t, uint64_t> roomSeg;
                    sol::object roomsObj = sd["rooms"];
                    if (roomsObj.is<sol::table>()) {
                        for (auto& kv : roomsObj.as<sol::table>()) {
                            if (!kv.second.is<sol::table>()) continue;
                            sol::table room = kv.second.as<sol::table>();
                            sol::object bObj = room["borders"];
                            if (!bObj.is<sol::table>()) continue;
                            sol::table b = bObj.as<sol::table>();
                            world::navigation::NavRoom nr{};
                            nr.xNeg = b["x_neg"].get_or(0.0f);
                            nr.xPos = b["x_pos"].get_or(0.0f);
                            nr.yNeg = b["y_neg"].get_or(0.0f);
                            nr.yPos = b["y_pos"].get_or(0.0f);
                            // The room's FLOOR, as the four corner heights the whole nav field is
                            // interpolated from — set_navfield reads
                            // "height" {xp_yp, xp_yn, xn_yp, xn_yn} right next to "borders", and
                            // NavigationManager:send_nav_field_to_engine builds exactly that table
                            // (navigationmanager.lua:342-347). Unlike borders, these are raw world
                            // Z values — the Lua side scales only x/y by grid_size.
                            //
                            // Leaving them at 0 (what this parser used to do) put EVERY room's floor
                            // at z == 0, so findRoomId's "|floor - pos.z| < 150" test measured each
                            // position against the world origin instead of against the ground under
                            // it. On a level whose floor sits around z 140-160 that lands right on
                            // the tolerance boundary: a position resolved to a room or went
                            // off-mesh depending on a few centimetres, snap points landed at z == 0
                            // below the floor, and rooms stacked on different storeys became
                            // indistinguishable (all reporting the same |dz| = |pos.z|). Every
                            // downstream nav answer inherited that — an off-mesh start room made
                            // findDetailedPath fail closed, which is the silent `advance_path
                            // failed` behind escorted hostages dropping and scripted AI never
                            // walking.
                            if (sol::object hObj = room["height"]; hObj.is<sol::table>()) {
                                sol::table h = hObj.as<sol::table>();
                                nr.heightXpYp = h["xp_yp"].get_or(0.0f);
                                nr.heightXpYn = h["xp_yn"].get_or(0.0f);
                                nr.heightXnYp = h["xn_yp"].get_or(0.0f);
                                nr.heightXnYn = h["xn_yn"].get_or(0.0f);
                            }
                            sol::object segObj = room["segment"];
                            if (segObj.valid()) {
                                nr.segment = toU64(segObj);
                            } else {
                                sol::object vgo = room["vis_group"];
                                auto it = vgo.valid() ? visGroupSeg.find(toU64(vgo)) : visGroupSeg.end();
                                if (it == visGroupSeg.end()) continue;  // can't resolve a segment
                                nr.segment = it->second;
                            }
                            const auto roomKeyOpt = toU64Key(kv.first);
                            // A key that doesn't resolve to a number at all (non-numeric string,
                            // Idstring, etc.) must never alias into roomSeg under a shared fallback
                            // value — that would let two unrelated rooms spuriously "resolve" to the
                            // same slot and let a door between them wire to the wrong room pair.
                            // Skip the room entirely rather than load it with an ambiguous identity.
                            if (!roomKeyOpt) continue;
                            const uint64_t roomKey = *roomKeyOpt;
                            // A room key of literal 0 can't be a valid explicit NavRoomId (0 means
                            // "unassigned" — setRooms would silently auto-reassign it) and must not
                            // share the same roomSeg slot every OTHER key-0 room or unresolved key
                            // would otherwise alias into — the room still loads (rooms/segments still
                            // work standalone) but is deliberately left out of roomSeg, so it can
                            // never become a door endpoint below.
                            if (roomKey != 0) {
                                nr.id = static_cast<world::navigation::NavRoomId>(roomKey);
                                roomSeg[roomKey] = nr.segment;
                            }
                            rooms.push_back(nr);
                        }
                    }
                    s_navField.setRooms(std::move(rooms));
                    // Segment centres, and the fallback segment for positions outside every room:
                    // the lowest nav_segment id, which always has an area.
                    sol::object segsObj = sd["nav_segments"];
                    if (segsObj.is<sol::table>()) {
                        for (auto& kv : segsObj.as<sol::table>()) {
                            const uint64_t id = toU64(kv.first);
                            if (id == 0) continue;
                            if (navSys().firstSegment() == 0 || id < navSys().firstSegment()) navSys().setFirstSegment(id);
                            world::navigation::NavSegment seg{ id };
                            if (kv.second.is<sol::table>()) {
                                sol::object posObj = kv.second.as<sol::table>()["pos"];
                                if (posObj.is<core::math::Vector3>()) seg.pos = posObj.as<core::math::Vector3>();
                            }
                            s_navField.upsertSegment(seg);
                        }
                    }
                    // Doors: this stale/compatibility shape's ONLY source of room-to-room
                    // connectivity is an explicit door["rooms"] = {r1, r2} pair naming two room
                    // keys — never inferred from touching/overlapping room AABBs. Build one NavDoor
                    // per accepted entry (topology-aware detailed search) and derive the coarse
                    // segment-neighbour map from that SAME accepted set, exactly like load_nav_data,
                    // so the two topologies cannot disagree.
                    std::vector<world::navigation::NavDoor> doors;
                    sol::object doorsObj = sd["doors"];
                    if (doorsObj.is<sol::table>()) {
                        for (auto& kv : doorsObj.as<sol::table>()) {
                            if (!kv.second.is<sol::table>()) continue;
                            sol::table door = kv.second.as<sol::table>();
                            sol::object posObj = door["pos"], pos1Obj = door["pos1"], roomsField = door["rooms"];
                            if (!posObj.is<core::math::Vector3>() || !pos1Obj.is<core::math::Vector3>()) continue;
                            if (!roomsField.is<sol::table>()) continue;
                            sol::table dr = roomsField.as<sol::table>();
                            sol::object r1 = dr[1], r2 = dr[2];
                            if (!r1.valid() || !r2.valid()) continue;
                            // Strict key resolution (toU64Key, not toU64): a door key that fails to
                            // parse as a number must never fall back to a shared 0 and risk aliasing
                            // onto whatever room happens to occupy roomSeg[0] — skip the door outright.
                            const auto r1KeyOpt = toU64Key(r1), r2KeyOpt = toU64Key(r2);
                            if (!r1KeyOpt || !r2KeyOpt) continue;
                            const uint64_t r1Key = *r1KeyOpt, r2Key = *r2KeyOpt;
                            const auto s1 = roomSeg.find(r1Key);
                            const auto s2 = roomSeg.find(r2Key);
                            // Both room keys must resolve to an explicit room this door table
                            // itself named — an unresolved key is never treated as "connected
                            // anyway because the boxes touch".
                            if (s1 == roomSeg.end() || s2 == roomSeg.end()) continue;
                            const core::math::Vector3 p1 = posObj.as<core::math::Vector3>();
                            const core::math::Vector3 p2 = pos1Obj.as<core::math::Vector3>();
                            doors.push_back(world::navigation::NavDoor{
                                static_cast<world::navigation::NavRoomId>(r1Key),
                                static_cast<world::navigation::NavRoomId>(r2Key), p1, p2 });
                            if (s1->second == s2->second) continue;  // same-segment door: no coarse edge needed
                            const core::math::Vector3 mid = (p1 + p2) * 0.5f;
                            world::navigation::NavSegment e1{ s1->second };
                            e1.neighbourDoors[s2->second].push_back(mid);
                            e1.neighbourDoor[s2->second] = mid;
                            world::navigation::NavSegment e2{ s2->second };
                            e2.neighbourDoors[s1->second].push_back(mid);
                            e2.neighbourDoor[s1->second] = mid;
                            s_navField.upsertSegment(e1);
                            s_navField.upsertSegment(e2);
                        }
                    }
                    const size_t doorCount = doors.size();
                    s_navDoors = std::move(doors);
                    s_navField.setDoors(s_navDoors);
                    // Room count and the loaded floor-height range alongside the door count: a nav
                    // field that parsed but came out with every floor at 0 is indistinguishable
                    // from a correct one until an AI fails to path, so print enough to tell them
                    // apart at load time.
                    float zMin = 0.f, zMax = 0.f;
                    bool haveZ = false;
                    for (const auto& r : s_navField.rooms()) {
                        for (const float z : {r.heightXpYp, r.heightXpYn, r.heightXnYp, r.heightXnYn}) {
                            if (!haveZ) { zMin = zMax = z; haveZ = true; }
                            else { zMin = std::min(zMin, z); zMax = std::max(zMax, z); }
                        }
                    }
                    std::printf("[nav] set_navfield: %zu rooms, %zu doors, floor z %.1f..%.1f, fallback seg=%llu\n",
                                s_navField.rooms().size(), doorCount, zMin, zMax,
                                (unsigned long long)navSys().firstSegment());
                };
                // set_nav_link_filter(flags): installs an ORDERED ARRAY of flag-name strings,
                // index = bit position, wholesale replacing whatever was installed before. A
                // non-string entry becomes an empty string (silent substitution, no error) rather
                // than being skipped, so later indices don't shift.
                mt["set_nav_link_filter"] = [](sol::variadic_args va) {
                    s_navLinkFilter.clear();
                    if (va.size() < 2 || !va[1].is<sol::table>()) return;
                    sol::table flags = va[1].as<sol::table>();
                    // Clamp BEFORE building the vector, not just via NavLinkFilter::install's own
                    // clamp-on-install: a Lua-supplied flags array reporting >=64 entries must not
                    // even drive an allocation/loop of that length here (Fix-round-2, final review
                    // Fix 3 -- the original bug was `1ull << i`/`1ll << i` with i >= 64, undefined
                    // behavior reachable directly from untrusted Lua input, plus an unbounded
                    // allocation from a Lua-controlled table length).
                    const std::size_t n = std::min<std::size_t>(flags.size(), 64);
                    std::vector<std::string> names(n);
                    for (std::size_t i = 1; i <= n; ++i) {
                        sol::object v = flags[i];
                        names[i - 1] = v.is<std::string>() ? v.as<std::string>() : std::string();
                    }
                    s_navLinkFilter.install(std::move(names));
                };
                // set_nav_segment_blocked_filter(self, id, access_filter): writes the segment's
                // per-access-type blocked bitmask (is_nav_segment_blocked above). 0 clears it.
                // Independent of set_nav_segment_enabled.
                mt["set_nav_segment_blocked_filter"]  = [](sol::variadic_args va) {
                    if (va.size() >= 3 && va[2].get_type() == sol::type::number) {
                        const uint64_t id = toSegId(va[1]);
                        s_navField.setSegmentBlockedMask(id, static_cast<uint64_t>(va[2].as<double>()));
                    }
                };
                mt["set_nav_segment_enabled"]         = [](sol::variadic_args va) {
                    if (va.size() >= 3 && va[1].get_type() == sol::type::number) {
                        const uint64_t id = static_cast<uint64_t>(va[1].as<double>());
                        s_navField.setSegmentEnabled(id, va[2].get_type() != sol::type::boolean || va[2].as<bool>());
                    }
                };
                // add_nav_link(start_pos, end_pos, data, access, chance, id): an anim nav link the
                // mission registers (ElementSpecialObjective). The object fields match the contract
                // field-for-field. Method set: start_position, end_position, script_data,
                // set_delay_time, delay_time, start_nav_segment, end_nav_segment, check_access,
                // is_obstructed — no alive/delete/set_delete_callback (a previous stub invented
                // those but they are not part of the object).
                mt["add_nav_link"]                    = [](sol::this_state ts2, sol::variadic_args va) -> sol::table {
                    using core::math::Vector3;
                    const Vector3 startPos = va.size() >= 2 && va[1].is<Vector3>() ? va[1].as<Vector3>() : Vector3();
                    const Vector3 endPos   = va.size() >= 3 && va[2].is<Vector3>() ? va[2].as<Vector3>() : Vector3();
                    // data = {element = element} (4th Lua arg, va[3] since va[0] is self): stashed
                    // so script_data() can hand it back. NavigationManager:_sort_nav_segs_after_pos
                    // walks disabled_neighbours' nav links calling is_obstructed()/delay_time()/
                    // check_access() before ever consulting the anim system, then (once past those)
                    // script_data().element:nav_link_end_pos() — every one of those three methods
                    // was missing from an earlier stub, so ANY level with an anim nav link
                    // (locked/timed door, ladder, vent) crashed pathfinding's update every frame the
                    // moment a cop tried to route through/near it.
                    sol::object data = sol::lua_nil;
                    if (va.size() >= 4)
                        data = va[3];
                    // access: PetrolEngine deliberately diverges from a raw bit copy of the
                    // Lua double into a QWORD; all other mask-boundary points in this file
                    // (convert_nav_link_flag_to_bitmask, convert_access_filter_to_number,
                    // access_filter_union/intersection, check_access_bitmask) work with numbers.
                    // This divergence is load-bearing: a bit cast here made mask arithmetic
                    // meaningless when findDetailedPath began reading the link's access.
                    const uint64_t access = va.size() >= 5 && va[4].get_type() == sol::type::number
                        ? static_cast<uint64_t>(va[4].as<double>()) : 0ull;
                    // chance (va[5]). Quantised with the same two clamps: the roll in the
                    // link filter treats 0 as "never passable" and 255 as "always", so a nonzero
                    // chance must never round down to 0 and a chance below 1 must never round up to
                    // 255. Omitted by the caller => 255 (always), which is how every link behaved
                    // before the roll was implemented.
                    std::uint8_t chance = 255;
                    if (va.size() >= 6 && va[5].get_type() == sol::type::number) {
                        const float p = static_cast<float>(va[5].as<double>());
                        int b = static_cast<int>(255.f * p);
                        const auto low = static_cast<std::uint8_t>(b);
                        if (low == 0 && p != 0.f)        b = 1;
                        else if (low == 0xFF && p != 1.f) b = 0xFE;
                        chance = static_cast<std::uint8_t>(b);
                    }
                    // id: the ONLY key remove_nav_link uses, and the replace-existing-slot search key.
                    const int64_t id = va.size() >= 7 && va[6].get_type() == sol::type::number
                        ? static_cast<int64_t>(va[6].as<double>()) : 0;

                    world::navigation::NavigationSystem::LinkRecord rec;
                    rec.startPos = startPos;
                    rec.endPos = endPos;
                    rec.startSeg = findNavSegOrFallback(startPos);
                    rec.endSeg = findNavSegOrFallback(endPos);
                    rec.access = access;
                    rec.chance = chance;
                    navSys().upsertLink(id, rec);

                    sol::table nl = sol::state_view(ts2).create_table();
                    nl.set_function("start_position", [startPos]() { return startPos; });
                    nl.set_function("end_position",   [endPos]() { return endPos; });
                    nl.set_function("start_nav_segment", [seg = rec.startSeg]() { return std::to_string(seg); });
                    nl.set_function("end_nav_segment",   [seg = rec.endSeg]() { return std::to_string(seg); });
                    nl.set_function("script_data",       [data]() { return data; });
                    // delay_time/set_delay_time: trivial stored-float accessors — read/write the
                    // live entry, not a snapshot.
                    nl.set_function("delay_time", [id]() -> float {
                        const auto* l = navSys().link(id);
                        return l != nullptr ? l->delayTime : 0.f;
                    });
                    nl.set_function("set_delay_time", [id](sol::table, sol::variadic_args sva) {
                        if (sva.size() < 1 || sva[0].get_type() != sol::type::number) return;
                        if (auto* l = navSys().link(id); l != nullptr)
                            l->delayTime = sva[0].as<float>();
                    });
                    // check_access(required, forbidden):
                    // (access & forbidden) == 0 && (required & access) == required. Leading
                    // `sol::table` consumes colon-call self (matches makeNavTracker's convention
                    // above), so cva[0]/[1] are the real required/forbidden args, not self.
                    nl.set_function("check_access", [id](sol::table, sol::variadic_args cva) -> bool {
                        const auto* l = navSys().link(id);
                        if (l == nullptr) return true;
                        // Численная конвенция, парная к add_nav_link выше — см. его комментарий.
                        const uint64_t required  = cva.size() >= 1 && cva[0].get_type() == sol::type::number
                            ? static_cast<uint64_t>(cva[0].as<double>()) : 0ull;
                        const uint64_t forbidden = cva.size() >= 2 && cva[1].get_type() == sol::type::number
                            ? static_cast<uint64_t>(cva[1].as<double>()) : 0ull;
                        const uint64_t a = l->access;
                        return (a & forbidden) == 0 && (required & a) == required;
                    });
                    // is_obstructed(): true iff either endpoint ROOM is in its segment's blocked-room
                    // set. The original re-resolved each endpoint segment's identity in quad_field's
                    // spatial index and reported obstructed iff either was replaced/removed (which only
                    // happens via split_for_obstacle cutting an obstacle through it). We have no live
                    // segment-removal path (add_obstacle/split_for_obstacle are stubs below), so this
                    // reads real NavField state rather than a hardcoded value, and will start
                    // reporting true automatically once segment removal is implemented.
                    // This used to ask whether either endpoint SEGMENT had vanished from
                    // hasSegment(), which was the shape of the old whole-segment obstacle model;
                    // obstacles now block rooms, so ask about the rooms.
                    nl.set_function("is_obstructed", [id]() -> bool {
                        return s_navField.isNavLinkObstructed(id);
                    });
                    // alive(): CoreCode's global alive() is called on every non-Vector3 path entry
                    // before it is used — CopBrain:clbk_pathing_results discards the WHOLE path
                    // when it reads false ("dead nav_link"), and CopActionWalk checks it again at
                    // init and before consuming the link's delay. Without this the link objects we
                    // now put into paths would throw every route away again. A link is alive while
                    // it is still registered; remove_nav_link drops the entry.
                    nl.set_function("alive", [id]() -> bool { return navSys().hasLink(id); });
                    // Attach the finished object; NavigationSystem::upsertLink already mirrored
                    // the C++ side into NavField above.
                    s_navLinkObjects[id] = nl;
                    return nl;
                };
                // remove_nav_link(id): find by id, destroy, swap-remove. Our map's erase-by-id
                // gives the identical create/replace/remove
                // contract without needing the original's free-list slot-reuse bookkeeping.
                mt["remove_nav_link"] = [](sol::variadic_args va) {
                    if (va.size() < 2 || va[1].get_type() != sol::type::number) return;
                    const auto id = static_cast<int64_t>(va[1].as<double>());
                    navSys().removeLink(id);
                    s_navLinkObjects.erase(id);
                };
                // convert_nav_link_filter(value): polymorphic on argument type against the array
                // set_nav_link_filter just installed -- a bitmask NUMBER in returns a TABLE of the
                // names whose bits are set; a TABLE of names in returns the OR'd bitmask of their
                // current bit positions. Its one Lua caller
                // (NavigationManager:upgrade_access_filter) IS reachable, so it is implemented
                // rather than left a no-op. upgrade_access_filter's own two calls exercise exactly
                // these two directions in sequence (decode under the OLD table, install the NEW
                // table, re-encode under it).
                mt["convert_nav_link_filter"] = [](sol::this_state ts2, sol::variadic_args va) -> sol::object {
                    if (va.size() < 2) return sol::lua_nil;
                    if (va[1].get_type() == sol::type::number) {
                        const auto mask = static_cast<unsigned long long>(va[1].as<double>());
                        sol::table out = sol::state_view(ts2).create_table();
                        int slot = 1;
                        for (const std::string& name : s_navLinkFilter.namesFor(mask))
                            out[slot++] = name;
                        return out;
                    }
                    if (va[1].is<sol::table>()) {
                        std::vector<std::string> names;
                        for (auto& kv : va[1].as<sol::table>())
                            if (kv.second.is<std::string>()) names.push_back(kv.second.as<std::string>());
                        return sol::make_object(ts2, static_cast<long long>(s_navLinkFilter.maskFor(names)));
                    }
                    return sol::lua_nil;
                };
                // convert_nav_link_flag_to_bitmask(flag): linear scan of the array
                // set_nav_link_filter installed for an EXACT string match; returns 1 << index,
                // or 0 if not found.
                mt["convert_nav_link_flag_to_bitmask"] = [](sol::variadic_args va) -> long long {
                    if (va.size() < 2 || !va[1].is<std::string>()) return 0;
                    return static_cast<long long>(s_navLinkFilter.bitmaskFor(va[1].as<std::string>()));
                };
                // convert_access_filter_to_number/string/table(filter): the access filter uses the
                // SAME ordered name<->bit array as the nav-link filter (navigationmanager.lua:108
                // installs NavigationManager.ACCESS_FLAGS via set_nav_link_filter), so resolve
                // string / {string,...} args against s_navLinkFilter exactly like
                // convert_nav_link_flag_to_bitmask does.
                // Previously these passed only numbers through and returned 0 for a string/table,
                // which made GroupAIStateBase:_init_unit_type_filters() compute EVERY unit-type
                // filter ("all", "combatant", "civilians", ...) as 0, so every attention preset's
                // `setting.filter` was 0 while every `data.SO_access` was a real bit -->
                // check_access_bitmask(0, bit, 0) == false --> AIAttentionObject:get_attention never
                // matched and NO ai unit ever acquired a target.
                mt["convert_access_filter_to_number"] = [](sol::variadic_args va) -> long long {
                    if (va.size() < 2) return 0;
                    return static_cast<long long>(accessMaskFromLua(s_navLinkFilter, va[1]));
                };
                mt["convert_access_filter_to_string"] = [](sol::variadic_args va) -> std::string {
                    // GroupAIState keys its alert-listener tables by this (listeners_by_type[str]),
                    // so it must be a stable, non-nil string per resolved mask.
                    uint64_t mask = 0;
                    if (va.size() >= 2) {
                        const sol::object a = va[1];
                        if (a.get_type() == sol::type::number) mask = static_cast<uint64_t>(a.as<double>());
                        else if (a.is<std::string>()) mask = resolveAccessFilterString(s_navLinkFilter, a.as<std::string>());
                        else if (a.is<sol::table>()) {
                            std::vector<std::string> names;
                            for (auto& kv : a.as<sol::table>())
                                if (kv.second.is<std::string>()) names.push_back(kv.second.as<std::string>());
                            mask = s_navLinkFilter.maskFor(names);
                        }
                    }
                    return std::to_string(mask);
                };
                mt["convert_access_filter_to_table"]  = [](sol::this_state ts2, sol::variadic_args va) -> sol::table {
                    sol::table out = sol::state_view(ts2).create_table();
                    if (va.size() >= 2 && va[1].get_type() == sol::type::number) {
                        int slot = 1;
                        for (const std::string& n : s_navLinkFilter.namesFor(static_cast<uint64_t>(va[1].as<double>())))
                            out[slot++] = n;
                    }
                    return out;
                };
                // add_obstacle(object) -> id: takes a resolved SceneNode identity
                // (obstacle_unit:get_object(obstacle_obj_name)), not a plain AABB, and does pure
                // identity-set bookkeeping itself (no geometry read inside add_obstacle). The
                // actual observable topology mutation lives in per-frame reconciliation, which this
                // port deliberately substitutes with synchronous NavField::applyObstacle/
                // removeObstacleEffect segment-disabling -- ObstacleField wraps exactly that
                // substitute.
                //
                // AABB-from-object: SceneNode::oobb() (bound above as SceneNode:oobb(), and already
                // used elsewhere in this file for menu preview scaling) is this engine's existing
                // world-space bounding accessor -- oobb().min()/max() give the AABB
                // ObstacleField::addObstacle needs directly. No fixed-radius fallback box was
                // needed; a real accessor already existed.
                //
                // Identity key: native derives its key straight from the object's registry-slot
                // pointer (a native-only mechanism this engine has no equivalent layer for). This
                // binding instead uses ObstacleField's own auto-assigned id as the Lua-visible
                // key, with ObstacleField::addObstacleForObject's own identity map so remove_obstacle
                // called with the SAME object again, or with the id add_obstacle returned, both
                // resolve to the identical ObstacleField id -- reproducing native's confirmed
                // "object-or-number resolves to the same key space" contract (Step 1/2's
                // remove_obstacle finding) without porting the exact pointer-derivation formula.
                mt["add_obstacle"] = [](sol::variadic_args va) -> sol::object {
                    if (va.size() < 2 || !va[1].is<SceneNode*>()) return sol::lua_nil;
                    SceneNode* obj = va[1].as<SceneNode*>();
                    if (!obj) return sol::lua_nil;
                    // Fix-round-2 (final review Fix 2): find-or-insert identity-set semantics --
                    // ObstacleField::addObstacleForObject owns this now (look up first; only apply
                    // a new obstacle if `obj` isn't already registered), so a repeat call can never
                    // leak the first id's refcount by re-applying and overwriting the mapping.
                    //
                    // CAVEAT (Task 7 review, 2026-08-28): oobb() is virtual, and GameObject::oobb()
                    // (GameObject derives from SceneNode) is a DIFFERENT box than plain SceneNode::oobb():
                    // it unions per-mesh local-space bounds and never re-expands the size for
                    // rotation, so a rotated GameObject passed here would produce an under-sized/
                    // misaligned AABB via silent virtual dispatch. Low practical risk given the
                    // shipped call pattern (obstacle_unit:get_object(obstacle_obj_name) --
                    // navigationmanager.lua:2687-2721 -- resolves a NAMED CHILD OBJECT of the
                    // unit, typically a plain SceneNode node, not the GameObject itself), but flagged
                    // here rather than silently assumed away.
                    const OOBB box = obj->oobb();
                    const uint64_t id = s_obstacleField.addObstacleForObject(obj, box.min(), box.max());
                    return sol::make_object(va.lua_state(), static_cast<long long>(id));
                };
                // remove_obstacle(object_or_id): shipped Lua always re-passes the OBJECT, never
                // the id add_obstacle returned, but this binding accepts either via
                // ObstacleField::removeObstacleForObject/removeObstacleForId: an SceneNode re-
                // resolves to the id add_obstacle assigned; a number is used directly as that id.
                // An object never added, or an id already removed, is silently a no-op -- matches
                // ObstacleField::removeObstacle's own permissive-unknown-id discipline.
                mt["remove_obstacle"] = [](sol::variadic_args va) {
                    if (va.size() < 2) return;
                    if (va[1].is<SceneNode*>()) {
                        s_obstacleField.removeObstacleForObject(va[1].as<SceneNode*>());
                    } else if (va[1].get_type() == sol::type::number) {
                        s_obstacleField.removeObstacleForId(static_cast<uint64_t>(va[1].as<double>()));
                    }
                };
                // add_position_reservation(self, desc) -> unique id: NavigationManager stores the
                // reservation under self._pos_reservations[desc.id] (a nil id would be an invalid
                // table key), and is_position_unreserved/move/remove all key off it — so this now
                // actually records the reservation in NavField rather than only minting an id.
                mt["add_position_reservation"]        = [](sol::variadic_args va) -> long long {
                    if (va.size() < 2 || !va[1].is<sol::table>()) return 0;
                    const ReservationDesc d = parseReservationDesc(va[1].as<sol::table>());
                    return s_navField.addPositionReservation(d.pos, d.radius, d.startT, d.expireT, d.filter, d.hasFilter);
                };
                // move_position_reservation(self, id, position) — argument order per
                // navigationmanager.lua's move_position_reservation(desc.id, desc.position).
                mt["move_position_reservation"]       = [](sol::variadic_args va) {
                    if (va.size() < 3 || va[1].get_type() != sol::type::number || !va[2].is<core::math::Vector3>()) return;
                    s_navField.movePositionReservation(static_cast<long long>(va[1].as<double>()), va[2].as<core::math::Vector3>());
                };
                // remove_position_reservation(self, id).
                mt["remove_position_reservation"]     = [](sol::variadic_args va) {
                    if (va.size() >= 2 && va[1].get_type() == sol::type::number)
                        s_navField.removePositionReservation(static_cast<long long>(va[1].as<double>()));
                };
                // create_nav_tracker(pos, ...) -> a nav tracker the AI/cover code queries. Called with
                // ':' so args are (self, pos, ...): pos is va[1]. Position is mutable (see below) —
                // it is NOT just a spawn-time snapshot.
                // Position lives ON THE TABLE (not captured by value in a closure), because
                // CopMovement:set_position/set_m_pos call nav_tracker:move(pos) every step a cop
                // takes — a tracker that can't update its own position after creation left every
                // moving AI unit's field_position()/nav_segment() answering with its SPAWN point
                // forever. That silently broke CopBrain:search_for_path_to_unit/_to_cover and
                // NavigationManager:search_coarse (both read tracker_from:nav_segment()/
                // field_position() to seed a search from "where the unit is now").
                // check_visibility(other_tracker): nav-mesh line-of-sight. Returning `true` here is
                // FIDELITY to the x64 contract: check_visibility is a constant true in that build.
                // (The x86 build compared the two trackers' resolved-room visibility-group ids and
                // scanned the first room's vis-group list for the second's id; the x64 contract is
                // the one this port follows.)
                // Consumer for context (enemymanager.lua _update_gfx_lod):
                //     if pl_tracker and not chk_vis_func(pl_tracker, trackers[i]) ... then
                //         units[i]:base():set_visibility_state(false)   -- unit:set_visible(false)
                // so a wrong `false` would hide every enemy on the first LOD pass; `true` = visible
                // = never culled on this account, matching native.
                // alive(): CoreCode's global alive() calls this on the tracker, and the AI does it
                // on the way out — CopLogicTravel._get_pos_on_wall ends with
                // destroy_nav_tracker(from_tracker), which is alive()-guarded. Without the method
                // the brain update threw every frame. The flag lets a destroyed tracker answer
                // honestly instead of claiming to live forever.
                mt["create_nav_tracker"]              = [](sol::this_state ts2, sol::variadic_args va) -> sol::table {
                    core::math::Vector3 p{};
                    if (va.size() >= 2 && va[1].is<core::math::Vector3>()) p = va[1].as<core::math::Vector3>();
                    return makeNavTracker(ts2, p);
                };
                mt["destroy_nav_tracker"]             = [](sol::variadic_args va) {
                    if (va.size() >= 2 && va[1].get_type() == sol::type::table) {
                        sol::table t = va[1].as<sol::table>();
                        t["_destroyed"] = true;
                        const auto handle = t.get_or("_handle", world::navigation::NavTrackerHandle{0});
                        navSys().destroyTracker(handle);
                        if (handle != 0) s_navTrackers.erase(handle);
                    }
                };
                // find_nav_segment(self, pos, ...): which nav_segment contains pos. Point-in-room over
                // the X/Y boxes; fall back to the first segment so callers (get_area_from_nav_seg_id)
                // always get a valid segment rather than nil.
                // Returns the nav_segment id as a STRING: NavigationManager keys _nav_segments by
                // tostring(id) and GroupAIState's _nav_seg_to_area_map inherits those string keys,
                // so a numeric id would never match an area (get_area_from_nav_seg_id -> nil).
                mt["find_nav_segment"]                = [](sol::variadic_args va) -> sol::object {
                    if (va.size() >= 2 && va[1].is<core::math::Vector3>()) {
                        const uint64_t best = findNavSegOrFallback(va[1].as<core::math::Vector3>());
                        if (best != 0) return sol::make_object(va.lua_state(), std::to_string(best));
                    }
                    if (navSys().firstSegment() != 0)
                        return sol::make_object(va.lua_state(), std::to_string(navSys().firstSegment()));
                    return sol::lua_nil;
                };
                // find_cover(self, search_params) -> {position, fwd, nav_tracker} or nil, wired
                // against CoverField::findCover. near_pos is documented "required (candidate
                // distance/anchor point)" and every shipped call site supplies it -- absent here
                // returns nil rather than guessing a default. threat_pos/rsrv_filter map onto
                // CoverQuery.threat/accessFilter; in_nav_seg restricts which candidates findCover
                // accepts via CoverQuery::allowedSegments (see that field's own comment in
                // CoverField.hpp for why the filter lives in the query rather than at candidate
                // collection time). max_distance/min_threat_distance/optimal_threat_dis ARE parsed
                // and applied below (CoverQuery.maxDistance/minThreatDistance/
                // optimalThreatDistance, CoverField.cpp's findCover). forbid_fwd
                // is parsed and wired (CoverQuery::forbidFwd, CoverField.cpp's passesForbidFwd).
                // threat_dir/search_start_pos remain unparsed: threat_dir is threat_pos's
                // mutually-exclusive alternative (no shipped call site needs both), and
                // search_start_pos is unused in the shipped corpus.
                //
                // Cover POINTS are sourced from placed "cover"-slot units (slot 36):
                // NavigationManager:register_cover_units takes them from
                // managers.worlddefinition:get_cover_data() (editor-only, never populated at
                // retail runtime) OR, the only path that actually runs, from placed "cover"-slot
                // units — the CoverCandidateProvider registered on NavigationSystem near the top
                // of registerQuadField re-derives CoverField's candidate set from that same
                // live-unit source, refreshed here via navSys().refreshCovers().
                mt["find_cover"] = [pw](sol::this_state ts2, sol::variadic_args va) -> sol::object {
                    if (va.size() < 2 || !va[1].is<sol::table>()) return sol::lua_nil;
                    sol::table params = va[1].as<sol::table>();

                    sol::object nearObj = params["near_pos"];
                    if (!nearObj.is<core::math::Vector3>()) return sol::lua_nil; // required; absent -> nil
                    const auto nearPos = nearObj.as<core::math::Vector3>();

                    world::navigation::CoverQuery query;
                    query.position = nearPos;
                    if (sol::object o = params["threat_pos"]; o.is<core::math::Vector3>())
                        query.threat = o.as<core::math::Vector3>();
                    if (sol::object o = params["rsrv_filter"]; o.get_type() == sol::type::number)
                        query.accessFilter = static_cast<uint64_t>(o.as<double>());
                    // max_distance/min_threat_distance/optimal_threat_dis are real working fields,
                    // not unparsed knobs; CoverQuery/CoverField implement all three
                    // (CoverField.hpp/.cpp).
                    // variation_z: the search box's z half-extent
                    // around near_pos. find_cover_near_pos_1 passes 250.
                    if (sol::object o = params["variation_z"]; o.get_type() == sol::type::number)
                        query.variationZ = static_cast<float>(o.as<double>());
                    if (sol::object o = params["max_distance"]; o.get_type() == sol::type::number)
                        query.maxDistance = static_cast<float>(o.as<double>());
                    if (sol::object o = params["min_threat_distance"]; o.get_type() == sol::type::number)
                        query.minThreatDistance = static_cast<float>(o.as<double>());
                    if (sol::object o = params["optimal_threat_dis"]; o.get_type() == sol::type::number)
                        query.optimalThreatDistance = static_cast<float>(o.as<double>());
                    // forbid_fwd: live, reachable gate -- reads via
                    // the same has-key/read-value idiom as the fields above.
                    if (sol::object o = params["forbid_fwd"]; o.valid() && o != sol::lua_nil)
                        query.forbidFwd = o.as<bool>();

                    std::vector<uint64_t> allowedSegs;
                    if (sol::object ns = params["in_nav_seg"]; ns.valid() && ns != sol::lua_nil) {
                        if (ns.is<sol::table>()) {
                            for (auto& kv : ns.as<sol::table>()) {
                                if (const uint64_t id = toSegId(kv.second); id != 0) allowedSegs.push_back(id);
                            }
                        } else if (const uint64_t id = toSegId(ns); id != 0) allowedSegs.push_back(id);
                    }

                    // in_nav_seg: раньше отсекался на этапе сбора кандидатов внутри
                    // rebuildCoverField. Провайдер один на всю систему и про конкретный
                    // запрос не знает, поэтому фильтр живёт в запросе. Отфильтровать
                    // результат постфактум нельзя: CoverResult не несёт сегмента.
                    query.allowedSegments = allowedSegs;

                    navSys().refreshCovers();
                    syncCoverReservations();
                    const auto result = s_coverField.findCover(query);
                    if (!result) return sol::lua_nil;
                    return coverTableFor(ts2, *result);
                };
                // find_cover_in_cone(self, near_pos, threat_pos, angle, furthest_pos, rsrv_filter):
                // positional, not a params table (NavigationManager:find_cover_in_cone_from_threat_
                // pos_1 forwards exactly these 5), wired against
                // CoverField::findCoverInCone. No in_nav_seg-equivalent argument exists
                // for this method (no call site supplies one), so its CoverQuery-equivalent leaves
                // allowedSegments unused here -- findCoverInCone never took a segment filter to
                // begin with.
                mt["find_cover_in_cone"] = [pw](sol::this_state ts2, sol::variadic_args va) -> sol::object {
                    if (va.size() < 5 || !va[1].is<core::math::Vector3>() || !va[2].is<core::math::Vector3>()
                        || va[3].get_type() != sol::type::number || !va[4].is<core::math::Vector3>())
                        return sol::lua_nil;
                    const auto nearPos = va[1].as<core::math::Vector3>();
                    const auto threatPos = va[2].as<core::math::Vector3>();
                    const float angleDeg = static_cast<float>(va[3].as<double>());
                    const auto furthestPos = va[4].as<core::math::Vector3>();
                    uint64_t rsrvFilter = 0;
                    if (va.size() >= 6 && va[5].get_type() == sol::type::number)
                        rsrvFilter = static_cast<uint64_t>(va[5].as<double>());

                    navSys().refreshCovers();
                    syncCoverReservations();
                    const auto result = s_coverField.findCoverInCone(nearPos, threatPos, angleDeg, furthestPos, rsrvFilter);
                    if (!result) return sol::lua_nil;
                    return coverTableFor(ts2, *result);
                };
                // find_cover_in_set(self, nav_seg_id): compatibility path -- its shipped Lua
                // caller (find_cover_in_nav_seg_1) is reachable, so it's wired against
                // CoverField::findCoverInSet rather than left a no-op. nav_seg_id may be a
                // scalar or, after _convert_nav_seg_map_to_vec, a sequence; only the first resolved
                // id is used since CoverField::findCoverInSet takes exactly one segment.
                mt["find_cover_in_set"] = [pw](sol::this_state ts2, sol::variadic_args va) -> sol::object {
                    if (va.size() < 2) return sol::lua_nil;
                    uint64_t segId = 0;
                    if (va[1].is<sol::table>()) {
                        for (auto& kv : va[1].as<sol::table>())
                            if (const uint64_t id = toSegId(kv.second); id != 0) { segId = id; break; }
                    } else {
                        segId = toSegId(va[1]);
                    }
                    if (segId == 0) return sol::lua_nil;

                    navSys().refreshCovers();
                    syncCoverReservations();
                    const auto result = s_coverField.findCoverInSet(segId);
                    if (!result) return sol::lua_nil;
                    return coverTableFor(ts2, *result);
                };
                // detailed_search(self, params): the real entry point for AI movement.
                // NavigationManager:search_pos_to_pos forwards here for EVERY CopBrain:search_for_path*
                // call — params carries pos_from/tracker_from, pos_to/tracker_to, nav_segs (an allow-
                // list of segment ids), and result_clbk. copbrain.lua's clbk_pathing_results just
                // writes the result into a Lua table (logic_data.pathing_results[search_id] = path or
                // "failed"), so calling result_clbk synchronously — no worker thread / next-frame
                // polling — is safe and matches how the rest of this port handles Lua callbacks.
                // result_clbk is curried with the search id via Diesel's callback() helper, so it
                // takes exactly ONE argument here: the path (or nil for failure).
                // detailed_search(self, params): wired against NavSearchService with the documented
                // request/result/timing contract (search execution/result path, completion, failure,
                // duplicate ids, abort). Superseded the previous immediate-findPath/no-real-search-id/
                // no-op-abort compatibility lambda.
                mt["detailed_search"]                 = [](sol::variadic_args va) {
                    if (va.size() < 2 || !va[1].is<sol::table>()) return;
                    sol::table params = va[1].as<sol::table>();
                    sol::object clbkObj = params["result_clbk"];
                    const bool haveClbk = clbkObj.is<sol::protected_function>();
                    const sol::protected_function clbk =
                        haveClbk ? clbkObj.as<sol::protected_function>() : sol::protected_function();

                    // tracker_from/tracker_to have STRICT precedence over pos_from/pos_to (field
                    // table: "Tracker has strict precedence. When this key exists, the parser does
                    // not read pos_from at all" / "Invalid/dead userdata is not accepted as a
                    // fallback position") — check the tracker key FIRST, and never fall through to
                    // pos_* once a tracker key is present, even if it fails to resolve.
                    // A tracker endpoint also carries its ROOM: it reads the tracker's
                    // stored room, stored position and optional snap box, and never resolves a room
                    // from the position for such an
                    // endpoint — that is what lets an AI whose tracker is "lost" (standing a few
                    // units off the mesh, e.g. beside a van, or a tied hostage on the floor) still
                    // route from the real room it last occupied. Resolving the room from the raw
                    // position instead is what silently failed those searches here.
                    struct SearchEnd {
                        core::math::Vector3 pos;
                        world::navigation::NavRoomId room = 0;
                        std::optional<core::math::Vector3> snap;
                        bool ok = false;
                    };
                    auto endOf = [&](const char* posKey, const char* trackerKey) -> SearchEnd {
                        SearchEnd e;
                        if (sol::object t = params[trackerKey]; t.is<sol::table>()) {
                            sol::table tr = t.as<sol::table>();
                            if (const world::nav::NavTrackerState* st = navTrackerStateOf(tr)) {
                                e.pos = st->position();
                                e.room = st->room();
                                if (st->lost()) e.snap = st->snapPosition();
                                e.ok = true;
                                return e;
                            }
                            // A tracker table this port didn't build (or one already destroyed):
                            // fall back to its public position, never to pos_* — the field table's
                            // "tracker has strict precedence" rule still holds.
                            if (sol::object fn = tr["field_position"]; fn.is<sol::protected_function>()) {
                                if (auto r = fn.as<sol::protected_function>()(tr); r.valid()) {
                                    e.pos = r.get<core::math::Vector3>();
                                    e.ok = true;
                                }
                            }
                            return e;
                        }
                        if (sol::object p = params[posKey]; p.is<core::math::Vector3>()) {
                            e.pos = p.as<core::math::Vector3>();
                            e.ok = true;
                        }
                        return e;
                    };
                    const SearchEnd fromEnd = endOf("pos_from", "tracker_from");
                    const SearchEnd toEnd = endOf("pos_to", "tracker_to");
                    const std::optional<core::math::Vector3> from =
                        fromEnd.ok ? std::optional{fromEnd.pos} : std::nullopt;
                    const std::optional<core::math::Vector3> to =
                        toEnd.ok ? std::optional{toEnd.pos} : std::nullopt;

                    // Malformed request (neither a tracker nor a position resolves for one side):
                    // reject with the SAME failure value the confirmed no-route completion uses
                    // rather than a permissive direct path or a different failure shape. Field table:
                    // "No-route failure is boolean false, not nil" (proven at x86
                    // lua_pushboolean(...,0)); the shipped NavigationManager:search_pos_to_pos always
                    // supplies one of tracker_from/pos_from and one of tracker_to/pos_to, so this
                    // branch is a defensive guard, not an observed native code path — using the one
                    // failure value Task 2 DID confirm keeps the contract internally consistent
                    // instead of inventing a second, unobserved failure shape.
                    if (!from || !to) {
                        if (std::getenv("PETROL_NAV_DEBUG")) {
                            std::printf("[navdiag] detailed_search FAILED (endpoint unresolved)"
                                        " have_from=%d have_to=%d\n", from ? 1 : 0, to ? 1 : 0);
                            std::fflush(stdout);
                        }
                        if (haveClbk) clbk(false);
                        return;
                    }

                    // access_pos/access_neg гейтят ТОЛЬКО раскрытие анимированных нав-линков
                    // («Ordinary x64 room-door transitions do not read this mask»), и с тех пор,
                    // как findDetailedPath раскрывает линки как полноценные рёбра, у этих масок
                    // наконец есть куда применяться. Приходят СЫРЫМИ: search_pos_to_pos
                    // (navigationmanager.lua:1987) пробрасывает params насквозь, нормализация
                    // живёт только в search_coarse — поэтому accessMaskFromLua, а не as<double>().
                    // blocked_nav_segs — x86-only, авторитетный x64-парсер его не читает; пропускаем.
                    world::navigation::NavPathQuery query;
                    query.from = *from;
                    query.to = *to;
                    query.fromRoom = fromEnd.room;
                    query.toRoom = toEnd.room;
                    query.fromSnap = fromEnd.snap;
                    query.toSnap = toEnd.snap;
                    // sol::object строится явно: params[...] отдаёт proxy, и полагаться на
                    // его неявную конверсию в параметр `const sol::object&` не стоит.
                    query.accessRequired =
                        accessMaskFromLua(s_navLinkFilter, sol::object(params["access_pos"]));
                    query.accessForbidden =
                        accessMaskFromLua(s_navLinkFilter, sol::object(params["access_neg"]));
                    // nav_segs приходит СТРОКАМИ: area.nav_segs ключуется tostring'нутыми id
                    // (find_nav_segment и nav_segment_neighbours возвращают строки — см. их
                    // собственные комментарии), а CopLogicTravel._get_allowed_travel_nav_segs
                    // собирает список из этих ключей. Разбор «только числа» оставлял
                    // allowedSegments пустым, то есть молча отключал whitelist целиком и
                    // позволял detailed-поиску уходить из коридора, назначенного coarse-путём.
                    // toSegId понимает обе формы.
                    if (sol::object ns = params["nav_segs"]; ns.is<sol::table>())
                        for (auto& kv : ns.as<sol::table>())
                            if (const uint64_t seg = toSegId(kv.second); seg != 0)
                                query.allowedSegments.push_back(seg);

                    // Search id: byte string per the field table ("none" default). Hashed to a
                    // NavSearchId so abort_detailed_search(id) — hashing the SAME string — can find
                    // it again; an omitted id gets a process-unique anonymous id it can never be
                    // aborted under (Lua never sees it), matching "an unknown id is a no-op".
                    const world::navigation::NavSearchId searchId =
                        (params["id"].get_type() == sol::type::string)
                            ? hashLuaSearchId(params["id"].get<std::string>())
                            : nextAnonymousNavSearchId();
                    // Adapt NavField::findDetailedPath's result to the EXACT recovered Lua path shape
                    // (field table "Search execution and exact result path"):
                    //   1. exact requested source position (`from`, captured below — findDetailedPath
                    //      itself never includes it: its same-room fast path returns only {to}, and
                    //      its general BFS result starts at the first door crossing, ending at `to`)
                    //   2..N-1. zero or more door-crossing waypoints, in travel order
                    //   N. exact requested target position (`to` — findDetailedPath already appends
                    //      this)
                    // Optional source/target lost-snap points are never emitted here: NavField's
                    // tracker/room resolver doesn't produce a distinct snap point today, so there is
                    // nothing to include — consistent with the field table calling those points
                    // "included only when the resolver/tracker owns such a point". No consumer indexes
                    // a segment id from this path (confirmed by the "Caller-consumed shapes" section),
                    // so this array-of-Vector3 shape is a complete, faithful match.
                    // This adapter is timing-agnostic: it runs identically whether NavSearchService
                    // resolves synchronously inside submit() (same-room fast path) or later from
                    // update() (queued case) — Task 2's evidence is honoured either way without the
                    // binding needing to special-case which branch fired.
                    // 2026-08-31 correction: the preceding historical note is superseded.
                    // findDetailedPath now emits a one-sided nearest-room snap point when needed.
                    // PETROL_NAV_DEBUG: a detailed_search that fails is SILENT on the Lua side for
                    // the advance-path case (CopLogicTravel._upd_pathing / CivilianLogicEscort
                    // print nothing for it, unlike the coarse branch), so a failing AI looks
                    // identical to an idle one from the outside. Log only failures, naming which of
                    // the three possible causes fired and the room identities involved, so one
                    // reproduction says whether the endpoints resolved, whether the room graph had
                    // no route, or whether the service rejected the id.
                    static const bool navDebug = std::getenv("PETROL_NAV_DEBUG") != nullptr;
                    // Everything the message needs, copied into one value-type snapshot. describe
                    // is handed to NavSearchService::submit's completion callback, which may run
                    // LATER from update() -- long after this lambda's frame is gone. Capturing
                    // from/to/query/fromEnd/toEnd by reference (as this did) left the callback
                    // holding dangling references into a dead stack frame, and the first failing
                    // asynchronous search then tripped "operator-> () called on empty optional"
                    // dereferencing `from` -- while evaluating the printf arguments, so it crashed
                    // without ever emitting a line. The crash only appeared with PETROL_NAV_DEBUG
                    // set, i.e. exactly when someone was trying to diagnose a failing search.
                    //
                    // The snapshot records the RESOLVED endpoint, not the request's input. An
                    // earlier version printed query.fromRoom/toRoom, which for a pos_* endpoint is
                    // always 0 by construction (endOf only fills `room` for a TRACKER endpoint and
                    // leaves a plain position for findDetailedPath to resolve). Every failing line
                    // therefore read "to=... room=0" whatever the truth was, which looks like a
                    // smoking gun and proves nothing. Resolve both ends here, the same two ways
                    // findDetailedPath does -- strict point-in-room, then nearest-room snap -- and
                    // report which pass answered, the owning segment, and whether that segment is
                    // in the caller's nav_segs whitelist. Those three facts separate the three real
                    // causes: an endpoint that resolves nowhere, an endpoint the whitelist excludes,
                    // and a genuine gap in the room graph.
                    struct EndInfo {
                        std::uint64_t strictRoom = 0, snapRoom = 0, segment = 0;
                        bool inWhitelist = false;
                    };
                    const auto describeEnd = [&](const core::math::Vector3& p) {
                        EndInfo e;
                        e.strictRoom = s_navField.findRoomId(p);
                        if (e.strictRoom == 0) e.snapRoom = s_navField.snapToNearestRoom(p).room;
                        const std::uint64_t room = e.strictRoom != 0 ? e.strictRoom : e.snapRoom;
                        e.segment = room != 0 ? s_navField.segmentOfRoom(room) : 0;
                        e.inWhitelist = query.allowedSegments.empty() ||
                                        std::find(query.allowedSegments.begin(),
                                                  query.allowedSegments.end(),
                                                  e.segment) != query.allowedSegments.end();
                        return e;
                    };
                    struct FailureContext {
                        core::math::Vector3 from, to;
                        EndInfo fromInfo, toInfo;
                        std::size_t navSegs = 0;
                    };
                    const FailureContext failureCtx{
                        *from, *to, describeEnd(*from), describeEnd(*to),
                        query.allowedSegments.size()};
                    const auto describe = [failureCtx](const char* why) {
                        const auto end = [](const EndInfo& e) {
                            char buf[96];
                            std::snprintf(buf, sizeof(buf), "room=%llu%s seg=%llu%s",
                                          (unsigned long long)(e.strictRoom ? e.strictRoom : e.snapRoom),
                                          e.strictRoom ? "" : (e.snapRoom ? " SNAPPED" : " UNRESOLVED"),
                                          (unsigned long long)e.segment,
                                          e.inWhitelist ? "" : " NOT-IN-WHITELIST");
                            return std::string(buf);
                        };
                        const std::string fromText = end(failureCtx.fromInfo);
                        const std::string toText = end(failureCtx.toInfo);
                        std::printf("[navdiag] detailed_search FAILED (%s) from=(%.1f,%.1f,%.1f) %s"
                                    " to=(%.1f,%.1f,%.1f) %s nav_segs=%zu\n",
                                    why, failureCtx.from.x, failureCtx.from.y, failureCtx.from.z,
                                    fromText.c_str(),
                                    failureCtx.to.x, failureCtx.to.y, failureCtx.to.z,
                                    toText.c_str(), failureCtx.navSegs);
                        std::fflush(stdout);
                    };
                    const core::math::Vector3 fromPos = *from;
                    const bool submitted = s_navSearchService.submit(searchId, query,
                        [clbk, haveClbk, fromPos, describe](world::navigation::NavSearchId,
                                                   const std::optional<std::vector<world::navigation::NavPathPoint>>& result) {
                            if (!result && navDebug) describe("no route");
                            if (!haveClbk) return;
                            if (!result) {
                                clbk(false);
                                return;
                            }
                            sol::state_view lua(clbk.lua_state());
                            sol::table lpath = lua.create_table();
                            lpath[1] = fromPos;
                            for (size_t i = 0; i < result->size(); ++i) {
                                const auto& step = (*result)[i];
                                // A step produced by crossing an animated nav link is the LINK
                                // OBJECT, not a position — that is the whole mechanism by which
                                // CopActionWalk recognises the step (CopBrain:clbk_pathing_results
                                // tests `not nav_point.x`) and plays the traversal animation
                                // instead of walking the straight line through the obstacle.
                                // Fall back to the position if the link was removed between the
                                // search completing and the result being delivered, so a stale id
                                // degrades to an ordinary waypoint rather than a nil in the path.
                                if (step.navLinkId != 0) {
                                    const auto it = s_navLinkObjects.find(step.navLinkId);
                                    if (it != s_navLinkObjects.end() && it->second.valid()) {
                                        lpath[i + 2] = it->second;
                                        continue;
                                    }
                                }
                                lpath[i + 2] = step.position;
                            }
                            clbk(lpath);
                        });
                    if (!submitted && navDebug) describe("duplicate pending id");
                    if (!submitted && haveClbk) {
                        // NavSearchService rejects a still-pending duplicate id as ITS OWN stricter
                        // contract (see its header comment) — a deliberate divergence from the native
                        // "duplicate ids coexist" behaviour that nothing in the shipped Lua corpus
                        // exercises (no caller submits two simultaneous searches under the same id).
                        // Report the one confirmed failure value rather than dropping the call
                        // silently or inventing a different failure shape for this unreachable-in-
                        // practice edge.
                        clbk(false);
                    }
                };
                // abort_detailed_search(self, id): scans the not-yet-active queue
                // first and removes the newest match; otherwise marks the first matching active entry
                // aborted so its drain never invokes the callback. NavSearchService::cancel
                // reproduces this id-scoped removal (see its own header comment for the exact
                // same-batch-reentrant-cancel behaviour). An unknown id — including every anonymous
                // id detailed_search generated for an omitted "id" field — is silently a no-op,
                // matching "abort has no meaningful Lua return value".
                mt["abort_detailed_search"]           = [](sol::variadic_args va) {
                    if (va.size() < 2 || va[1].get_type() != sol::type::string) return;
                    s_navSearchService.cancel(hashLuaSearchId(va[1].as<std::string>()));
                };
                // random_position_in_nav_segment(self, id): pick
                // a random room owned by the segment, then a uniform random point in that
                // room's XY box, height bilinear from its 4 corners — falls back to the segment's
                // stored centre when it owns no rooms. NavigationManager:find_random_position_in_
                // segment forwards straight here for coplogicidle's investigate/stare point picking.
                mt["random_position_in_nav_segment"]  = [](sol::variadic_args va) -> sol::object {
                    if (va.size() < 2) return sol::lua_nil;
                    const uint64_t id = toSegId(va[1]);
                    if (id == 0) return sol::lua_nil;
                    if (auto pos = s_navField.randomPositionInSegment(id))
                        return sol::make_object(va.lua_state(), *pos);
                    return sol::lua_nil;
                };
                // get_script_data(self, nav_tracker): per-location script data the cover/AI system
                // reads AND writes (location_script_data.covers = {...}). Return a persistent table
                // stored on the tracker (which lives on in self._covers) so writes survive.
                mt["get_script_data"]                 = [](sol::this_state ts2, sol::variadic_args va) -> sol::table {
                    if (va.size() >= 2 && va[1].is<sol::table>()) {
                        sol::table tr = va[1].as<sol::table>();
                        sol::object sd = tr["_script_data"];
                        if (sd.is<sol::table>()) return sd.as<sol::table>();
                        sol::table t = sol::state_view(ts2).create_table();
                        tr["_script_data"] = t;
                        return t;
                    }
                    return sol::state_view(ts2).create_table();
                };
                // clear_all(): resets the nav-link filter array, the obstacle-presence set, and the
                // obstacle AABB cache, plus the rest of the QuadField-shaped state this file owns:
                // s_navField's own subsystems (rooms/doors/segments/reservations --
                // NavField::clearAll()), s_coverField (the `covers` script-data source),
                // s_obstacleField (the obstacle-presence set; clear() also drops its own
                // object<->id identity mappings), s_navSearchService (leaving stale queued searches
                // alive across a clear_all would violate the topology-version invalidation
                // contract), the nav-link filter vector, and the nav-link set
                // (NavigationSystem::clearLinks() plus the binding's own s_navLinkObjects).
                mt["clear_all"] = [](sol::variadic_args) {
                    // Links belong to the topology being thrown away; NavigationManager
                    // re-registers them after the next load. Dropping the Lua objects here also
                    // keeps stale tables from outliving the field they described.
                    navSys().clearLinks(); s_navLinkObjects.clear();
                    s_navDoors.clear();
                    s_navContinent.clear();
                    clearAllScriptData();
                    s_navField.clearAll();
                    s_coverField.clear();
                    s_obstacleField.clear();
                    // Fix-round-2 (final review Fix 5): clear_all() is a LIVE-state Lua call
                    // (navigationmanager.lua:2927) -- the Lua state keeps running afterward, unlike
                    // clearWorldStubs() which tears down the whole Lua state. Dropping pending
                    // searches' callbacks silently (clear()) would strand any Lua code (e.g.
                    // CopBrain) waiting on a pathing_results callback that would then never arrive.
                    // failAllPending() invokes each pending callback with std::nullopt first.
                    s_navSearchService.failAllPending();
                    s_navLinkFilter.clear();
                };
                // unload_nav_data(self, continent): drops the loaded navigation topology for the
                // given continent. This port holds one field at a time, so any valid string key
                // unloads that field: geometry/doors/segments, links, and per-location script
                // data are dropped while covers, obstacles and the access-filter table stay
                // untouched (those belong to their own subsystems).
                mt["unload_nav_data"]                 = [](sol::variadic_args va) {
                    if (va.size() < 2 || !va[1].is<std::string>()) return;
                    if (!s_navContinent.empty() && va[1].as<std::string>() != s_navContinent) return;
                    navSys().clearLinks(); s_navLinkObjects.clear();
                    s_navDoors.clear();
                    s_navContinent.clear();
                    clearAllScriptData();
                    s_navField.clear();
                    navSys().setFirstSegment(0);
                    s_navSearchService.failAllPending();
                };
                // is_point_inside(self, pos, allowDisabled): strict room containment (XY bounds and
                // the 150u floor-height tolerance) with no nearest-room fallback. With
                // allowDisabled false the resolved room must also be passable (known segment,
                // enabled, not obstacle-blocked).
                mt["is_point_inside"]                 = [](sol::variadic_args va) -> bool {
                    if (va.size() < 2 || !va[1].is<core::math::Vector3>()) return false;
                    bool allowDisabled = false;
                    if (va.size() >= 3) {
                        const auto t = va[2].get_type();
                        if (t == sol::type::boolean) allowDisabled = va[2].as<bool>();
                        else if (t == sol::type::number) allowDisabled = va[2].as<double>() != 0.0;
                        else allowDisabled = t != sol::type::nil && t != sol::type::none;
                    }
                    const auto pos = va[1].as<core::math::Vector3>();
                    return strictRoomAt(pos, allowDisabled) != 0;
                };
                // nav_segment_neighbours(self, id): THE call NavigationManager:_resolve_segment_
                // neighbours() makes once per segment right after load_nav_data, to copy our graph
                // into its own self._nav_segments[unique_id].neighbours — which its Lua-side coarse
                // search then walks. id arrives as an Idstring built from the segment's unique_id
                // string (Idstring(segment.unique_id) in the real Lua), so recover the original
                // numeric id via Idstring:s() rather than treating it as a hash. Returns
                // {[neighbour_unique_id_string] = {door_pos, ...}} — one door position per entry is
                // enough; the coarse search uses every entry to choose the right doorway.
                mt["nav_segment_neighbours"]          = [](sol::this_state ts2, sol::variadic_args va) -> sol::table {
                    sol::state_view l(ts2);
                    sol::table result = l.create_table();
                    if (va.size() < 2) return result;
                    uint64_t id = 0;
                    if (va[1].is<core::Idstring>()) {
                        if (const std::string s = va[1].as<core::Idstring>().s(); !s.empty()) {
                            try { id = std::stoull(s); } catch (...) {}
                        }
                    } else if (va[1].is<std::string>()) {
                        try { id = std::stoull(va[1].as<std::string>()); } catch (...) {}
                    } else if (va[1].get_type() == sol::type::number) {
                        id = static_cast<uint64_t>(va[1].as<double>());
                    }
                    if (id == 0) return result;
                    for (const auto& [neighbourId, doorPositions] : s_navField.neighbourDoorsOf(id)) {
                        sol::table doors = l.create_table();
                        for (std::size_t i = 0; i < doorPositions.size(); ++i)
                            doors[i + 1] = doorPositions[i];
                        result[std::to_string(neighbourId)] = doors;
                    }
                    return result;
                };
                // add_door(self, pos1, pos2, doorPos1, doorPos2): pos1/pos2 are the points whose
                // containing rooms the door joins; doorPos1/doorPos2 are the door span endpoints.
                // Both rooms must resolve strictly (enabled, unblocked) and be distinct. The new
                // NavDoor is appended to the tracked door list and re-installed through setDoors,
                // and its segment edge is added to the coarse graph using the same midpoint rule
                // as load_nav_data.
                mt["add_door"]                        = [](sol::variadic_args va) {
                    if (va.size() < 5) return;
                    for (int i = 1; i <= 4; ++i)
                        if (!va[i].is<core::math::Vector3>()) return;
                    const auto roomPos1 = va[1].as<core::math::Vector3>();
                    const auto roomPos2 = va[2].as<core::math::Vector3>();
                    const auto lowPos   = va[3].as<core::math::Vector3>();
                    const auto highPos  = va[4].as<core::math::Vector3>();
                    const auto roomLow  = strictRoomAt(roomPos1, false);
                    const auto roomHigh = strictRoomAt(roomPos2, false);
                    if (roomLow == 0 || roomHigh == 0 || roomLow == roomHigh) return;
                    s_navDoors.push_back(world::navigation::NavDoor{ roomLow, roomHigh, lowPos, highPos });
                    s_navField.setDoors(s_navDoors);
                    const uint64_t seg1 = s_navField.segmentOfRoom(roomLow);
                    const uint64_t seg2 = s_navField.segmentOfRoom(roomHigh);
                    addSegmentDoorEdge(seg1, seg2, (lowPos + highPos) * 0.5f);
                };
                // refresh_neighbours(self, continent): rebuilds segment-to-segment door adjacency
                // from the current room-door list. This port keeps one topology, so the continent
                // key selects nothing further.
                mt["refresh_neighbours"]              = [](sol::variadic_args va) {
                    if (va.size() >= 2 && va[1].is<std::string>()
                        && !s_navContinent.empty() && va[1].as<std::string>() != s_navContinent)
                        return;
                    rebuildSegmentNeighbours();
                };
                // access_filter_union / _intersection(a, b):
                // plain bitwise OR / AND of the two (already-numeric) access masks.
                mt["access_filter_union"]             = [](sol::variadic_args va) -> long long {
                    long long r = 0;
                    for (size_t i = 1; i < va.size(); ++i)
                        if (va[i].get_type() == sol::type::number) r |= static_cast<long long>(va[i].as<double>());
                    return r;
                };
                mt["access_filter_intersection"]      = [](sol::variadic_args va) -> long long {
                    if (va.size() < 3 || va[1].get_type() != sol::type::number || va[2].get_type() != sol::type::number)
                        return 0;
                    return static_cast<long long>(va[1].as<double>()) & static_cast<long long>(va[2].as<double>());
                };
                // reset_script_data(self, tracker_or_pos): clears the location script data. With
                // a tracker table, its own `_script_data` and every tracked tracker sharing its
                // resolved room are reset; with a Vector3, the nearest room (disabled rooms
                // allowed) is resolved and all trackers in that room are reset.
                mt["reset_script_data"]               = [](sol::variadic_args va) {
                    if (va.size() < 2) return;
                    if (va[1].is<sol::table>()) {
                        sol::table tr = va[1].as<sol::table>();
                        clearTrackerScriptData(tr);
                        const auto handle = tr.get_or("_handle", world::navigation::NavTrackerHandle{0});
                        if (handle != 0) {
                            if (auto* st = navSys().tracker(handle); st != nullptr)
                                clearScriptDataForRoom(st->room());
                        }
                    } else if (va[1].is<core::math::Vector3>()) {
                        const auto pos = va[1].as<core::math::Vector3>();
                        clearScriptDataForRoom(s_navField.snapToNearestRoom(pos, true).room);
                    }
                };
    }
}
