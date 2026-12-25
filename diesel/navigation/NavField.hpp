#pragma once

#include <cstdint>
#include <optional>
#include <random>
#include <unordered_map>
#include <vector>

#include "core/Math/Vector3.hpp"

namespace world::navigation {
    // Stable per-room identity (the original engine's room's zero-based source-quad
    // index, scoped by nav-load generation — a bare index collides across reloads, a raw pointer
    // goes stale; the load-scoped generation lives at the NavField level, not per id, since one
    // NavField instance only ever holds one generation's data at a time). setRooms assigns
    // deterministic one-based indices (source-array position + 1) to any room left at the default
    // 0, and to any room whose given nonzero id collides with one already assigned this call.
    using NavRoomId = std::uint32_t;

    // An axis-aligned X/Y room, exactly as NavigationManager sends it (borders + owning segment).
    // heightXpYp/XpYn/XnYp/XnYn are the floor height at each of the room's 4 corners (world Z,
    // not grid-scaled — matches quad_field's find_nav_segment impl). A flat room can leave them
    // at 0; findNavSegment then expects pos.z == 0 there.
    struct NavRoom {
        float xNeg, xPos, yNeg, yPos;
        uint64_t segment;
        float heightXpYp = 0.f, heightXpYn = 0.f, heightXnYp = 0.f, heightXnYn = 0.f;
        // Final aggregate member, defaulted to 0 (= "unassigned") so every existing aggregate
        // initializer of NavRoom stays source-compatible. setRooms replaces 0 with a deterministic
        // one-based index.
        NavRoomId id = 0;
    };

    // An explicit room-to-room transition (the original engine's doors store two exact
    // room pointers — adjacency is NEVER inferred from touching/overlapping room
    // AABBs, only from an explicit door). lowPos/highPos are the door span's two endpoints; the
    // detailed room-graph search crosses at their midpoint, z = (low.z + high.z) / 2, matching the
    // recovered ordinary-door-waypoint contract.
    struct NavDoor {
        NavRoomId lowRoom;
        NavRoomId highRoom;
        core::math::Vector3 lowPos;
        core::math::Vector3 highPos;
    };

    // One step of a detailed path. Ordinary waypoints (door crossings, snap entry points, the
    // exact requested target) carry only a position. A step produced by crossing an ANIMATED NAV
    // LINK also carries that link's id, because the original engine does not put a position there
    // at all — it puts the link OBJECT into the returned path, which is how CopActionWalk recognises the step
    // and plays the traversal animation (CopBrain:clbk_pathing_results tests `not nav_point.x`, and
    // CopActionWalk._nav_chk_walk debug_pauses on a "missed nav_link"). The binding turns a step
    // with navLinkId != 0 back into that Lua object.
    struct NavPathPoint {
        core::math::Vector3 position;
        std::int64_t navLinkId = 0;
    };

    // Request shape for the topology-aware room-graph search (findDetailedPath). allowedSegments
    // is the caller's allow-list of nav segments (empty = no whitelist); accessFilter is compared against a
    // candidate destination segment's blockedMask exactly like isSegmentBlocked.
    struct NavPathQuery {
        core::math::Vector3 from;
        core::math::Vector3 to;
        std::vector<std::uint64_t> allowedSegments;
        std::uint64_t accessFilter = 0;
        // Room identities supplied by the CALLER instead of being re-derived from `from`/`to`.
        //
        // This is how the original engine works whenever the request carries trackers, which is
        // every AI movement search: `detailed_search` reads `tracker_from`/`tracker_to` and
        // takes the room straight out of the tracker (the room NavTracker::move
        // already resolved), the position out of the tracker, and the optional snap point out of
        // the tracker. It never runs a room lookup of its own for a tracker endpoint, and its
        // same-room fast path compares those two STORED room pointers before
        // any search is queued.
        //
        // That distinction matters: a tracker that is "lost" still holds a real, resolved room, so
        // the original engine searches from it normally. Re-deriving the room from the raw off-mesh position
        // instead turns a perfectly routable request into a failure. 0 = no identity supplied,
        // resolve from the position as before.
        NavRoomId fromRoom = 0;
        NavRoomId toRoom = 0;
        // The caller's snap points, mirroring the original engine's tracker snap boxes: set only when that
        // endpoint's room was reached by snapping. They are emitted into the path the same way a
        // locally-resolved snap is, but they never make the request fail — the room is already
        // known to be real.
        std::optional<core::math::Vector3> fromSnap;
        std::optional<core::math::Vector3> toSnap;
        // Фильтр доступа для АНИМИРОВАННЫХ НАВ-ЛИНКОВ (detailed_search's access_pos/access_neg).
        // Эти маски гейтят ТОЛЬКО раскрытие линков —
        // обычные переходы через двери их не читают, поэтому destinationAllowed их не трогает.
        // Формула совпадает с NavLink:check_access. Оба нуля = линки не фильтруются.
        std::uint64_t accessRequired = 0;
        std::uint64_t accessForbidden = 0;
    };

