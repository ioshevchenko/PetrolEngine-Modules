#include "diesel/navigation/NavField.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <queue>
#include <random>
#include <unordered_set>

namespace world::navigation {
    using core::math::Vector3;

    void NavField::clear() {
        rooms_.clear();
        segments_.clear();
        doors_.clear();
        roomDoors_.clear();
        navLinks_.clear();
        roomLinks_.clear();
        reservations_.clear();
        nextReservationId_ = 0;
        reservationCellIndex_.clear();
        maxReservationRadius_ = 0.f;
        // Obstruction state must be reset here too, not only in clearAll(). Without it, a reset
        // path using clear() alone (or a fresh load_nav_data reload via setRooms with no explicit
        // clearAll()) could leave room ids marked blocked against freshly-loaded topology that has
        // nothing to do with the old obstruction -- and setRooms reassigns ids, so a brand new room
        // could inherit a stale block purely by reusing an id.
        blockedRooms_.clear();
        roomIndex_.clear();
        linkChanceLcg_ = 0xFFFFFFFFu;
        cellIndex_.clear();
        oversizedRooms_.clear();
        cellSize_ = 0.f;
        // The room set is gone, so every room id a queued search captured is meaningless.
        // See NavField::roomGeneration().
        ++roomGeneration_;
        // clear() wipes rooms, doors, segments and reservations at once — the largest topology
        // change this class has. A search queued against the old graph must not be allowed to
        // complete as though nothing moved, and NavSearchService's only way to know is this
        // counter. clearAll() used to supply the bump on clear()'s behalf, which silently left
        // every OTHER caller of clear() (clearWorldStubs among them) invisible to that check.
        ++topologyVersion_;
    }

    void NavField::setRooms(std::vector<NavRoom> rooms) {
        // Assign deterministic one-based ids to any room left at the default 0, and to any room
        // whose given nonzero id collides with one already assigned earlier in this same call —
        // see NavRoomId's doc comment. `nextCandidate` is probed forward (not just computed as
        // `index + 1`) so a reassignment can never collide with an id claimed by an EARLIER room
        // in the same call — e.g. rooms [{id=2}, {id=0}]: room 1's naive index-based candidate
        // would also be 2 (index 1 + 1), colliding with room 0's explicit id; probing finds the
        // next actually-free id (1) instead.
        // Pre-pass: register every EXPLICIT nonzero id first, before any auto-assignment happens,
        // so explicit ids are authoritative regardless of input order. Without this, a room needing
        // auto-assignment (id==0, or a duplicate) processed BEFORE a later room with an explicit
        // nonzero id the auto-assign logic would otherwise pick can steal that id first, silently
        // forcing the later room's explicit id to be reassigned instead — the same silent-misrouting
        // failure class as the original explicit/auto-assign collision this function already guards
        // against, just reachable through input order instead of a literal collision.
        std::unordered_set<NavRoomId> seenIds;
        for (const auto& r : rooms)
            if (r.id != 0) seenIds.insert(r.id);

        NavRoomId nextCandidate = 1;
        std::unordered_set<NavRoomId> assignedIds;
        for (auto& r : rooms) {
            if (r.id != 0 && !assignedIds.contains(r.id)) {
                assignedIds.insert(r.id);
                continue;
            }
            while (seenIds.contains(nextCandidate) || assignedIds.contains(nextCandidate)) ++nextCandidate;
            r.id = nextCandidate;
            seenIds.insert(nextCandidate);
            assignedIds.insert(nextCandidate);
            ++nextCandidate;
        }
        rooms_ = std::move(rooms);
        // The room set was just replaced and ids may have been reassigned above, so a room id a
        // queued search captured can now name a different room. See NavField::roomGeneration().
        ++roomGeneration_;
        // id -> index into rooms_, so findRoomById is a lookup rather than a scan. Rebuilt here
        // because setRooms is the only place rooms_ changes (and it may have just reassigned ids
        // above), which is what keeps the map from ever describing a room set that no longer exists.
        roomIndex_.clear();
        roomIndex_.reserve(rooms_.size());
        for (std::size_t i = 0; i < rooms_.size(); ++i) roomIndex_[rooms_[i].id] = i;
        // Same lifetime rule as roomIndex_: rebuilt by the only call that mutates rooms_, dropped
        // by clear(), so it can never outlive the room set it describes.
        rebuildCellIndex();
        // Door endpoints reference room ids from THIS room set; a stale door set from a previous
        // setRooms call could silently reference the wrong rooms once ids are reassigned.
        doors_.clear();
        roomDoors_.clear();
        ++topologyVersion_;
    }

    void NavField::setDoors(std::vector<NavDoor> doors) {
        std::unordered_set<NavRoomId> knownIds;
        knownIds.reserve(rooms_.size());
        for (const auto& r : rooms_) knownIds.insert(r.id);

        doors_.clear();
        roomDoors_.clear();
        for (const auto& door : doors) {
            if (!knownIds.contains(door.lowRoom) || !knownIds.contains(door.highRoom)) continue;
            const std::size_t idx = doors_.size();
            doors_.push_back(door);
            roomDoors_[door.lowRoom].push_back(idx);
            roomDoors_[door.highRoom].push_back(idx);
        }
        ++topologyVersion_;
    }

    void NavField::setNavLinks(std::vector<NavLinkEdge> links) {
        navLinks_.clear();
        roomLinks_.clear();
        for (auto& link : links) {
            // Both ends resolve through the SNAPPING resolver, not strict containment. The nav
            // link constructor uses the same two-pass strict-then-ring-snap resolver detailed_search
            // uses for its endpoints, once per end, and then stores endPos -- the SNAPPED one --
            // as the link's end position, while the start position is kept exactly as given. That
            // asymmetry is reproduced below.
            //
            // This used to be strict findRoomId on both ends, dropping any link whose endpoint did
            // not land inside a room. Nav links are hand-placed in the editor and normally sit just
            // off the floor, so in practice that discarded most of them -- and nav links are what
            // joins regions the door graph leaves separate. A level would load with its room graph
            // in islands (961 rooms as 797+68+22+19+... on one real map) and any AI whose route
            // crossed an island boundary failed with "no route", silently: a hostage escort that
            // walked partway and then dropped, a team-mate that never left its spawn.
            const auto resolve = [this](const Vector3& pos) -> std::pair<NavRoomId, Vector3> {
                if (const NavRoomId strict = findRoomId(pos); strict != 0) return {strict, pos};
                const RoomSnap snap = snapToNearestRoom(pos);
                return {snap.room, snap.room != 0 ? snap.position : pos};
            };
            const auto [startRoom, startSnap] = resolve(link.startPos);
            const auto [endRoom, endSnap] = resolve(link.endPos);
            (void)startSnap;                 // the original engine keeps the start position verbatim
            link.startRoom = startRoom;
            link.endRoom = endRoom;
            link.endPos = endSnap;           // the original engine writes the snapped point back
            // A link with no room at either end cannot be an edge. The original engine stores such
            // a link with a null room pointer rather than dropping it, but it can never be traversed
            // either way, and keeping it here would only add an unreachable entry to roomLinks_. Same-room links
            // ARE kept, unlike before: the original engine does not special-case them, and tryEdge already
            // rejects a room it has reached, so they cost one lookup and change no outcome.
            if (link.startRoom == 0 || link.endRoom == 0) continue;
            roomLinks_[link.startRoom].push_back(navLinks_.size());
            navLinks_.push_back(link);
        }
        ++topologyVersion_;
    }

    void NavField::upsertSegment(const NavSegment& seg) {
        auto [it, inserted] = segments_.try_emplace(seg.id, seg);
        // Keep hand-built legacy NavSegments (which only populate neighbourDoor) usable by
        // promoting each representative to the new all-door collection on insertion.
        for (const auto& [neighbourId, doorPos] : it->second.neighbourDoor)
            if (it->second.neighbourDoors[neighbourId].empty())
                it->second.neighbourDoors[neighbourId].push_back(doorPos);
        if (inserted) {
            ++topologyVersion_;
            return;
        }
        it->second.pos = seg.pos;
        for (const auto& [neighbourId, doorPositions] : seg.neighbourDoors) {
            auto& existing = it->second.neighbourDoors[neighbourId];
            for (const auto& doorPos : doorPositions) {
                // Skip a door we already hold at this exact position. load_nav_data upserts the
                // same segment more than once — once for the segment itself, then again for each
                // door while deriving adjacency — so appending unconditionally made every reload
                // duplicate the whole door list, wasting memory and lengthening the coarse search's
                // per-neighbour min_element scan. Deliberately an exact-position match, NOT a
                // collapse by neighbour id: two genuinely separate doors between the same pair of
                // segments are real level topology and both must survive.
                const bool alreadyPresent =
                    std::any_of(existing.begin(), existing.end(),
                                [&doorPos](const Vector3& have) {
                                    return have.x == doorPos.x && have.y == doorPos.y
                                        && have.z == doorPos.z;
                                });
                if (!alreadyPresent) existing.push_back(doorPos);
            }
        }
        for (const auto& [neighbourId, doorPos] : seg.neighbourDoor)
            it->second.neighbourDoor[neighbourId] = doorPos;
        // An upsert that merged new doors into an existing segment changed the graph a queued
        // search may have been reasoned against, same as an insertion.
        ++topologyVersion_;
    }

    void NavField::setSegmentEnabled(uint64_t id, bool enabled) {
        if (const auto it = segments_.find(id); it != segments_.end()) {
            it->second.enabled = enabled;
            ++topologyVersion_;
        }
    }

    void NavField::setSegmentBlockedMask(uint64_t id, uint64_t mask) {
        if (const auto it = segments_.find(id); it != segments_.end()) {
            it->second.blockedMask = mask;
            ++topologyVersion_;
        }
    }

    bool NavField::isSegmentBlocked(uint64_t id, uint64_t filter) const {
        const auto it = segments_.find(id);
        return it != segments_.end() && (it->second.blockedMask & filter) != 0;
    }

    namespace {
        float lerp(float a, float b, float t) { return a + (b - a) * t; }

        // Bilinear floor height at (x,y) from the room's 4 corner heights — matches
        // quad_field::find_nav_segment exactly.
        float roomHeightAt(const NavRoom& r, float x, float y) {
            const float tx = (r.xPos != r.xNeg) ? (x - r.xNeg) / (r.xPos - r.xNeg) : 0.f;
            const float ty = (r.yPos != r.yNeg) ? (y - r.yNeg) / (r.yPos - r.yNeg) : 0.f;
            const float atXPos = lerp(r.heightXpYn, r.heightXpYp, ty);
            const float atXNeg = lerp(r.heightXnYn, r.heightXnYp, ty);
            return lerp(atXNeg, atXPos, tx);
        }

        // Та же формула, что check_access и NavLink:check_access
        // в WorldBinding.cpp: линк проходит, если не несёт ни одного запрещённого бита
        // и несёт все требуемые.
        bool linkAccessAllowed(std::uint64_t access, std::uint64_t required, std::uint64_t forbidden) {
            return (access & forbidden) == 0 && (required & access) == required;
        }
    }