    // A nav_segment as the original engine needs it: its centre (fallback position) plus the
    // pre-baked neighbour graph (neighbour segment id -> the door position to cross through).
    struct NavSegment {
        uint64_t id;
        core::math::Vector3 pos;
        bool enabled = true;
        // Per-access-type block bitmask. A segment is
        // blocked for a query filter when (blockedMask & filter) != 0 — independent of `enabled`:
        // a segment blocked only for "civilian" stays open for "cop". set_nav_segment_blocked_filter
        // writes this; 0 means unblocked for everyone.
        uint64_t blockedMask = 0;
        // Every ordinary door to a neighbour. Lua's coarse search selects among this list.
        std::unordered_map<uint64_t, std::vector<core::math::Vector3>> neighbourDoors;
        // Compatibility representative for existing direct C++ callers/tests.
        std::unordered_map<uint64_t, core::math::Vector3> neighbourDoor;
    };

    // Segment-graph owner. Callers provide raw quad (room) borders + doors through the nav-data
    // loading path, and NavField derives segment adjacency from that geometry. Consumers pull it
    // back out per segment through nav_segment_neighbours(id) for coarse pathfinding.
    class NavField {
    public:
        void clear();

        // Bumps topologyVersion() unconditionally (a room-set replacement always counts as a
        // topology change, even data-identical to the previous call — same discipline as
        // setDoors below).
        void setRooms(std::vector<NavRoom> rooms);

        // Read-only view of the currently loaded rooms, in setRooms' array order, with their
        // resolved (possibly auto-assigned) ids — lets callers/tests discover the ids setRooms
        // actually assigned without having to duplicate its id-resolution logic.
        [[nodiscard]] const std::vector<NavRoom>& rooms() const { return rooms_; }

        // Connected-component sizes of the ROOM graph (rooms joined by the stored doors), largest
        // first. This is the graph findDetailedPath actually searches, so it bounds what any
        // detailed search can reach — a failure reported as "no route" between two rooms means
        // exactly that they landed in different entries here. Diagnostic only; it walks every room
        // and door, so call it at load time, not per search. Nav links are NOT included: they are
        // registered later, by the mission, and are a separate expansion source in the search.
        [[nodiscard]] std::vector<std::size_t> roomComponentSizes() const;

        // Explicit room-to-room door topology. Rejects (skips,
        // does not store) any door whose lowRoom/highRoom is not a room id we currently know about
        // — the same permissive-no-op-on-unknown-id discipline as setSegmentEnabled/BlockedMask.
        // Replaces the whole door set (and its derived adjacency) on every call, same as setRooms
        // replacing the whole room set: doors reference room ids from the CURRENT setRooms call, so
        // call setRooms before setDoors. Bumps topologyVersion() unconditionally.
        void setDoors(std::vector<NavDoor> doors);

        // Inserts a segment, or merges its neighbours into an existing one (multiple doors between
        // the same two segments arrive as separate neighbour entries in the source data).
        void upsertSegment(const NavSegment& seg);

        // Bumps topologyVersion() when `id` is known (a real state change); no-op + no bump for
        // an unknown id, same permissive discipline as everywhere else in this class.
        void setSegmentEnabled(uint64_t id, bool enabled);

        // Backs quad_field:set_nav_segment_blocked_filter(id, mask) / is_nav_segment_blocked(id,
        // filter). No-op (does not create the segment) when id is unknown, matching the real
        // function which only ever touches an already-loaded segment. Bumps topologyVersion()
        // when `id` is known.
        void setSegmentBlockedMask(uint64_t id, uint64_t mask);
        [[nodiscard]] bool isSegmentBlocked(uint64_t id, uint64_t filter) const;

        // Point-in-room lookup — XY bounds AND height. Confirmed against quad_field's
        // find_nav_segment: a room only matches if pos is inside its
        // XY box AND the room's floor height at that XY (bilinear across its 4 corners) is within
        // 150 world units of pos.z, picking the closest such room. This matters wherever rooms on
        // different floors share XY footprint (multi-storey buildings) — XY-only matching there
        // picks an arbitrary floor. Falls back to the nearest room by 3D distance when none
        // satisfies both, then to 0 when there is no data at all.
        [[nodiscard]] uint64_t findNavSegment(const core::math::Vector3& pos) const;

        [[nodiscard]] core::math::Vector3 segmentPosition(uint64_t id) const;

        // Every crossing door grouped by neighbour, backing quad_field:nav_segment_neighbours.
        [[nodiscard]] const std::unordered_map<uint64_t, std::vector<core::math::Vector3>>&
        neighbourDoorsOf(uint64_t id) const;

        // One compatibility representative per neighbour for existing C++ callers.
        [[nodiscard]] const std::unordered_map<uint64_t, core::math::Vector3>& neighboursOf(uint64_t id) const;


        // Backs quad_field:is_nav_segment_enabled(id): reads the segment
        // struct's own enabled byte. Unknown segments read as enabled — matches every other
        // lookup here falling back to "permissive" for data we don't have.
        [[nodiscard]] bool isSegmentEnabled(uint64_t id) const;

        // True iff `id` is a segment we actually loaded AND it is not currently under an
        // in-effect obstacle. Unlike isSegmentEnabled (which reads unknown ids as permissively
        // "enabled"), this distinguishes "never had this segment" / "segment was removed" — the
        // exact question is_obstructed() answers by re-resolving a nav link's endpoint identity
        // in its spatial index. applyObstacle makes this false for the segments it affects — a
        // deliberate design choice: obstacle removal is tracked directly rather than through a
        // topology-reconciliation pass. For any segment id no obstacle currently covers, this
        // remains "always true for a segment id we ever upserted".
        [[nodiscard]] bool hasSegment(uint64_t id) const;

        // Is this room currently covered by an in-effect obstacle? The port equivalent of "room is
        // in its segment's blocked-room set".
        [[nodiscard]] bool isRoomBlocked(NavRoomId id) const;

        // The one predicate the original engine applies to a candidate room:
        //
        //     if (!seg[enabled]) return false;
        //     if (!seg[blockedRooms]) return true;
        //     return room NOT IN seg[blockedRooms];
        //
        // Used by the endpoint resolver (both passes), the door gate, and the off-mesh test — the
        // same three places the original engine uses it. Previously each of those tested isSegmentEnabled alone,
        // which is only half the rule.
        [[nodiscard]] bool isRoomPassable(const NavRoom& room) const;

        // NavLink::is_obstructed: true iff either endpoint ROOM is blocked. Reads
        // the link's resolved endpoint rooms, so it answers for links this field actually holds; an
        // id it does not know is not obstructed.
        [[nodiscard]] bool isNavLinkObstructed(std::uint64_t linkId) const;

        // Backs quad_field:random_position_in_nav_segment(id): picks a uniformly random room
        // belonging to the segment, then picks a
        // uniform random point in that room's XY box, height bilinear-interpolated the same way
        // findNavSegment does). Falls back to the segment's centre when it owns no rooms, exactly
        // like the real function does when its room count is zero. std::nullopt only when the
        // segment id itself is unknown.
        [[nodiscard]] std::optional<core::math::Vector3> randomPositionInSegment(uint64_t id) const;