    namespace {
        // Cell coordinates pack into one key; the halves are int32 so negative world coordinates
        // keep working without an origin offset.
        inline std::uint64_t packCell(int cx, int cy) {
            return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32)
                 | static_cast<std::uint32_t>(cy);
        }
        inline int cellCoord(float v, float cellSize) {
            return static_cast<int>(std::floor(v / cellSize));
        }
    }

    void NavField::rebuildCellIndex() {
        cellIndex_.clear();
        oversizedRooms_.clear();
        cellSize_ = 0.f;
        gridMinX_ = gridMaxX_ = gridMinY_ = gridMaxY_ = 0;
        if (rooms_.empty()) return;

        // Cell size from the data: the mean room footprint, so a typical room lands in a handful of
        // cells. Bounded on both ends because one absurd room must not drive the whole grid, and a
        // near-zero size would make cellCoord overflow.
        double extentSum = 0.0;
        std::size_t counted = 0;
        for (const auto& r : rooms_) {
            const float w = r.xPos - r.xNeg, h = r.yPos - r.yNeg;
            if (!std::isfinite(w) || !std::isfinite(h) || w <= 0.f || h <= 0.f) continue;
            extentSum += 0.5 * (static_cast<double>(w) + static_cast<double>(h));
            ++counted;
        }
        if (counted == 0) return;   // nothing measurable: leave the index off, scan rooms_
        cellSize_ = static_cast<float>(std::clamp(extentSum / static_cast<double>(counted), 50.0, 20000.0));

        for (std::uint32_t i = 0; i < rooms_.size(); ++i) {
            const NavRoom& r = rooms_[i];
            // Degenerate or non-finite bounds would produce an EMPTY cell range, which would drop
            // the room out of every candidate set and silently change results. Such a room goes in
            // the always-considered list instead.
            if (!std::isfinite(r.xNeg) || !std::isfinite(r.xPos) || !std::isfinite(r.yNeg)
                || !std::isfinite(r.yPos) || r.xPos < r.xNeg || r.yPos < r.yNeg) {
                oversizedRooms_.push_back(i);
                continue;
            }
            const int x0 = cellCoord(r.xNeg, cellSize_), x1 = cellCoord(r.xPos, cellSize_);
            const int y0 = cellCoord(r.yNeg, cellSize_), y1 = cellCoord(r.yPos, cellSize_);
            const long long cells = (static_cast<long long>(x1) - x0 + 1)
                                  * (static_cast<long long>(y1) - y0 + 1);
            if (cells > kMaxCellsPerRoom) { oversizedRooms_.push_back(i); continue; }
            for (int cx = x0; cx <= x1; ++cx)
                for (int cy = y0; cy <= y1; ++cy) {
                    if (cellIndex_.empty()) {
                        gridMinX_ = gridMaxX_ = cx;
                        gridMinY_ = gridMaxY_ = cy;
                    } else {
                        gridMinX_ = std::min(gridMinX_, cx); gridMaxX_ = std::max(gridMaxX_, cx);
                        gridMinY_ = std::min(gridMinY_, cy); gridMaxY_ = std::max(gridMaxY_, cy);
                    }
                    cellIndex_[packCell(cx, cy)].push_back(i);
                }
        }
    }

    template <typename F>
    void NavField::forEachCandidateRoom(const Vector3& pos, F&& fn) const {
        if (cellSize_ <= 0.f || !std::isfinite(pos.x) || !std::isfinite(pos.y)) {
            for (const auto& r : rooms_) fn(r);
            return;
        }
        const auto it = cellIndex_.find(packCell(cellCoord(pos.x, cellSize_), cellCoord(pos.y, cellSize_)));
        if (it != cellIndex_.end())
            for (const std::uint32_t idx : it->second) fn(rooms_[idx]);
        for (const std::uint32_t idx : oversizedRooms_) fn(rooms_[idx]);
    }

    const NavRoom* NavField::findBestRoom(const Vector3& pos) const {
        // XY bounds AND height within 150 units (the real engine's tolerance) — picking the
        // closest match lets rooms stacked on different floors with the same XY footprint
        // resolve to the right one instead of an arbitrary floor.
        const NavRoom* best = nullptr;
        float bestDz = 0.f;
        forEachCandidateRoom(pos, [&](const NavRoom& r) {
            if (pos.x < r.xNeg || pos.x > r.xPos || pos.y < r.yNeg || pos.y > r.yPos) return;
            const float dz = std::fabs(roomHeightAt(r, pos.x, pos.y) - pos.z);
            if (dz >= 150.f) return;
            if (!best || dz < bestDz) { best = &r; bestDz = dz; }
        });
        return best;
    }

    uint64_t NavField::findNavSegment(const Vector3& pos) const {
        if (const NavRoom* best = findBestRoom(pos)) return best->segment;

        // No room satisfied both criteria (or pos is outside every room's XY box): fall back to
        // the nearest room by 3D distance to its clamped-XY point at that room's height there.
        const NavRoom* nearestRoom = nullptr;
        float bestD2 = 0.f;
        for (const auto& r : rooms_) {
            const float cx = std::clamp(pos.x, r.xNeg, r.xPos);
            const float cy = std::clamp(pos.y, r.yNeg, r.yPos);
            const float cz = roomHeightAt(r, cx, cy);
            const float dx = pos.x - cx, dy = pos.y - cy, dz = pos.z - cz;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (!nearestRoom || d2 < bestD2) { nearestRoom = &r; bestD2 = d2; }
        }
        if (nearestRoom) return nearestRoom->segment;

        // No rooms at all: nearest segment centre, then 0.
        uint64_t bestSeg = 0;
        float bestSegD2 = 0.f;
        for (const auto& [id, seg] : segments_) {
            const float dx = pos.x - seg.pos.x, dy = pos.y - seg.pos.y, dz = pos.z - seg.pos.z;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (bestSeg == 0 || d2 < bestSegD2) { bestSeg = id; bestSegD2 = d2; }
        }
        return bestSeg;
    }

    Vector3 NavField::segmentPosition(uint64_t id) const {
        if (const auto it = segments_.find(id); it != segments_.end()) return it->second.pos;
        return Vector3{};
    }

    const std::unordered_map<uint64_t, Vector3>& NavField::neighboursOf(uint64_t id) const {
        static const std::unordered_map<uint64_t, Vector3> kEmpty;
        const auto it = segments_.find(id);
        return it != segments_.end() ? it->second.neighbourDoor : kEmpty;
    }

    const std::unordered_map<uint64_t, std::vector<Vector3>>& NavField::neighbourDoorsOf(uint64_t id) const {
        static const std::unordered_map<uint64_t, std::vector<Vector3>> kEmpty;
        const auto it = segments_.find(id);
        return it != segments_.end() ? it->second.neighbourDoors : kEmpty;
    }

    NavRoomId NavField::findRoomId(const Vector3& pos) const {
        // Same height-aware point-in-room lookup findNavSegment's first pass uses (findBestRoom),
        // but returning the ROOM identity, not its owning segment, and with no nearest-room
        // fallback: an off-mesh query position must not silently snap into some room's topology.
        const NavRoom* best = findBestRoom(pos);
        return best ? best->id : NavRoomId{0};
    }

    bool NavField::isPositionOffMesh(const Vector3& p) const {
        // Reuse findRoomId's XY-rect + 150u vertical point-in-room test (no duplication, no new
        // tolerance constant), then additionally require the resolved room's owning segment to be
        // enabled — the original engine's move() only accepts an ENABLED room.
        // isSegmentEnabled() is the port equivalent of its per-room
        // is_nav_segment_enabled test; it reads unknown segments as enabled, same
        // permissive fallback the rest of NavField uses for data it doesn't have.
        const NavRoomId roomId = findRoomId(p);
        if (roomId == 0) return true;
        const NavRoom* room = findRoomById(roomId);
        if (!room) return true;
        // Room resolved -- but its owning segment must ACTUALLY EXIST (hasSegment), and the room
        // itself must pass the original engine's candidate test (segment enabled AND room not
        // blocked by an obstacle). A room whose segment id was never registered is an
        // unregistered state, which for an off-mesh predicate must resolve to off-mesh (return
        // true), never to a permissive "on mesh" -- the same non-permissive discipline
        // NavTracker:lost requires.
        return !hasSegment(room->segment) || !isRoomPassable(*room);
    }

    bool NavField::isPositionInRoom(NavRoomId id, const Vector3& pos, float zTolerance) const {
        const NavRoom* r = findRoomById(id);
        if (!r) return false;
        if (pos.x < r->xNeg || pos.x > r->xPos || pos.y < r->yNeg || pos.y > r->yPos) return false;
        return std::fabs(roomHeightAt(*r, pos.x, pos.y) - pos.z) < zTolerance;
    }

    NavField::RoomSnap NavField::snapToNearestRoom(const Vector3& pos, bool allowDisabled) const {
        RoomSnap out;
        out.position = pos;
        // The last of the linear scans, and the one the grid cannot answer with a single cell
        // lookup: the nearest room can sit any distance away. It is an expanding ring search
        // instead — the same shape the original engine uses in its resolver's second pass — stopping once the
        // next ring's minimum possible XY distance already exceeds the best distance found. That
        // bound is sound because the metric is 3D and 3D distance >= XY distance, so a ring that
        // cannot beat the best on XY alone cannot beat it at all.
        //
        // Ties are broken by room INDEX, not by visit order, so the answer is identical to the full
        // scan this replaces (which kept the first of any equal-distance pair) no matter what order
        // the rings hand rooms over in.
        std::size_t nearestIdx = rooms_.size();
        float bestD2 = 0.f;
        const auto consider = [&](std::size_t i) {
            const NavRoom& r = rooms_[i];
            // The original engine's resolver filters candidates in BOTH passes, not just the strict
            // one: detailed_search calls it with its "allow disabled" argument at 0, so every
            // room the outward ring search touches must pass the room-passability predicate,
            // `segment.enabled && !segment.blockedSet.contains(room)`. The port applied it only to
            // the strict lookup (isPositionOffMesh), so a
            // position could be snapped INTO a disabled room; findDetailedPath's destinationAllowed
            // then refuses that same room and the search fails with no route — a failure the port
            // manufactured for itself. Unknown segment ids stay permissive, same as everywhere else
            // in this class (isSegmentEnabled reads them as enabled); an obstacle-suppressed
            // segment is already reported disabled by applyObstacle.
            if (!allowDisabled && !isRoomPassable(r)) return;
            const float cx = std::clamp(pos.x, r.xNeg, r.xPos);
            const float cy = std::clamp(pos.y, r.yNeg, r.yPos);
            // Two different heights, because the original engine uses two. The one that RANKS
            // candidates is the mean of the room's opposite corners — its ring pass measures
            // `(h[3] + h[0]) * 0.5` against pos.z, a single representative height per room, not a
            // per-point one. The one EMITTED as the snap position is the bilinear height at the
            // clamped point, which is what it writes into the caller's snap slot. The port used the
            // bilinear value for both, which ranks a sloped room by the corner nearest in XY rather
            // than by the room as a whole and so can prefer a different room than the original engine.
            const float rankZ = (r.heightXnYn + r.heightXpYp) * 0.5f;
            const float cz = roomHeightAt(r, cx, cy);
            const float dx = pos.x - cx, dy = pos.y - cy, dz = pos.z - rankZ;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (nearestIdx == rooms_.size() || d2 < bestD2
                || (d2 == bestD2 && i < nearestIdx)) {
                nearestIdx = i;
                bestD2 = d2;
                out.position = {cx, cy, cz};
            }
        };

        if (cellSize_ <= 0.f || cellIndex_.empty() || !std::isfinite(pos.x) || !std::isfinite(pos.y)) {
            for (std::size_t i = 0; i < rooms_.size(); ++i) consider(i);
        } else {
            // Rooms the grid could not bucket are candidates at every distance, so they seed the
            // best-so-far before any ring is walked — that is what makes the stopping bound safe.
            for (const std::uint32_t idx : oversizedRooms_) consider(idx);

            const int cx0 = static_cast<int>(std::floor(pos.x / cellSize_));
            const int cy0 = static_cast<int>(std::floor(pos.y / cellSize_));
            // Expanding from ring 0 would cost one iteration per cell between pos and the grid,
            // which for a stray coordinate far outside the level is millions of empty lookups. Skip
            // straight to the first ring that can touch a populated cell, and stop at the last one
            // that can: both are pure bookkeeping on the grid bounds, so no candidate is missed.
            const int firstRing = std::max(0, std::max(std::max(gridMinX_ - cx0, cx0 - gridMaxX_),
                                                       std::max(gridMinY_ - cy0, cy0 - gridMaxY_)));
            const int lastRing = std::max(std::max(std::abs(cx0 - gridMinX_), std::abs(cx0 - gridMaxX_)),
                                          std::max(std::abs(cy0 - gridMinY_), std::abs(cy0 - gridMaxY_)));
            for (int ring = firstRing; ring <= lastRing; ++ring) {
                if (nearestIdx != rooms_.size() && ring > 1) {
                    // Every cell from this ring outward is at least (ring - 1) whole cells away in
                    // XY from pos's own cell. Once that gap alone already loses to the best found,
                    // nothing further out can win — the metric is 3D and 3D distance >= XY distance.
                    const float gap = static_cast<float>(ring - 1) * cellSize_;
                    if (gap * gap > bestD2) break;
                }
                // The first ring processed must cover its whole square, because the rings inside it
                // were skipped rather than walked. Every later ring only adds its border.
                const bool borderOnly = ring > firstRing;
                for (int cx = std::max(cx0 - ring, gridMinX_); cx <= std::min(cx0 + ring, gridMaxX_); ++cx)
                    for (int cy = std::max(cy0 - ring, gridMinY_); cy <= std::min(cy0 + ring, gridMaxY_); ++cy) {
                        if (borderOnly && cx != cx0 - ring && cx != cx0 + ring
                            && cy != cy0 - ring && cy != cy0 + ring) continue;
                        const auto it = cellIndex_.find(packCell(cx, cy));
                        if (it == cellIndex_.end()) continue;
                        for (const std::uint32_t idx : it->second) consider(idx);
                    }
            }
        }

        if (nearestIdx != rooms_.size()) out.room = rooms_[nearestIdx].id;
        return out;
    }

    std::vector<std::size_t> NavField::roomComponentSizes() const {
        std::vector<std::size_t> sizes;
        std::unordered_set<NavRoomId> seen;
        std::vector<NavRoomId> stack;
        for (const NavRoom& room : rooms_) {
            if (!seen.insert(room.id).second) continue;
            std::size_t size = 0;
            stack.push_back(room.id);
            while (!stack.empty()) {
                const NavRoomId cur = stack.back();
                stack.pop_back();
                ++size;
                const auto it = roomDoors_.find(cur);
                if (it == roomDoors_.end()) continue;
                for (const std::size_t doorIdx : it->second) {
                    const NavDoor& door = doors_[doorIdx];
                    const NavRoomId other = (door.lowRoom == cur) ? door.highRoom : door.lowRoom;
                    if (seen.insert(other).second) stack.push_back(other);
                }
            }
            sizes.push_back(size);
        }
        std::sort(sizes.begin(), sizes.end(), std::greater<>{});
        return sizes;
    }

    NavRoomId NavField::findNearestRoomId(const Vector3& pos) const {
        return snapToNearestRoom(pos).room;
    }

    uint64_t NavField::segmentOfRoom(NavRoomId id) const {
        const NavRoom* r = findRoomById(id);
        return r ? r->segment : 0;
    }

    const NavRoom* NavField::findRoomById(NavRoomId id) const {
        // Was a linear scan over every room. findDetailedPath's BFS calls this through tryEdge on
        // EVERY candidate edge, which made a detailed search quadratic in the level's room count.
        // roomIndex_ is rebuilt by setRooms (the only call that mutates rooms_) and dropped by
        // clear(), so it cannot outlive the room set it describes.
        const auto it = roomIndex_.find(id);
        return it == roomIndex_.end() ? nullptr : &rooms_[it->second];
    }

    bool NavField::rollLinkChance(std::uint8_t chance) const {
        // The tail of the nav-link admission test, immediately after the access masks pass:
        //
        //     if (chance == 0) -> NOT passable          (the if-body is skipped, result stays 0)
        //     lcg = 1664525 * lcg + 1013904223;
        //     if (chance >= (float)(uint32)lcg * 2.3283064e-10f * 255)
        //         -> passable
        //
        // The scale is 255, and 2.3283064e-10 is 1/2^32, so the draw is uniform in [0,1) and
        // the admission probability is exactly chance/255. The two clamps add_nav_link applies when
        // it quantises the Lua argument (a nonzero chance never rounds down to 0; a chance below 1
        // never rounds up to 255) exist precisely because 0 and 255 are the absolute cases here.
        if (chance == 0) return false;
        if (chance == 255) return true;   // always passes; short-circuited so it draws nothing
        linkChanceLcg_ = 1664525u * linkChanceLcg_ + 1013904223u;
        const float r = static_cast<float>(linkChanceLcg_) * 2.3283064e-10f;
        return static_cast<float>(chance) >= r * 255.f;
    }

    std::optional<std::vector<NavPathPoint>> NavField::findDetailedPath(const NavPathQuery& query) const {
        struct Endpoint {
            NavRoomId room = 0;
            Vector3 snap;
            bool snapped = false;
        };
        const auto resolveEndpoint = [this](const Vector3& pos) {
            Endpoint endpoint;
            endpoint.snap = pos;
            // Strict pass, then nearest-room snap — the two passes of the original engine's
            // resolver. The snap used to be open-coded here, an exact second copy of
            // snapToNearestRoom that therefore missed the disabled-room filter when it was added
            // there.
            //
            // detailed_search records a nearest room entry point when an endpoint misses strict
            // XY/height containment. The snapped point is clamped into that room and lies on its
            // bilinear floor, so subsequent room-door traversal starts from a real topology
            // identity instead of failing a tied hostage that is a few units off-floor.
            //
            // The strict pass is deliberately NOT given the disabled-room filter that the original
            // engine's is (it passes no disabled-room filtering to either pass). Doing so makes a
            // request whose destination lies inside an obstacle-blocked segment snap out to the
            // nearest open room and succeed, instead of failing — which is what the original engine
            // does, but it rewrites what add_obstacle means for pathing and is a gameplay call, not
            // a bug fix. This is a known divergence; the filter below is the half that only ever
            // removes a failure.
            endpoint.room = findRoomId(pos);
            if (endpoint.room != 0) return endpoint;

            const RoomSnap snap = snapToNearestRoom(pos);
            if (snap.room != 0) {
                endpoint.room = snap.room;
                endpoint.snap = snap.position;
                endpoint.snapped = true;
            }
            return endpoint;
        };

        // A caller-supplied room identity wins outright — that is the original engine's tracker
        // path (detailed_search reads the room out of the tracker and never looks the position up
        // again), and such a room is a resolved fact, not this function's own guess at an off-mesh point.
        const auto endpointFor = [&](const Vector3& pos, NavRoomId room,
                                     const std::optional<Vector3>& snap) {
            if (room == 0) return resolveEndpoint(pos);
            Endpoint e;
            e.room = room;
            e.snap = snap.value_or(pos);
            e.snapped = snap.has_value();
            return e;
        };
        Endpoint start = endpointFor(query.from, query.fromRoom, query.fromSnap);
        Endpoint end = endpointFor(query.to, query.toRoom, query.toSnap);
        // There was a further rule here: two endpoints that this function snapped ITSELF failed the
        // whole query, on the reading that the original engine's same-room branch compares two
        // UNRESOLVED rooms as 0 == 0 and that copying it would straight-line a hostage through
        // walls. The real engine disproves the premise. detailed_search resolves each endpoint
        // through its snap resolver with the snap slot pre-set and the strict-only flag clear,
        // so its ring search grows until it finds a room: neither endpoint can come back
        // unresolved, and the same-room branch only ever fires for two points that landed in ONE
        // room — one convex nav cell, straight-line walkable by construction. Two snapped endpoints
        // in DIFFERENT rooms get an ordinary queued door search from the original engine, so they
        // get the Dijkstra below from us. Refusing them instead is what failed an escort's
        // advance_path whenever its destination came off a coarse path as a nav-SEGMENT position,
        // which need not lie strictly inside any room.
        //
        // What remains is the case the original engine cannot express at all: a field with no
        // rooms to snap to.
        if (start.room == 0 || end.room == 0) return std::nullopt;
        // Same-room fast path (the original engine's identity match is synchronous
        // {pos_from, pos_to}, no queued work). Deliberately NOT delegated to the segment-only
        // segment identity: two rooms can share a segment yet have no door, so segment identity alone must
        // never be treated as "same room".
        if (start.room == end.room) {
            std::vector<NavPathPoint> waypoints;
            if (start.snapped) waypoints.push_back({start.snap});
            if (end.snapped) waypoints.push_back({end.snap});
            waypoints.push_back({query.to});
            return waypoints;
        }

        const std::unordered_set<uint64_t> allowed(query.allowedSegments.begin(),
                                                     query.allowedSegments.end());
        // The destination-room predicate, plus this port's two extra filters (the
        // per-access-type blocked mask and the caller's nav_segs whitelist).
        //
        // `escapeSegment` is the original engine's one exception, computed per expansion step by
        // the search driver: when the room being expanded is itself closed (segment disabled, or
        // the room blocked by an obstacle), the search may still step into rooms of the START
        // room's segment. It lets an AI standing inside a closed area walk out of it, while still
        // refusing to route through other closed areas. The original engine writes 0 there in the
        // normal case, and a segment id is never 0, so the exception simply never fires then.
        const auto destinationAllowed = [&](const NavRoom& destRoom, std::uint64_t escapeSegment) {
            // escapeSegment == 0 means "no escape active", NOT "escape into segment 0" -- a room
            // whose segment never resolved at load (load_nav_data's own "rooms with NO segment"
            // diagnostic) legitimately has destRoom.segment == 0, and without the explicit != 0
            // guard that room would satisfy destRoom.segment == escapeSegment by accident and be
            // treated as passable even while blocked by an obstacle.
            if (!isRoomPassable(destRoom) && (escapeSegment == 0 || destRoom.segment != escapeSegment))
                return false;
            if (isSegmentBlocked(destRoom.segment, query.accessFilter)) return false;
            if (!allowed.empty() && !allowed.contains(destRoom.segment)) return false;
            return true;
        };
        const auto escapeSegmentFor = [&](NavRoomId roomId) -> std::uint64_t {
            const NavRoom* room = findRoomById(roomId);
            if (room != nullptr && isRoomPassable(*room)) return 0;
            const NavRoom* startRoom = findRoomById(start.room);
            return startRoom != nullptr ? startRoom->segment : 0;
        };

        // Search over the EXPLICIT room-door graph only — never inferred from AABB adjacency.
        // Parent room + the point crossed to enter it reconstruct the waypoint chain once the
        // target room is popped.
        //
        // GREEDY BEST-FIRST, ordered by the SQUARED straight-line distance from the crossing point
        // to the search's target. Not breadth-first, and not Dijkstra over accumulated length —
        // this matches the original engine:
        //
        //   The queue driver keeps a frontier, a ring buffer of 28-byte records whose leading
        //   field is a float. Expansion runs the door callback and then the current room's link
        //   list, and every candidate produced is inserted into the frontier at the first index
        //   whose leading float is greater — an ordered insert. The driver then pops the HEAD,
        //   i.e. the smallest key, and stops when its room equals the goal.
        //
        //   The link expansion computes that key:
        //       v9  = link end position    // the crossing point
        //       v12 = search target
        //       key = (v9.x-v12.x)^2 + (v9.y-v12.y)^2 + (v9.z-v12.z)^2
        //   A pure heuristic to the goal, with no g-term: greedy best-first.
        //
        // Consequences worth stating, because they are surprising and they are the original
        // engine's:
        //   - The route is NOT guaranteed shortest, and not guaranteed fewest-doors. Greedy
        //     best-first walks toward the goal and can commit to a detour it never revises. That is
        //     the honest source of "AI sometimes takes a strange way round".
        //   - A room is settled the first time it is reached; there is no relaxation pass, so no
        //     later, better route to it can displace the first one.
        std::unordered_map<NavRoomId, NavRoomId> parent;
        // The world-space point crossed to ENTER each room. A door contributes its span's midpoint;
        // an animated nav link contributes its own end position (the original engine reads it from
        // the link's end position), so one map covers both edge kinds.
        std::unordered_map<NavRoomId, NavPathPoint> crossing;
        std::unordered_set<NavRoomId> reached;

        // Min-heap over (key, room), key = squared distance from the crossing point to the target.
        // Ties break on room id so the frontier order never depends on push order or on the heap's
        // internal arrangement (the same determinism discipline).
        using Entry = std::pair<float, NavRoomId>;
        struct EntryGreater {
            bool operator()(const Entry& a, const Entry& b) const {
                if (a.first != b.first) return a.first > b.first;
                return a.second > b.second;
            }
        };
        std::priority_queue<Entry, std::vector<Entry>, EntryGreater> queue;

        const auto keyFor = [&](const Vector3& p) {
            const Vector3 d = p - query.to;
            return d.dot(d);
        };

        reached.insert(start.room);
        crossing[start.room] = NavPathPoint{start.snap};
        queue.push({keyFor(start.snap), start.room});

        const auto tryEdge = [&](NavRoomId from, NavRoomId other, const NavPathPoint& via,
                                 std::uint64_t escapeSegment) {
            // First arrival wins outright — the original engine never relaxes an already-reached room.
            if (reached.contains(other)) return;
            const NavRoom* destRoom = findRoomById(other);
            if (!destRoom || !destinationAllowed(*destRoom, escapeSegment)) return;
            reached.insert(other);
            parent[other] = from;
            crossing[other] = via;
            queue.push({keyFor(via.position), other});
        };

        bool goalReached = false;
        while (!queue.empty()) {
            const NavRoomId cur = queue.top().second;
            queue.pop();
            // The original engine pops the head and stops the moment its room is the goal — no heap entry can be
            // stale here, because a room is enqueued exactly once.
            if (cur == end.room) { goalReached = true; break; }

            // One per expansion step, exactly where the original engine computes it.
            const std::uint64_t escapeSegment = escapeSegmentFor(cur);

            if (const auto doorsIt = roomDoors_.find(cur); doorsIt != roomDoors_.end()) {
                for (const std::size_t doorIdx : doorsIt->second) {
                    const NavDoor& door = doors_[doorIdx];
                    const NavRoomId other = (door.lowRoom == cur) ? door.highRoom : door.lowRoom;
                    tryEdge(cur, other, NavPathPoint{(door.lowPos + door.highPos) * 0.5f}, escapeSegment);
                }
            }
            // Animated nav links (ladders, vaults, animated doorways) are a SECOND expansion source,
            // not an optional extra: the original engine's search step runs the ordinary door
            // callback and then walks the current room's link list, which matches the link's start
            // room, jumps to its end room and queues the link's end position as the crossing point.
            // Expanding doors alone
            // leaves every route that has to cross a link unreachable — the whole reason a hostage
            // escort or a scripted AI could walk part of the way and then fail its advance path with
            // nothing logged. Links are DIRECTIONAL: only those starting in this room apply.
            if (const auto linksIt = roomLinks_.find(cur); linksIt != roomLinks_.end())
                for (const std::size_t linkIdx : linksIt->second) {
                    const NavLinkEdge& link = navLinks_[linkIdx];
                    // Фильтр доступа применяется ТОЛЬКО здесь: обычные двери его не читают.
                    if (!linkAccessAllowed(link.access, query.accessRequired, query.accessForbidden))
                        continue;
                    if (!rollLinkChance(link.chance)) continue;
                    tryEdge(cur, link.endRoom, NavPathPoint{link.endPos, link.id}, escapeSegment);
                }
        }

        if (!goalReached) return std::nullopt;

        std::vector<NavPathPoint> waypoints{NavPathPoint{query.to}};
        if (end.snapped) waypoints.push_back({end.snap});
        for (NavRoomId room = end.room; room != start.room; room = parent.at(room)) {
            waypoints.push_back(crossing.at(room));
        }
        std::reverse(waypoints.begin(), waypoints.end());
        if (start.snapped) waypoints.insert(waypoints.begin(), NavPathPoint{start.snap});
        return waypoints;
    }

    bool NavField::isSegmentEnabled(uint64_t id) const {
        const auto it = segments_.find(id);
        return it == segments_.end() || it->second.enabled;
    }

    bool NavField::hasSegment(uint64_t id) const {
        // Obstacles no longer remove a segment from existence — they block individual rooms (see
        // applyObstacle). So this is back to what its name says: do we know this segment at all.
        return segments_.contains(id);
    }

    bool NavField::isRoomBlocked(NavRoomId id) const {
        return blockedRooms_.contains(id);
    }

    bool NavField::isRoomPassable(const NavRoom& room) const {
        return isSegmentEnabled(room.segment) && !isRoomBlocked(room.id);
    }

    bool NavField::isNavLinkObstructed(std::uint64_t linkId) const {
        for (const NavLinkEdge& link : navLinks_)
            if (link.id == linkId) return isRoomBlocked(link.startRoom) || isRoomBlocked(link.endRoom);
        return false;
    }

    std::vector<std::uint64_t> NavField::applyObstacle(const Vector3& minCorner, const Vector3& maxCorner) {
        // Every room whose XY footprint AND corner-height range overlaps the obstacle's AABB —
        // a full 3D AABB-vs-AABB overlap test, using each room's own 4 corner heights as its Z
        // extent (the same bilinear height field findNavSegment/findRoomId already trust).
        // Strict overlap on XY (not merely touching): two rooms/AABBs that only share a boundary
        // edge (the common case for adjacent rooms in this codebase's own room-chain fixtures,
        // which butt up against each other with no gap) must NOT both count as "obstructed" just
        // because the obstacle's edge lines up with a neighbouring room's wall.
        //
        // The Z axis test is deliberately NON-strict, unlike XY.
        // Rooms are height FIELDS at a floor value, not enclosed volumes -- there's no "two rooms
        // sharing a boundary" ambiguity on Z the way there is on the XY plane. A room whose corner
        // heights are all floor value `h`, combined with an obstacle whose oobb().min().z == h --
        // the NORMAL case for an object resting on the ground -- previously gave zHi(h) <=
        // minCorner.z(h), a strict-inequality false, silently skipping the room entirely: id valid,
        // affected list EMPTY, nothing blocked, topologyVersion() not even bumped since nothing
        // changed. That's a common-case silent failure with a success-shaped return value. Using
        // <=/>= (touching counts as overlap) on Z only fixes it while leaving XY exactly as-is.
        // The overlap test is unchanged; only what it marks is. Each overlapped ROOM is blocked,
        // and its owning segment is left alone.
        std::vector<std::uint64_t> affected;
        for (const auto& r : rooms_) {
            if (r.xPos <= minCorner.x || r.xNeg >= maxCorner.x) continue;
            if (r.yPos <= minCorner.y || r.yNeg >= maxCorner.y) continue;
            const float zLo = std::min({r.heightXpYp, r.heightXpYn, r.heightXnYp, r.heightXnYn});
            const float zHi = std::max({r.heightXpYp, r.heightXpYn, r.heightXnYp, r.heightXnYn});
            if (zHi < minCorner.z || zLo > maxCorner.z) continue;
            ++blockedRooms_[r.id];
            affected.push_back(r.id);
        }

        if (!affected.empty()) ++topologyVersion_;
        return affected;
    }

    void NavField::removeObstacleEffect(const std::vector<std::uint64_t>& affectedRooms) {
        bool changed = false;
        for (const uint64_t roomId : affectedRooms) {
            const auto it = blockedRooms_.find(roomId);
            if (it == blockedRooms_.end()) continue;
            if (--it->second > 0) continue;  // still covered by another obstacle
            blockedRooms_.erase(it);
            changed = true;
        }
        if (changed) ++topologyVersion_;
    }

    void NavField::clearAll() {
        // Obstruction-tracking is reset inside clear() itself
        // (see clear()'s own comment), so clearAll() no longer duplicates that logic -- it's just
        // clear() plus the version bump.
        // clear() now bumps topologyVersion_ itself (see its own comment), so clearAll() is
        // exactly clear() — no second bump, which would only inflate the counter.
        clear();
    }

    std::optional<Vector3> NavField::randomPositionInSegment(uint64_t id) const {
        if (!segments_.contains(id)) return std::nullopt;

        std::vector<const NavRoom*> candidates;
        for (const auto& r : rooms_)
            if (r.segment == id) candidates.push_back(&r);

        // Seeded from a FIXED value, not std::random_device: this picks where a wandering AI
        // goes, so a random_device seed made every run of the same level diverge and a reported
        // "the cop walked into the wall here" impossible to reproduce. Per-field rather than a
        // function-local static so two NavFields (and two tests) cannot interfere.
        // Variety across playthroughs is the Lua side's business -- it already chooses WHEN to
        // ask for a random position -- not this primitive's.
        if (candidates.empty()) return segments_.at(id).pos;

        std::uniform_int_distribution<size_t> pickRoom(0, candidates.size() - 1);
        const NavRoom& r = *candidates[pickRoom(rng_)];
        std::uniform_real_distribution<float> unit(0.f, 1.f);
        const float tx = unit(rng_), ty = unit(rng_);
        const float x = lerp(r.xNeg, r.xPos, tx);
        const float y = lerp(r.yNeg, r.yPos, ty);
        return Vector3{x, y, roomHeightAt(r, x, y)};
    }

    std::uint64_t NavField::reservationCellKey(int cx, int cy) {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32)
             | static_cast<std::uint32_t>(cy);
    }

    void NavField::addToReservationGrid(long long id, const Vector3& pos) {
        const int cx = static_cast<int>(std::floor(pos.x / kReservationCellSize));
        const int cy = static_cast<int>(std::floor(pos.y / kReservationCellSize));
        reservationCellIndex_[reservationCellKey(cx, cy)].push_back(id);
    }

    void NavField::removeFromReservationGrid(long long id, const Vector3& pos) {
        const int cx = static_cast<int>(std::floor(pos.x / kReservationCellSize));
        const int cy = static_cast<int>(std::floor(pos.y / kReservationCellSize));
        const auto it = reservationCellIndex_.find(reservationCellKey(cx, cy));
        if (it == reservationCellIndex_.end()) return;
        auto& bucket = it->second;
        bucket.erase(std::remove(bucket.begin(), bucket.end(), id), bucket.end());
        if (bucket.empty()) reservationCellIndex_.erase(it);
    }

    long long NavField::addPositionReservation(const Vector3& pos, float radius, float startT,
                                                float expireT, int filter, bool hasFilter) {
        const long long id = ++nextReservationId_;
        reservations_[id] = PositionReservation{pos, radius, startT, expireT, filter, hasFilter};
        // Deliberately never shrunk (see the member's own doc comment): an over-wide search radius
        // only costs a few extra empty cells, while an under-wide one could miss a reservation that
        // genuinely overlaps the query.
        maxReservationRadius_ = std::max(maxReservationRadius_, radius);
        addToReservationGrid(id, pos);
        return id;
    }

    void NavField::removePositionReservation(long long id) {
        const auto it = reservations_.find(id);
        if (it == reservations_.end()) return;
        removeFromReservationGrid(id, it->second.pos);
        reservations_.erase(it);
    }

    void NavField::movePositionReservation(long long id, const Vector3& pos) {
        const auto it = reservations_.find(id);
        if (it == reservations_.end()) return;
        removeFromReservationGrid(id, it->second.pos);
        it->second.pos = pos;
        addToReservationGrid(id, pos);
    }

    NavField::WalkabilityResult NavField::testWalkability(const Vector3& from, const Vector3& to,
                                                            bool allowEntry) const {
        WalkabilityResult result;
        result.tracePos = to;
        if (rooms_.empty()) return result;  // no nav data loaded: stay permissive, not blocked

        // Closest enabled room whose XY box contains p and whose bilinear floor height is within
        // the recovered 150-unit tolerance of p.z (same criteria findNavSegment/findRoomId use for
        // point-in-room, plus the enabled check the old flat sampler already had).
        const auto coveringRoom = [this](const Vector3& p) -> const NavRoom* {
            const NavRoom* best = nullptr;
            float bestDz = 0.f;
            for (const auto& r : rooms_) {
                if (p.x < r.xNeg || p.x > r.xPos || p.y < r.yNeg || p.y > r.yPos) continue;
                if (!isSegmentEnabled(r.segment)) continue;
                const float dz = std::fabs(roomHeightAt(r, p.x, p.y) - p.z);
                if (dz >= 150.f) continue;
                if (!best || dz < bestDz) { best = &r; bestDz = dz; }
            }
            return best;
        };

        // Real function only ever consults allow_entry when `from` itself is off-mesh (doesn't
        // resolve to a known room): allow_entry==false short-circuits to blocked-at-from right
        // there, with no room search and no walk. Mirrors that exactly; when `from` IS covered,
        // allow_entry is irrelevant, same as the original.
        const NavRoom* startRoom = coveringRoom(from);
        if (!allowEntry && !startRoom) {
            result.blocked = true;
            result.tracePos = from;
            return result;
        }

        const Vector3 delta = to - from;
        const float dist = delta.length();
        if (dist < 1.f) return result;  // same point: trivially walkable

        // Off-mesh start with entry allowed: cheap stand-in for the real geometric border-entry
        // scan -- step along the ray until a sample lands inside an
        // enabled room, then hand off to the border walk below from there. Matches the earlier
        // behaviour's own quirk: if no sample ever lands in a room, blocks at `from` (i is 1 on the
        // first uncovered sample, so `last` is still `from`).
        float tStart = 0.f;
        if (!startRoom) {
            constexpr float kStep = 25.f;
            const int steps = std::max(1, static_cast<int>(dist / kStep));
            Vector3 last = from;
            float lastT = 0.f;
            bool found = false;
            for (int i = 1; i <= steps; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(steps);
                const Vector3 p = from + delta * t;
                if (const NavRoom* r = coveringRoom(p)) {
                    startRoom = r;
                    tStart = t;
                    found = true;
                    break;
                }
                last = p;
                lastT = t;
            }
            if (!found) {
                result.blocked = true;
                result.tracePos = last;
                return result;
            }
            (void)lastT;
        }

        // Border-crossing walk: from `startRoom`
        // at parameter `tStart`, advance along the from->to segment through each XY border of the
        // current room, allowing a crossing only through an explicit door whose OTHER room covers
        // the just-past-border point (and whose segment is enabled) -- never inferred from
        // touching/overlapping room AABBs, same discipline as findDetailedPath. Blocks at the exact
        // border intersection (z bilinearly sampled from the room being left) when no door
        // qualifies, matching the recovered trace contract.
        constexpr float kEps = 1e-4f;
        constexpr float kNudge = 0.05f;  // world units past the border, to sample the "other side"
        const Vector3 dir = delta / dist;

        const NavRoom* room = startRoom;
        float t = tStart;
        Vector3 lastGoodPoint = from + delta * tStart;

        std::unordered_set<std::uint64_t> visited;
        const auto visitKey = [](NavRoomId id, float tv) -> std::uint64_t {
            const auto quant = static_cast<std::uint32_t>(std::lround(tv * 100000.f));
            return (static_cast<std::uint64_t>(id) << 32) | quant;
        };

        while (true) {
            if (t >= 1.f - kEps) {
                result.blocked = false;
                result.tracePos = to;
                return result;
            }

            // Track which border side is actually binding (not just the crossing t), so the door
            // span check below ("X sides require
            // the crossing Y to be within the inclusive door low/high Y interval; Y sides require
            // crossing X within the inclusive X interval") knows which axis to check.
            float exitT = 1.f;
            int exitSide = -1;  // 0=x_pos, 1=x_neg, 2=y_pos, 3=y_neg
            if (delta.x > kEps) {
                const float cand = (room->xPos - from.x) / delta.x;
                if (cand < exitT) { exitT = cand; exitSide = 0; }
            } else if (delta.x < -kEps) {
                const float cand = (room->xNeg - from.x) / delta.x;
                if (cand < exitT) { exitT = cand; exitSide = 1; }
            }
            if (delta.y > kEps) {
                const float cand = (room->yPos - from.y) / delta.y;
                if (cand < exitT) { exitT = cand; exitSide = 2; }
            } else if (delta.y < -kEps) {
                const float cand = (room->yNeg - from.y) / delta.y;
                if (cand < exitT) { exitT = cand; exitSide = 3; }
            }

            if (exitT <= t + kEps) {
                // No forward progress possible at this border: guard against a zero-progress loop.
                result.blocked = true;
                result.tracePos = lastGoodPoint;
                return result;
            }
            if (exitT >= 1.f - kEps) {
                result.blocked = false;
                result.tracePos = to;
                return result;
            }

            if (!visited.insert(visitKey(room->id, exitT)).second) {
                // Already tried leaving this exact room at this exact border parameter -- would
                // loop forever chasing the same crossing.
                result.blocked = true;
                result.tracePos = lastGoodPoint;
                return result;
            }

            const Vector3 borderPoint = from + delta * exitT;
            const Vector3 postPoint = borderPoint + dir * kNudge;

            const NavRoom* nextRoom = nullptr;
            if (const auto doorsIt = roomDoors_.find(room->id); doorsIt != roomDoors_.end()) {
                for (const std::size_t doorIdx : doorsIt->second) {
                    const NavDoor& door = doors_[doorIdx];
                    const NavRoomId otherId = (door.lowRoom == room->id) ? door.highRoom : door.lowRoom;
                    const NavRoom* other = findRoomById(otherId);
                    if (!other || !isSegmentEnabled(other->segment)) continue;
                    // Door span check: a door
                    // connecting the current room to a room covering postPoint isn't enough on its
                    // own -- the crossing coordinate must also fall within the door's own inclusive
                    // span on the crossed side. Without this, two rooms sharing a long wall with one
                    // narrow doorway would be walkable anywhere along that wall, not just through the
                    // door -- the exact "bots walk through walls" bug class this reimplementation
                    // exists to fix.
                    if (exitSide == 0 || exitSide == 1) {
                        const float doorYLo = std::min(door.lowPos.y, door.highPos.y);
                        const float doorYHi = std::max(door.lowPos.y, door.highPos.y);
                        if (borderPoint.y < doorYLo - kEps || borderPoint.y > doorYHi + kEps) continue;
                    } else if (exitSide == 2 || exitSide == 3) {
                        const float doorXLo = std::min(door.lowPos.x, door.highPos.x);
                        const float doorXHi = std::max(door.lowPos.x, door.highPos.x);
                        if (borderPoint.x < doorXLo - kEps || borderPoint.x > doorXHi + kEps) continue;
                    }
                    if (postPoint.x < other->xNeg || postPoint.x > other->xPos) continue;
                    if (postPoint.y < other->yNeg || postPoint.y > other->yPos) continue;
                    if (std::fabs(roomHeightAt(*other, postPoint.x, postPoint.y) - postPoint.z) >= 150.f)
                        continue;
                    nextRoom = other;
                    break;
                }
            }

            if (!nextRoom) {
                result.blocked = true;
                Vector3 trace = borderPoint;
                trace.z = roomHeightAt(*room, borderPoint.x, borderPoint.y);
                result.tracePos = trace;
                return result;
            }

            room = nextRoom;
            t = exitT;
            lastGoodPoint = borderPoint;
        }
    }

    bool NavField::isPositionUnreserved(const Vector3& pos, float radius, float startT,
                                         float expireT, int filter, bool hasFilter) const {
        // Was a flat scan over every live reservation, run once per candidate per query by
        // CoverField::passesAccessFilter — O(candidates * reservations) per cover search. The grid
        // bounds the search to cells that could possibly hold a reservation within `reach` of pos;
        // any reservation actually overlapping pos falls inside that box by construction (its own
        // radius is at most maxReservationRadius_), so this visits a superset of the real matches,
        // same discipline as NavField's room grid.
        const float reach = radius + maxReservationRadius_;
        const int cx0 = static_cast<int>(std::floor((pos.x - reach) / kReservationCellSize));
        const int cx1 = static_cast<int>(std::floor((pos.x + reach) / kReservationCellSize));
        const int cy0 = static_cast<int>(std::floor((pos.y - reach) / kReservationCellSize));
        const int cy1 = static_cast<int>(std::floor((pos.y + reach) / kReservationCellSize));

        for (int cx = cx0; cx <= cx1; ++cx) {
            for (int cy = cy0; cy <= cy1; ++cy) {
                const auto cellIt = reservationCellIndex_.find(reservationCellKey(cx, cy));
                if (cellIt == reservationCellIndex_.end()) continue;
                for (const long long id : cellIt->second) {
                    const auto rit = reservations_.find(id);
                    if (rit == reservations_.end()) continue;
                    const PositionReservation& r = rit->second;
                    if (hasFilter && r.hasFilter && filter == r.filter) continue;

                    const float dx = pos.x - r.pos.x, dy = pos.y - r.pos.y, dz = pos.z - r.pos.z;
                    const float distSq = dx * dx + dy * dy + dz * dz;
                    const float overlapReach = radius + r.radius;
                    if (distSq > overlapReach * overlapReach) continue;

                    const bool startsBeforeItExpires =
                        startT < 0.f || r.expireT < 0.f || startT <= r.expireT;
                    const bool itStartsBeforeExpires =
                        r.startT < 0.f || expireT < 0.f || r.startT <= expireT;
                    if (startsBeforeItExpires && itStartsBeforeExpires) return false;
                }
            }
        }
        return true;
    }
}