        // Position reservation (quad_field's add/remove/move_position_reservation +
        // is_position_unreserved). A reservation blocks a query position only when: the two
        // spheres (query radius + reservation radius) overlap, the [startT, expireT] time windows
        // overlap (a negative bound means "unbounded" on that side), AND the two don't share the
        // same access filter (same-filter reservations never block each other).
        long long addPositionReservation(const core::math::Vector3& pos, float radius,
                                          float startT, float expireT, int filter, bool hasFilter);
        void removePositionReservation(long long id);
        void movePositionReservation(long long id, const core::math::Vector3& pos);
        [[nodiscard]] bool isPositionUnreserved(const core::math::Vector3& pos, float radius,
                                                 float startT, float expireT,
                                                 int filter, bool hasFilter) const;

        struct WalkabilityResult {
            bool blocked = false;
            core::math::Vector3 tracePos;
        };
        // Backs quad_field:test_walkability. The real function is a room-graph
        // sliding walk that hops from room to room across shared borders/doors, stopping at the
        // first border it can't cross — confirmed it reads the SAME per-room border floats
        // findNavSegment does (matching NavRoom's xNeg/xPos/yNeg/yPos layout exactly).
        // This reimplements the same OUTCOME (does the straight line from->to stay inside enabled
        // nav rooms the whole way, and if not, where does it first leave them) via fixed-step
        // sampling rather than porting the exact polygon-sliding bookkeeping — the callers (e.g.
        // CopLogicTravel's `local blocked = nav_manager:raycast(params)`) only consume the
        // blocked flag and the stop position, not the traversal algorithm itself.
        //
        // allowEntry mirrors the real function's `params.allow_entry`: it is read ONLY when
        // `from` itself does not resolve to a known room
        // (an "off-mesh" start). In that case allowEntry==false makes the real function return
        // blocked immediately with trace==from (no walk at all, no room search) — allowEntry==true
        // instead scans every room for the nearest from->to border crossing and starts the walk
        // there. When `from` IS inside a known room, allow_entry is never even read. Callers that
        // pass allow_entry=false (CopLogicTravel's straight-line probes) rely on this early-out to
        // treat an off-mesh start as "hit a wall right where I'm standing", not as failure to move.
        [[nodiscard]] WalkabilityResult testWalkability(const core::math::Vector3& from,
                                                          const core::math::Vector3& to,
                                                          bool allowEntry = true) const;

        // Topology-aware search: resolves
        // start/end ROOMS (not segments) via the same height-aware point-in-room lookup
        // findNavSegment uses, then BFS's the explicit room-door graph — never the flat
        // flat segment-neighbour graph the Lua-side coarse search walks, and never inferred from touching/overlapping room
        // AABBs. A destination room is only reachable when its owning segment is enabled, not
        // blocked for query.accessFilter, and (when query.allowedSegments is non-empty) in that
        // whitelist. Waypoints are each crossed door's midpoint, ending at the exact query.to
        // position; same start/end room is the synchronous {query.to} fast path. std::nullopt when
        // start/end don't resolve to a room, or no door-connected route exists — in particular,
        // two rooms with no explicit door between them are never connected, no matter how their
        // AABBs relate.
        [[nodiscard]] std::optional<std::vector<NavPathPoint>> findDetailedPath(
            const NavPathQuery& query) const;

        // True iff `from` and `to` resolve to the identical room id (the
        // exact condition the original engine uses to take detailed_search's
        // synchronous single-callback fast path -- "raw room-identity equality with no non-null
        // guard", so two positions that both fail to resolve to any room, id 0, also count as
        // "the same room" here). NavSearchService uses this to decide whether a
        // submitted search must complete synchronously within submit() rather than being queued
        // for update() -- the same distinction findDetailedPath's own same-room branch resolves
        // internally, exposed here as a cheap standalone check so a caller can make that timing
        // decision BEFORE running the full room-door BFS.
        [[nodiscard]] bool isSameRoom(const core::math::Vector3& from,
                                       const core::math::Vector3& to) const {
            return findRoomId(from) == findRoomId(to);
        }

        // Monotonic counter, bumped by any call that changes topology a search/reservation could
        // have been computed against (setRooms, setDoors, setSegmentEnabled,
        // setSegmentBlockedMask, applyObstacle, removeObstacleEffect, clearAll). A caller that
        // captured this value before starting a search can detect staleness by comparing it
        // after the fact — the original engine has NO such counter (no generation/version field
        // exists anywhere in the obstacle/topology functions), so this is a NEW mechanism this
        // port adds, not a ported one, to give NavSearchService something to compare against
        // instead of relying on the original engine's unresolved "read live state at query time"
        // ordering.
        [[nodiscard]] std::uint64_t topologyVersion() const { return topologyVersion_; }

        // Bumped ONLY by the two calls that can invalidate ROOM IDENTITIES: setRooms (which
        // replaces the room set and may reassign ids) and clear (which drops it entirely).
        //
        // This is the counter a queued search must check, not topologyVersion(). A search
        // captures its endpoints' room ids at submit time (NavPathQuery::fromRoom/toRoom, taken
        // from the caller's trackers); only a change to the room SET can make those ids name
        // something else. Every other topology change — a door opening, a segment blocked, an
        // obstacle appearing — leaves them valid, and the right answer there is to recompute
        // against current topology, which is also what the original engine does (it has no version
        // counter at all and reads live state at query time). Failing those searches instead answered
        // "no route" to every AI mid-search whenever anything moved anywhere on the map, and the
        // shipped Lua reads that as unreachable.
        [[nodiscard]] std::uint64_t roomGeneration() const { return roomGeneration_; }

        // Applies an obstacle's synchronous topology effect: disables every segment whose owning
        // room(s) intersect the given world-space AABB, and marks exactly those ROOMS blocked.
        //
        // This used to disable every SEGMENT the AABB touched, and mark it "obstructed" so
        // hasSegment() stopped reporting it. That was a documented approximation, and it was wrong
        // in a way that broke pathing outright: one gate or shutter switched off a whole nav
        // segment, so on a real level with several obstacles large regions became unroutable and
        // any AI whose route crossed them failed with "no route". The original engine blocks per
        // room — the segment carries an enabled flag AND a set of blocked rooms, two separate
        // fields, consulted together by the room-passability predicate.
        //
        // Multiple overlapping obstacles are reference-counted per room: a room already blocked by
        // another obstacle stays blocked until every obstacle covering it has been removed. Nothing
        // here touches any segment's enabled flag, so a segment disabled for an unrelated reason is
        // unaffected either way and there is no prior state to save and restore. Bumps
        // topologyVersion(). Returns the ids of the rooms THIS call blocked, so ObstacleField can
        // pass exactly that list back to removeObstacleEffect on removal.
        std::vector<std::uint64_t> applyObstacle(const core::math::Vector3& minCorner,
                                                  const core::math::Vector3& maxCorner);

        // Reverses exactly the ids `applyObstacle` returned to this caller: decrements each room's
        // obstruction refcount and unblocks it once the count reaches zero (no other obstacle still
        // covers it). Bumps topologyVersion() iff at least one room actually became unblocked.
        // Unknown ids (never returned by applyObstacle, or already fully restored) are silently
        // ignored, same permissive-no-op discipline as the rest of this class.
        void removeObstacleEffect(const std::vector<std::uint64_t>& affectedRooms);

        // Resets every subsystem NavField itself owns: rooms, doors, segments (including any
        // in-effect obstructions), and position reservations. Bumps topologyVersion(). Mirrors
        // QuadField::clear_all's OUTCOME for the subsystems attributable to NavField (nav-link
        // filter table, obstacle-presence set, obstacle AABB cache — none of which NavField stores
        // under those names) plus the others cleared by clear_all (tracker registry / script-data
        // store / position-reservation store / room-topology store). Rather than trying to
        // force-map onto the original engine's unattributed offset ranges, this resets
        // NavField's OWN subsystem boundaries — rooms_/doors_/roomDoors_, segments_ (and its
        // obstruction bookkeeping), and reservations_ — which is the right scope for a class that
        // doesn't own a tracker registry, script-data store, or nav-link filter table at all
        // (those live elsewhere: NavLink storage is WorldBinding.cpp's s_navLinks).
        void clearAll();

        // Which nav room (if any) contains `pos`, by the height-aware point-in-room test
        // (XY rectangle + 150u vertical tolerance) with NO nearest-room fallback — 0 == the
        // position resolves to no room, i.e. it is off the navmesh. Used by NavTracker:lost
        // (WorldBinding.cpp): a faithful stateless proxy for the original engine's
        // off-mesh flag. `findNavSegment` is unsuitable for that — its nearest-room fallback
        // never returns 0 while any room exists.
        [[nodiscard]] NavRoomId findRoomId(const core::math::Vector3& pos) const;

        // True iff `p` resolves to no *enabled, registered* nav room within the recovered 150u
        // vertical tolerance — i.e. `findRoomId(p) == 0`, OR it resolves to a room whose owning
        // segment is unknown (never registered) or currently disabled. An unknown segment is
        // treated as off-mesh, never as permissive on-mesh. The faithful stateless proxy for
        // the original engine's `move()` off-mesh flag: it resolves the tracker's position to an
        // ENABLED room via the XY-rectangle-inside + 150u vertical test and sets "lost" exactly
        // when no enabled room passes. Unlike bare `findRoomId`, this closes the
        // enabled-filter gap. Non-permissive: an unresolvable position is off-mesh (true).
        [[nodiscard]] bool isPositionOffMesh(const core::math::Vector3& p) const;

        // Is `pos` still inside THIS room, within `zTolerance` of its bilinear floor height?
        // The original engine's NavTracker::move runs exactly this test against the room the
        // tracker already holds and skips the whole room lookup when it passes — the hysteresis
        // that keeps a tracker's nav_segment stable while the unit walks around inside one room.
        // Its tolerance there is 100 units, NOT the 150 the room LOOKUP uses, so the caller passes
        // it explicitly rather than sharing one constant.
        // False for an unknown room id.
        [[nodiscard]] bool isPositionInRoom(NavRoomId id, const core::math::Vector3& pos,
                                            float zTolerance) const;

        // Nearest room by 3D distance to its clamped-XY point at that room's height there — the
        // port's stand-in for the original engine's expanding grid-ring snap search, which every
        // snapping caller falls back to when the strict test finds nothing. 0 only when there are
        // no rooms at all.
        [[nodiscard]] NavRoomId findNearestRoomId(const core::math::Vector3& pos) const;

        // The same snap, but also handing back the point itself: XY clamped into the room and z on
        // its bilinear floor — the original engine's entry point for an off-mesh query, which
        // NavTracker::move keeps in the tracker and `detailed_search` emits into the path. room == 0
        // only when there are no rooms at all, in which case `position` is the input unchanged.
        struct RoomSnap {
            NavRoomId room = 0;
            core::math::Vector3 position;
        };
        // `allowDisabled` mirrors the original engine's per-call flag: with it clear, rooms whose
        // segment is disabled are skipped in the
        // search, which is what detailed_search wants (both its call sites push 0). Cover
        // registration wants the opposite — NavigationManager:register_cover_units resolves each
        // cover with `create_nav_tracker(pos, true)` — so it passes true.
        [[nodiscard]] RoomSnap snapToNearestRoom(const core::math::Vector3& pos,
                                                 bool allowDisabled = false) const;

        // An animated nav link (quad_field:add_nav_link) as the room graph needs it: a ONE-WAY edge
        // out of the room containing `startPos` into the room containing `endPos`, crossed at
        // `endPos`. The original engine keeps these on the room itself — the search step walks the
        // current room's link list and expands each, matching the link's start room, taking its
        // end room and queueing its end position. Ladders, vaults and animated doorways are ONLY
        // reachable this way; a door-only graph silently has no route across them.
        struct NavLinkEdge {
            core::math::Vector3 startPos;
            core::math::Vector3 endPos;
            NavRoomId startRoom = 0;
            NavRoomId endRoom = 0;
            std::int64_t id = 0;   // the Lua-side link id, so one can be removed again
            // Маска доступа линка (quad_field:add_nav_link's `access`), ЧИСЛЕННО — та же
            // конвенция, что у NavLink:check_access в WorldBinding.cpp и у остальных точек
            // границы маски в этом порту.
            // Последний член с дефолтом: существующие позиционные инициализаторы
            // NavLinkEdge в тестах должны остаться валидными. 0 = линк ничего не требует
            // и ничего не несёт, то есть проходит любой фильтр.
            std::uint64_t access = 0;
            // add_nav_link's `chance`, quantised the way the original engine quantises it: 0..255, where 0 means
            // NEVER passable and 255 means always. Defaults to 255 so a link whose record never
            // carried a chance behaves exactly as it did before the roll existed — a default of 0
            // would silently kill every such link.
            std::uint8_t chance = 255;
        };
        // Replace the whole link set (rooms are resolved here, so call after setRooms).
        void setNavLinks(std::vector<NavLinkEdge> links);
        [[nodiscard]] const std::vector<NavLinkEdge>& navLinks() const { return navLinks_; }

        // The nav segment owning `id`, or 0 for an unknown room. NavTracker:nav_segment is a pure
        // read of the STORED room's segment (no recomputation, no snapping), so the tracker needs this
        // room -> segment step separately from any position lookup.
        [[nodiscard]] uint64_t segmentOfRoom(NavRoomId id) const;

    private:
        std::vector<NavLinkEdge> navLinks_;
        // start room -> indices into navLinks_ (the port's stand-in for the original engine's per-room link list).
        std::unordered_map<NavRoomId, std::vector<std::size_t>> roomLinks_;
        std::vector<NavRoom> rooms_;
        // Room id -> its index in rooms_. Maintained only by setRooms and clear(), the two calls
        // that can change rooms_; findRoomById reads it instead of scanning, which is what keeps
        // findDetailedPath's BFS from being quadratic in the level's room count.
        std::unordered_map<NavRoomId, std::size_t> roomIndex_;
        // Uniform XY grid over rooms_, the port's answer to the last of the linear scans: every
        // point query walked every room in the level, per unit, per frame. The original engine
        // calls this class a quad field precisely because it has a grid (it looks a position up
        // through cellX -> cellY -> room list before it looks at any room), and the cell lookup is
        // what turns findRoomId/findNavSegment from O(rooms) into O(rooms in one cell).
        //
        // This grid is an ACCELERATOR ONLY, not a semantic change: a room is registered in every
        // cell its XY rectangle overlaps, so the candidate set for a position is a superset of the
        // rooms that could possibly contain it, and the per-room test that follows is unchanged.
        // Results are therefore identical to the full scan it replaces, cell size included — which
        // is why cellSize_ is chosen from the data rather than having to match the original engine's.
        //
        // cellSize_ == 0 disables the index and every query falls back to scanning rooms_, which is
        // what an empty room set and any degenerate geometry get.
        float cellSize_ = 0.f;
        std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> cellIndex_;
        // Rooms whose footprint spans more cells than kMaxCellsPerRoom. Registering those cell by
        // cell is how a uniform grid blows up on one level-sized room, so they are held aside and
        // added to every candidate set instead. Correct either way; only the constant is a tuning
        // choice.
        std::vector<std::uint32_t> oversizedRooms_;
        // Bounds of the POPULATED cells, so snapToNearestRoom's ring search knows when it has
        // covered the whole grid and can stop instead of expanding forever.
        int gridMinX_ = 0, gridMaxX_ = 0, gridMinY_ = 0, gridMaxY_ = 0;
        static constexpr int kMaxCellsPerRoom = 256;
        void rebuildCellIndex();
        // One draw off linkChanceLcg_ against a link's quantised chance. `const` because the
        // queries that use it are; the LCG is mutable for the same reason rng_ is.
        [[nodiscard]] bool rollLinkChance(std::uint8_t chance) const;
        // Calls fn(room) for every room that could contain `pos`, through the grid when it is
        // built and over every room when it is not.
        template <typename F>
        void forEachCandidateRoom(const core::math::Vector3& pos, F&& fn) const;
        std::unordered_map<uint64_t, NavSegment> segments_;
        std::vector<NavDoor> doors_;
        std::unordered_map<NavRoomId, std::vector<std::size_t>> roomDoors_;
        std::uint64_t topologyVersion_ = 0;
        // Deterministic by construction -- see randomPositionInSegment for why a random_device
        // seed was the wrong default here. `mutable` because the query itself is const.
        mutable std::mt19937 rng_{20260922u};
        // The original engine's nav-link chance roll runs off one global LCG, advanced on every
        // link whose access test passed (`lcg = 1664525 * lcg + 1013904223`). It is kept here
        // rather than drawn from rng_ so the draw sequence matches the original engine's shape,
        // and seeded from a constant — its own static initialiser is all ones — so a level
        // replays identically between runs. clear() resets it.
        mutable std::uint32_t linkChanceLcg_ = 0xFFFFFFFFu;
        // See roomGeneration(): bumped only by setRooms and clear.
        std::uint64_t roomGeneration_ = 0;

        // Per-ROOM obstruction bookkeeping for applyObstacle/removeObstacleEffect, mirroring
        // the original engine's per-segment set of blocked rooms. Held as one flat room->refcount
        // map rather than a set per
        // segment because every consumer asks "is THIS room blocked", never "list the segment's
        // blocked rooms". The count lets overlapping obstacles compose: a room stays blocked until
        // all of them are removed.
        //
        // Nothing here touches the segment's own `enabled` flag. The original engine keeps the two
        // apart — the enabled byte and the blocked-room set are separate fields consulted together — and the
        // port used to conflate them, disabling a whole segment for one obstacle.
        std::unordered_map<NavRoomId, int> blockedRooms_;

        [[nodiscard]] const NavRoom* findRoomById(NavRoomId id) const;

        // The strict height-aware point-in-room test shared by findNavSegment's first pass and
        // findRoomId: XY rectangle containment AND floor height (bilinear across the room's 4
        // corners) within 150 world units of pos.z, picking the closest such room. Both callers
        // used to carry an exact copy of this loop; kept as one place so the two can't drift apart.
        [[nodiscard]] const NavRoom* findBestRoom(const core::math::Vector3& pos) const;

        struct PositionReservation {
            core::math::Vector3 pos;
            float radius = 0.f;
            float startT = -1.f;
            float expireT = -1.f;
            int filter = 0;
            bool hasFilter = false;
        };
        std::unordered_map<long long, PositionReservation> reservations_;
        long long nextReservationId_ = 0;

        // Uniform grid over reservations_, the same discipline as cellIndex_ over rooms_ above:
        // isPositionUnreserved used to scan every live reservation on every call, and
        // CoverField::passesAccessFilter calls it once per candidate per query, so a cover search
        // cost O(candidates * reservations). Bucketed by cell, a query only walks cells within
        // reach of its own radius plus the largest radius any reservation has ever held — an
        // upper bound kept deliberately monotonic (never shrunk on removal) so it can only widen
        // the search, never miss a reservation that could actually overlap.
        static constexpr float kReservationCellSize = 128.f;
        std::unordered_map<std::uint64_t, std::vector<long long>> reservationCellIndex_;
        float maxReservationRadius_ = 0.f;
        [[nodiscard]] static std::uint64_t reservationCellKey(int cx, int cy);
        void addToReservationGrid(long long id, const core::math::Vector3& pos);
        void removeFromReservationGrid(long long id, const core::math::Vector3& pos);
    };
}
