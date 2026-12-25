// NavField: room/segment/door navigation data. Rooms/segments/doors arrive from the nav-data
// loading path already carrying a segment adjacency graph (nav_segments[id].neighbours), so
// NavField stores that graph and searches it.
#include "test_main.hpp"
#include "diesel/navigation/NavField.hpp"

#include <cmath>
#include <memory>
#include <utility>
#include <vector>

using world::navigation::NavField;
using world::navigation::NavRoom;
using world::navigation::NavSegment;
using world::navigation::NavDoor;
using world::navigation::NavPathQuery;
using core::math::Vector3;

namespace {
    bool nearf3(const Vector3& a, const Vector3& b, float eps = 0.001f) {
        return std::fabs(a.x - b.x) <= eps && std::fabs(a.y - b.y) <= eps && std::fabs(a.z - b.z) <= eps;
    }
}

TEST_CASE(navfield_finds_segment_by_point_in_room) {
    NavField nf;
    nf.setRooms({
        NavRoom{ -100.f, 100.f, -100.f, 100.f, 1 },
        NavRoom{  100.f, 300.f, -100.f, 100.f, 2 },
    });

    CHECK_EQ(nf.findNavSegment(Vector3(0.f, 0.f, 0.f)), uint64_t(1));
    CHECK_EQ(nf.findNavSegment(Vector3(200.f, 0.f, 0.f)), uint64_t(2));
}

TEST_CASE(navfield_picks_the_room_whose_floor_height_matches_not_just_xy) {
    // Two rooms with the IDENTICAL XY footprint on different floors of a multi-storey building —
    // exactly the case that broke navigation in a multi-level parking garage: XY-only matching
    // picks an arbitrary floor.
    NavField nf;
    nf.setRooms({
        NavRoom{ -100.f, 100.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f },      // ground floor, z=0
        NavRoom{ -100.f, 100.f, -100.f, 100.f, 2, 300.f, 300.f, 300.f, 300.f }, // upper floor, z=300
    });

    CHECK_EQ(nf.findNavSegment(Vector3(0.f, 0.f, 5.f)), uint64_t(1));
    CHECK_EQ(nf.findNavSegment(Vector3(0.f, 0.f, 305.f)), uint64_t(2));
}

TEST_CASE(navfield_falls_back_to_nearest_segment_centre_outside_every_room) {
    NavField nf;
    nf.upsertSegment(NavSegment{ 1, Vector3(0.f, 0.f, 0.f) });
    nf.upsertSegment(NavSegment{ 2, Vector3(1000.f, 0.f, 0.f) });

    // No rooms loaded at all: point-in-room can't answer, so the nearest segment centre wins.
    CHECK_EQ(nf.findNavSegment(Vector3(900.f, 0.f, 0.f)), uint64_t(2));
}

namespace {
    // A 3-room chain 1-2-3, each 200 units wide along X, connected by doors at the shared edge.
    // Mirrors what NavigationManager actually sends: rooms with borders+segment, and each
    // segment's neighbours map giving the door position to cross into the next one.
    NavField threeRoomChain() {
        NavField nf;
        nf.setRooms({
            NavRoom{ -100.f, 100.f, -100.f, 100.f, 1 },
            NavRoom{  100.f, 300.f, -100.f, 100.f, 2 },
            NavRoom{  300.f, 500.f, -100.f, 100.f, 3 },
        });
        // Explicit room-door topology, so findDetailedPath (the search the engine actually uses)
        // can run on this fixture. setRooms auto-assigns room ids 1, 2, 3 in array order.
        nf.setDoors({
            NavDoor{ 1, 2, Vector3(100.f, -20.f, 0.f), Vector3(100.f, 20.f, 0.f) },
            NavDoor{ 2, 3, Vector3(300.f, -20.f, 0.f), Vector3(300.f, 20.f, 0.f) },
        });
        NavSegment s1{ 1, Vector3(0.f, 0.f, 0.f) };
        s1.neighbourDoor[2] = Vector3(100.f, 0.f, 0.f);
        NavSegment s2{ 2, Vector3(200.f, 0.f, 0.f) };
        s2.neighbourDoor[1] = Vector3(100.f, 0.f, 0.f);
        s2.neighbourDoor[3] = Vector3(300.f, 0.f, 0.f);
        NavSegment s3{ 3, Vector3(400.f, 0.f, 0.f) };
        s3.neighbourDoor[2] = Vector3(300.f, 0.f, 0.f);
        nf.upsertSegment(s1);
        nf.upsertSegment(s2);
        nf.upsertSegment(s3);
        return nf;
    }
}





TEST_CASE(navfield_neighboursof_reports_the_door_positions_backing_the_graph) {
    NavField nf = threeRoomChain();
    const auto& n1 = nf.neighboursOf(1);
    CHECK_EQ(n1.size(), size_t(1));
    CHECK(n1.contains(2));
    if (n1.contains(2)) CHECK(nearf3(n1.at(2), Vector3(100.f, 0.f, 0.f)));
    CHECK(nf.neighboursOf(999).empty());  // unknown segment
}


// --- Topology (Task 3): explicit room-level doors, not touching/overlapping AABBs -------------

TEST_CASE(navfield_detailed_path_does_not_cross_adjacent_rooms_without_a_door) {
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1},
        NavRoom{0, 100, -100, 100, 1},
    });
    const auto path = nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(50, 0, 0)});
    CHECK(!path.has_value());
}

TEST_CASE(navfield_detailed_path_crosses_an_explicit_door_and_returns_its_midpoint) {
    // Two adjacent rooms, same as the wall-separation fixture above, but this time an explicit
    // door is registered at the shared border — only an explicit door may connect rooms.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
    });
    // setRooms replaces zero ids with deterministic one-based indices in array order: room[0]->1,
    // room[1]->2 (see Task 3 brief step 4).
    nf.setDoors({
        world::navigation::NavDoor{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)},
    });

    const auto path = nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(50, 0, 0)});
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(2));
    // Midpoint of the door span (low+high)/2 = (0, 0, 0).
    CHECK(nearf3((*path)[0].position, Vector3(0.f, 0.f, 0.f)));
    CHECK(nearf3((*path)[1].position, Vector3(50.f, 0.f, 0.f)));
}

TEST_CASE(navfield_detailed_path_snaps_one_offmesh_endpoint_to_its_nearest_room) {
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
    });
    nf.setDoors({
        world::navigation::NavDoor{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)},
    });

    // A tied civilian can be slightly outside the room floor/XY boundary while its tracker
    // still belongs to this nav area. Detailed search emits a nearest snap point rather than
    // failing the whole route when only one endpoint is unresolved.
    const auto path = nf.findDetailedPath({Vector3(-110.f, 0.f, 0.f), Vector3(50.f, 0.f, 0.f)});
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(3));
    CHECK(nearf3((*path)[0].position, Vector3(-100.f, 0.f, 0.f))); // source snap
    CHECK(nearf3((*path)[1].position, Vector3(0.f, 0.f, 0.f)));    // door midpoint
    CHECK(nearf3((*path)[2].position, Vector3(50.f, 0.f, 0.f)));   // exact requested target
}

TEST_CASE(navfield_detailed_path_snaps_both_offmesh_endpoints_into_one_room) {
    // Detailed search resolves each endpoint with the snap slot pre-set and the strict-only flag
    // clear, so the outward ring search runs until it finds a room. Neither endpoint can come back
    // unresolved, and the same-room branch therefore only ever fires for two points that landed in
    // ONE room -- a single convex nav cell, which is walkable straight across by construction.
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f}});
    const auto path = nf.findDetailedPath({Vector3(-1000.f, 0.f, 0.f), Vector3(1000.f, 0.f, 0.f)});
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(3));
    CHECK(nearf3((*path)[0].position, Vector3(-100.f, 0.f, 0.f)));  // source snap
    CHECK(nearf3((*path)[1].position, Vector3(100.f, 0.f, 0.f)));   // target snap
    CHECK(nearf3((*path)[2].position, Vector3(1000.f, 0.f, 0.f)));  // exact requested target
}

TEST_CASE(navfield_cell_index_answers_exactly_like_a_full_scan) {
    // The uniform grid added to replace the last linear scans is an accelerator, not a semantic
    // change, so every point query must give the same answer it gave when findRoomId walked every
    // room. This builds a 20x20 tiling that straddles the origin (negative cell coordinates), then
    // samples room centres, room corners and points that sit exactly on a cell boundary.
    NavField nf;
    std::vector<NavRoom> rooms;
    constexpr int kN = 20;
    constexpr float kSize = 100.f;
    for (int ix = 0; ix < kN; ++ix)
        for (int iy = 0; iy < kN; ++iy) {
            const float x0 = (ix - kN / 2) * kSize, y0 = (iy - kN / 2) * kSize;
            rooms.push_back(NavRoom{x0, x0 + kSize, y0, y0 + kSize,
                                    static_cast<uint64_t>(1 + ix * kN + iy),
                                    0.f, 0.f, 0.f, 0.f,
                                    static_cast<world::navigation::NavRoomId>(1 + ix * kN + iy)});
        }
    nf.setRooms(rooms);

    for (int ix = 0; ix < kN; ++ix)
        for (int iy = 0; iy < kN; ++iy) {
            const float x0 = (ix - kN / 2) * kSize, y0 = (iy - kN / 2) * kSize;
            const auto expected = static_cast<world::navigation::NavRoomId>(1 + ix * kN + iy);
            // Centre: unambiguous.
            CHECK_EQ(nf.findRoomId(Vector3(x0 + kSize * 0.5f, y0 + kSize * 0.5f, 0.f)), expected);
            CHECK_EQ(nf.findNavSegment(Vector3(x0 + kSize * 0.5f, y0 + kSize * 0.5f, 0.f)),
                     static_cast<uint64_t>(expected));
            // Just inside each corner: the cell the point lands in must still hold this room.
            CHECK_EQ(nf.findRoomId(Vector3(x0 + 0.5f, y0 + 0.5f, 0.f)), expected);
            CHECK_EQ(nf.findRoomId(Vector3(x0 + kSize - 0.5f, y0 + kSize - 0.5f, 0.f)), expected);
        }
    // Outside the tiling entirely: no strict room, exactly as before.
    CHECK_EQ(nf.findRoomId(Vector3(100000.f, 100000.f, 0.f)), world::navigation::NavRoomId(0));
    // Off-floor by more than the 150 tolerance, inside a room's XY box: still no strict room.
    CHECK_EQ(nf.findRoomId(Vector3(50.f, 50.f, 400.f)), world::navigation::NavRoomId(0));
}

TEST_CASE(navfield_cell_index_keeps_rooms_it_cannot_bucket) {
    // Two rooms the grid must not lose. One spans far more cells than kMaxCellsPerRoom, so it is
    // held in the always-considered list rather than registered cell by cell; the other has
    // inverted bounds, which would produce an EMPTY cell range and drop it silently. Both must
    // still be found exactly as a full scan would find them.
    NavField nf;
    nf.setRooms({
        NavRoom{-100.f, 100.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 1},          // sets the cell size
        NavRoom{-500000.f, 500000.f, -500000.f, 500000.f, 2, 0.f, 0.f, 0.f, 0.f, 2},  // oversized
        NavRoom{50.f, -50.f, 50.f, -50.f, 3, 0.f, 0.f, 0.f, 0.f, 3},              // inverted, matches nothing
    });

    // Inside room 1 and inside the oversized room 2: both are candidates, and the tie is broken by
    // height exactly as the scan did (equal dz -> the first one seen wins, which is room 1).
    CHECK(nf.findRoomId(Vector3(0.f, 0.f, 0.f)) != world::navigation::NavRoomId(0));
    // Far outside room 1 but well inside the oversized room: only the always-considered list can
    // answer this, and it must.
    CHECK_EQ(nf.findRoomId(Vector3(200000.f, 200000.f, 0.f)), world::navigation::NavRoomId(2));
}

TEST_CASE(navfield_snap_allow_disabled_keeps_the_disabled_room) {
    // Snap accepts a per-call flag controlling whether disabled rooms are allowed. detailed_search
    // passes 0, so its snap skips disabled rooms. Cover registration does the opposite and resolves
    // each cover through `create_nav_tracker(pos, true)` -- it must keep them, or a cover inside a
    // disabled segment would be dragged to whatever enabled room happens to be nearest.
    NavField nf;
    nf.setRooms({
        NavRoom{-100.f, 0.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 1},      // near, disabled
        NavRoom{5000.f, 5100.f, -100.f, 100.f, 2, 0.f, 0.f, 0.f, 0.f, 2},   // far, enabled
    });
    nf.upsertSegment(NavSegment{1, Vector3(-50.f, 0.f, 0.f)});
    nf.upsertSegment(NavSegment{2, Vector3(5050.f, 0.f, 0.f)});
    nf.setSegmentEnabled(1, false);

    const Vector3 justOff(-150.f, 0.f, 0.f);
    CHECK_EQ(nf.snapToNearestRoom(justOff, /*allowDisabled=*/false).room,
             world::navigation::NavRoomId(2));
    CHECK_EQ(nf.snapToNearestRoom(justOff, /*allowDisabled=*/true).room,
             world::navigation::NavRoomId(1));
}

TEST_CASE(navfield_snap_ring_search_matches_a_brute_force_nearest) {
    // snapToNearestRoom walks the grid outward instead of scanning every room, so it has to be
    // checked against the answer a full scan gives — including when the nearest room is several
    // rings out, and when the query point is far outside the populated grid entirely.
    NavField nf;
    std::vector<NavRoom> rooms;
    constexpr int kN = 12;
    constexpr float kSize = 100.f;
    for (int ix = 0; ix < kN; ++ix)
        for (int iy = 0; iy < kN; ++iy) {
            // Deliberately sparse: only every third cell is filled, so the nearest room is often
            // outside the query point's own cell and the ring expansion actually has to run.
            if ((ix + iy) % 3 != 0) continue;
            const float x0 = (ix - kN / 2) * kSize * 2.f, y0 = (iy - kN / 2) * kSize * 2.f;
            const float h = static_cast<float>((ix * 7 + iy * 13) % 5) * 10.f;
            rooms.push_back(NavRoom{x0, x0 + kSize, y0, y0 + kSize,
                                    static_cast<uint64_t>(1 + ix * kN + iy),
                                    h, h, h, h,
                                    static_cast<world::navigation::NavRoomId>(1 + ix * kN + iy)});
        }
    nf.setRooms(rooms);
    const auto& stored = nf.rooms();

    const auto bruteForce = [&](const Vector3& p) {
        std::size_t bestI = stored.size();
        float bestD2 = 0.f;
        for (std::size_t i = 0; i < stored.size(); ++i) {
            const auto& r = stored[i];
            const float cx = p.x < r.xNeg ? r.xNeg : (p.x > r.xPos ? r.xPos : p.x);
            const float cy = p.y < r.yNeg ? r.yNeg : (p.y > r.yPos ? r.yPos : p.y);
            const float cz = r.heightXnYn;  // flat rooms: bilinear height is the corner value
            const float dx = p.x - cx, dy = p.y - cy, dz = p.z - cz;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (bestI == stored.size() || d2 < bestD2) { bestI = i; bestD2 = d2; }
        }
        return bestI == stored.size() ? world::navigation::NavRoomId(0) : stored[bestI].id;
    };

    for (int sx = -14; sx <= 14; ++sx)
        for (int sy = -14; sy <= 14; ++sy) {
            const Vector3 p(sx * 97.f, sy * 103.f, 5.f);
            CHECK_EQ(nf.snapToNearestRoom(p).room, bruteForce(p));
        }
    // Far outside the grid in every direction: the ring search must still terminate on the grid
    // bounds and return the same room the scan would.
    for (const Vector3& p : {Vector3(-9e5f, 0.f, 0.f), Vector3(9e5f, 0.f, 0.f),
                             Vector3(0.f, -9e5f, 0.f), Vector3(0.f, 9e5f, 0.f),
                             Vector3(9e5f, 9e5f, 9e5f)}) {
        CHECK_EQ(nf.snapToNearestRoom(p).room, bruteForce(p));
    }
}

TEST_CASE(navfield_snap_ranks_a_sloped_room_by_its_mean_height_not_the_nearest_corner) {
    // The ring pass ranks each candidate with ONE representative height, the mean of the
    // room's opposite corners (`(h[3] + h[0]) * 0.5` against pos.z), and only then emits the
    // bilinear height at the clamped point as the snap position. Ranking by the bilinear value
    // instead judges a sloped room by whichever corner happens to be nearest in XY.
    //
    // Room 1 is a ramp from z=0 at its -X edge to z=400 at its +X edge, mean 200.
    // Room 2 is flat at z=190, and further away in XY.
    // A query at z=200 just off room 1's low edge is 200 from room 1's NEAREST CORNER but only
    // 0 from its mean, so corner-ranking picks room 2 and mean-ranking picks room 1.
    NavField nf;
    nf.setRooms({
        NavRoom{   0.f, 100.f, 0.f, 100.f, 1, /*XpYp*/ 400.f, /*XpYn*/ 400.f,
                                              /*XnYp*/   0.f, /*XnYn*/   0.f, 1},
        NavRoom{-300.f, -200.f, 0.f, 100.f, 2, 190.f, 190.f, 190.f, 190.f, 2},
    });

    const auto snap = nf.snapToNearestRoom(Vector3(-10.f, 50.f, 200.f));
    CHECK_EQ(snap.room, world::navigation::NavRoomId(1));
    // The emitted position still uses the bilinear height at the clamped point, not the mean:
    // clamped to room 1's -X edge, where the ramp is at 0.
    CHECK(nearf3(snap.position, Vector3(0.f, 50.f, 0.f)));
}

TEST_CASE(navfield_nav_link_chance_zero_is_never_passable) {
    // A zero link chance returns false without rolling: 0 means NEVER, not "always" — which is
    // why add_nav_link refuses to let a nonzero Lua chance quantise down to it.
    NavField nf;
    nf.setRooms({
        NavRoom{-100.f, 0.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 1},
        NavRoom{   0.f, 100.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 2},
    });
    world::navigation::NavField::NavLinkEdge link;
    link.startPos = Vector3(-50.f, 0.f, 0.f);
    link.endPos = Vector3(50.f, 0.f, 0.f);
    link.id = 7;
    link.chance = 0;
    nf.setNavLinks({link});

    // No door between the rooms: the link is the only route, and it must never be taken.
    CHECK(!nf.findDetailedPath({Vector3(-50.f, 0.f, 0.f), Vector3(50.f, 0.f, 0.f)}).has_value());
}

TEST_CASE(navfield_nav_link_chance_255_always_passes) {
    NavField nf;
    nf.setRooms({
        NavRoom{-100.f, 0.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 1},
        NavRoom{   0.f, 100.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 2},
    });
    world::navigation::NavField::NavLinkEdge link;
    link.startPos = Vector3(-50.f, 0.f, 0.f);
    link.endPos = Vector3(50.f, 0.f, 0.f);
    link.id = 7;
    link.chance = 255;
    nf.setNavLinks({link});

    // 64 identical queries, because a roll that leaked in here would show up as a flaky failure.
    for (int i = 0; i < 64; ++i)
        CHECK(nf.findDetailedPath({Vector3(-50.f, 0.f, 0.f), Vector3(50.f, 0.f, 0.f)}).has_value());
}

TEST_CASE(navfield_nav_link_chance_is_a_reproducible_draw_at_the_native_rate) {
    // A middling chance must (a) sometimes reject and sometimes admit, (b) land near chance/255,
    // and (c) replay identically on a freshly built field — the LCG is seeded from a constant, so
    // "the AI took a different route this run" can never be an unreproducible report (78466af).
    const auto build = [] {
        auto nf = std::make_unique<NavField>();
        nf->setRooms({
            NavRoom{-100.f, 0.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 1},
            NavRoom{   0.f, 100.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 2},
        });
        world::navigation::NavField::NavLinkEdge link;
        link.startPos = Vector3(-50.f, 0.f, 0.f);
        link.endPos = Vector3(50.f, 0.f, 0.f);
        link.id = 7;
        link.chance = 128;   // ~50%
        nf->setNavLinks({link});
        return nf;
    };

    const auto run = [](NavField& nf) {
        int admitted = 0;
        std::vector<bool> trace;
        for (int i = 0; i < 400; ++i) {
            const bool ok = nf.findDetailedPath({Vector3(-50.f, 0.f, 0.f),
                                                 Vector3(50.f, 0.f, 0.f)}).has_value();
            trace.push_back(ok);
            if (ok) ++admitted;
        }
        return std::pair<int, std::vector<bool>>{admitted, trace};
    };

    auto a = build();
    auto b = build();
    const auto [countA, traceA] = run(*a);
    const auto [countB, traceB] = run(*b);

    CHECK(countA > 0);        // it admits
    CHECK(countA < 400);      // and it rejects
    // 128/255 of 400 is ~201; a wide band, since the point is the rate's order, not its precision.
    CHECK(countA > 140);
    CHECK(countA < 260);
    CHECK(traceA == traceB);  // bit-for-bit reproducible across two identically built fields
}

TEST_CASE(navfield_snap_skips_rooms_whose_segment_is_disabled) {
    // Candidate rooms are filtered in BOTH passes of the endpoint resolver: every room considered
    // — in the strict pass and in the outward ring search — must first satisfy
    // `segment.enabled && !segment.blockedSet.contains(room)`. The port applied that filter to the
    // strict lookup only (isPositionOffMesh), never to the snap, so an off-mesh point could be
    // snapped INTO a disabled room.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f, 1},    // nearest, but disabled
        NavRoom{200, 300, -100, 100, 2, 0.f, 0.f, 0.f, 0.f, 2},   // farther, usable
    });
    nf.upsertSegment(NavSegment{1, Vector3(-50.f, 0.f, 0.f)});
    nf.upsertSegment(NavSegment{2, Vector3(250.f, 0.f, 0.f)});
    nf.setSegmentEnabled(1, false);

    const auto snap = nf.snapToNearestRoom(Vector3(-500.f, 0.f, 0.f));
    CHECK_EQ(snap.room, world::navigation::NavRoomId(2));
    CHECK(nearf3(snap.position, Vector3(200.f, 0.f, 0.f)));
}

TEST_CASE(navfield_detailed_path_does_not_snap_an_endpoint_into_a_disabled_room) {
    // The consequence that matters. The destination is snapped by findDetailedPath itself; if it
    // lands in a disabled room, destinationAllowed() then refuses that very room and the Dijkstra
    // reports no route — a search failure manufactured by the port's own snap. Native snaps past
    // the disabled room to the nearest usable one and routes normally.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f, 1},    // start
        NavRoom{0, 100, -100, 100, 2, 0.f, 0.f, 0.f, 0.f, 2},     // reachable target
        NavRoom{101, 200, -100, 100, 3, 0.f, 0.f, 0.f, 0.f, 3},   // nearer to the query, disabled
    });
    nf.setDoors({
        world::navigation::NavDoor{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)},
    });
    nf.upsertSegment(NavSegment{1, Vector3(-50.f, 0.f, 0.f)});
    nf.upsertSegment(NavSegment{2, Vector3(50.f, 0.f, 0.f)});
    nf.upsertSegment(NavSegment{3, Vector3(150.f, 0.f, 0.f)});
    nf.setSegmentEnabled(3, false);

    // (250, 0, 0) lies outside every room, so it must be snapped. Disabled room 3 is the nearest
    // (50 away) and room 2 the nearest usable one (150 away); without the filter the snap takes
    // room 3, destinationAllowed refuses it, and the search reports no route.
    const auto path = nf.findDetailedPath({Vector3(-50.f, 0.f, 0.f), Vector3(250.f, 0.f, 0.f)});
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(3));
    CHECK(nearf3((*path)[0].position, Vector3(0.f, 0.f, 0.f)));     // door midpoint
    CHECK(nearf3((*path)[1].position, Vector3(100.f, 0.f, 0.f)));   // snap onto room 2's edge
    CHECK(nearf3((*path)[2].position, Vector3(250.f, 0.f, 0.f)));   // exact requested target
}

TEST_CASE(navfield_detailed_path_searches_doors_when_both_endpoints_are_snapped) {
    // Two off-mesh endpoints that snap into DIFFERENT rooms. Native queues an ordinary door
    // search for this (the same-room branch does not fire), so the port must run its Dijkstra
    // rather than refuse the query. Refusing it is what failed every escort advance_path whose
    // destination came off a coarse path as a nav-SEGMENT position sitting outside any room.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
    });
    nf.setDoors({
        world::navigation::NavDoor{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)},
    });

    const auto path = nf.findDetailedPath({Vector3(-500.f, 0.f, 0.f), Vector3(500.f, 0.f, 0.f)});
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(4));
    CHECK(nearf3((*path)[0].position, Vector3(-100.f, 0.f, 0.f)));  // source snap
    CHECK(nearf3((*path)[1].position, Vector3(0.f, 0.f, 0.f)));     // door midpoint
    CHECK(nearf3((*path)[2].position, Vector3(100.f, 0.f, 0.f)));   // target snap
    CHECK(nearf3((*path)[3].position, Vector3(500.f, 0.f, 0.f)));   // exact requested target
}

TEST_CASE(navfield_detailed_path_fails_when_the_field_holds_no_rooms) {
    // The only remaining unresolvable case, and the one the removed fail-closed rule was really
    // guarding: an empty field. Native would run its ring search off the end of an empty grid and
    // dereference null; the port returns no path.
    NavField nf;
    const auto path = nf.findDetailedPath({Vector3(-10.f, 0.f, 0.f), Vector3(10.f, 0.f, 0.f)});
    CHECK(!path.has_value());
}

TEST_CASE(navfield_detailed_path_overlapping_rooms_stay_disconnected_without_a_door) {
    // Two rooms on the SAME floor that overlap in XY (not just touch) — geometry proximity must
    // never imply connectivity; only an explicit NavDoor does.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 50, -100, 100, 1},
        NavRoom{-50, 100, -100, 100, 1},
    });
    const auto path = nf.findDetailedPath({Vector3(-75, 0, 0), Vector3(75, 0, 0)});
    CHECK(!path.has_value());
}

TEST_CASE(navfield_setrooms_resolves_id_collision_between_explicit_and_auto_assigned) {
    // Room 0 explicitly claims id 2. Room 1 is left at the default 0 (auto-assign). A naive
    // index-based auto-assignment (index + 1) would ALSO give room 1 the id 2 (index 1 + 1),
    // silently colliding with room 0's explicit id and making them indistinguishable to
    // findRoomById (which returns the first match) -- exactly the bug this test guards against.
    NavField nf;
    nf.setRooms({
        NavRoom{-100.f, 0.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 2},
        NavRoom{0.f, 100.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 0},
    });

    const auto& rooms = nf.rooms();
    CHECK_EQ(rooms.size(), size_t(2));
    const auto id0 = rooms[0].id;
    const auto id1 = rooms[1].id;
    CHECK(id0 != id1);  // the bug produced id0 == id1 == 2 here

    // Wire a door using the ACTUAL resolved ids and confirm it routes to the correct room (not
    // whichever room findRoomById happens to hit first).
    nf.setDoors({
        world::navigation::NavDoor{id0, id1, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)},
    });
    const auto path = nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(50, 0, 0)});
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(2));
    CHECK(nearf3((*path)[0].position, Vector3(0.f, 0.f, 0.f)));
    CHECK(nearf3((*path)[1].position, Vector3(50.f, 0.f, 0.f)));
}

// --- Topology (Task 4): test_walkability must respect the same explicit-door topology --------

TEST_CASE(navfield_walkability_blocks_at_wall_between_adjacent_rooms_without_a_door) {
    // Same wall-separation fixture as the detailed-path topology tests above: two adjacent rooms
    // sharing the x=0 border, same segment, no door. A straight line between them currently
    // "passes" because the flat sampler only checks that each sample is covered by SOME enabled
    // room AABB, ignoring topology entirely -- this is the user's reported symptom (bots walking
    // through walls).
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1},
        NavRoom{0, 100, -100, 100, 1},
    });
    const auto hit = nf.testWalkability(Vector3(-50, 0, 0), Vector3(50, 0, 0), false);
    CHECK(hit.blocked);
    CHECK(hit.tracePos.x <= 0.f);
}

TEST_CASE(navfield_walkability_crosses_an_explicit_door_unblocked) {
    // Same two rooms, but with an explicit door registered at the shared border -- the crossing
    // must now be allowed, and the reported trace position is the exact target (no wall found).
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
    });
    nf.setDoors({
        world::navigation::NavDoor{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)},
    });

    const auto hit = nf.testWalkability(Vector3(-50, 0, 0), Vector3(50, 0, 0), false);
    CHECK(!hit.blocked);
    CHECK(nearf3(hit.tracePos, Vector3(50.f, 0.f, 0.f)));
}

TEST_CASE(navfield_walkability_blocks_at_border_when_destination_segment_is_disabled) {
    // Explicit door exists, but the far room's OWN segment is disabled -- the crossing must still
    // be rejected (a door alone doesn't override segment enabled state), blocking right at the
    // border like the no-door case.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 10, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 20, 0.f, 0.f, 0.f, 0.f},
    });
    nf.setDoors({
        world::navigation::NavDoor{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)},
    });
    nf.upsertSegment(NavSegment{10, Vector3(-50.f, 0.f, 0.f)});
    nf.upsertSegment(NavSegment{20, Vector3(50.f, 0.f, 0.f)});
    nf.setSegmentEnabled(20, false);

    const auto hit = nf.testWalkability(Vector3(-50, 0, 0), Vector3(50, 0, 0), false);
    CHECK(hit.blocked);
    CHECK(hit.tracePos.x <= 0.f);
}

// --- load_nav_data engine_data array shapes --------------------------------------------------

namespace {
    // Mirrors the load_nav_data engine_data layout: parallel one-based
    // quad_borders_*/quad_heights_* arrays (one entry per room) plus PAIRED
    // door_low_pos/door_high_pos/door_low_quads/door_high_quads arrays, where
    // door_low_quads[n]/door_high_quads[n] are one-based Lua indices into the room array.
    // A door is an explicit edge between two exact rooms -- touching/overlapping room AABBs never
    // imply connectivity. This fixture is the raw shape a correct load_nav_data parser must be
    // able to turn into real NavRoom/NavDoor topology, preserving border positions, corner heights,
    // segment ids (via the room's resolved segment), and both door endpoint positions.
    //
    // Room 1: [-100,0] x [-100,100], segment 1, flat floor (all corner heights 0).
    // Room 2: [0,100] x [-100,100], segment 1, flat floor (all corner heights 0).
    // Door 1 connects room 1 <-> room 2 at the shared x=0 border, spanning y=[-20,20].
    NavField engineDataTopology() {
        NavField nf;
        nf.setRooms({
            NavRoom{-100.f, 0.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f},
            NavRoom{0.f, 100.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f},
        });
        // door_low_quads[1] = 1, door_high_quads[1] = 2 (one-based room indices); setRooms assigns
        // ids 1 and 2 in array order for these zero-initialized rooms (see Task 3 contract), which
        // matches the raw one-based Lua quad index directly.
        nf.setDoors({
            world::navigation::NavDoor{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)},
        });
        return nf;
    }
}

TEST_CASE(navfield_engine_data_topology_fixture_connects_paired_doors_room_to_room) {
    NavField nf = engineDataTopology();
    const auto path = nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(50, 0, 0)});
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(2));
    CHECK(nearf3((*path)[0].position, Vector3(0.f, 0.f, 0.f)));  // door midpoint
    CHECK(nearf3((*path)[1].position, Vector3(50.f, 0.f, 0.f)));
}

TEST_CASE(navfield_engine_data_topology_fixture_preserves_room_borders_and_heights) {
    NavField nf = engineDataTopology();
    const auto& rooms = nf.rooms();
    CHECK_EQ(rooms.size(), size_t(2));
    CHECK_EQ(rooms[0].xNeg, -100.f);
    CHECK_EQ(rooms[0].xPos, 0.f);
    CHECK_EQ(rooms[1].xNeg, 0.f);
    CHECK_EQ(rooms[1].xPos, 100.f);
    CHECK_EQ(rooms[0].heightXpYp, 0.f);
    CHECK_EQ(rooms[0].segment, uint64_t(1));
}

TEST_CASE(navfield_walkability_respects_door_span_not_just_room_pair) {
    // Two rooms sharing a long (200-unit) border at x=0, with a single NARROW (40-unit) door
    // placed off to one side (y=[40,80], not centered): at an X-side crossing, the crossing Y
    // must fall within the door's inclusive [min(lowPos.y,highPos.y), max(...)] span, not just
    // "some door connects this room pair".
    // Off-center on purpose so a bug that only checks the room-pair/AABB (ignoring the door's own
    // span) can't accidentally pass by coincidence of a centered door.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
    });
    nf.setDoors({
        world::navigation::NavDoor{1, 2, Vector3(0.f, 40.f, 0.f), Vector3(0.f, 80.f, 0.f)},
    });

    // Straight line crosses x=0 at y=-90 -- far from the door's [40,80] span along the shared wall.
    const auto farFromDoor = nf.testWalkability(Vector3(-50, -90, 0), Vector3(50, -90, 0), false);
    CHECK(farFromDoor.blocked);
    CHECK(farFromDoor.tracePos.x <= 0.f);

    // Straight line crosses x=0 at y=60 -- inside the door's [40,80] span.
    const auto throughDoor = nf.testWalkability(Vector3(-50, 60, 0), Vector3(50, 60, 0), false);
    CHECK(!throughDoor.blocked);
    CHECK(nearf3(throughDoor.tracePos, Vector3(50.f, 60.f, 0.f)));
}

TEST_CASE(navfield_setrooms_explicit_id_wins_over_earlier_auto_assign_regardless_of_order) {
    // Room 0 needs auto-assignment (id==0) and is processed FIRST. Room 1 has an explicit nonzero
    // id (1) that the naive index-based auto-assign candidate for room 0 (nextCandidate starts at
    // 1) would otherwise claim first, forcing room 1's explicit id to be silently reassigned --
    // the exact hazard unordered Lua table iteration can trigger.
    // setRooms' pre-pass must register every explicit nonzero id BEFORE any auto-assignment, so
    // input order can never let an auto-assigned room steal an explicit id.
    NavField nf;
    nf.setRooms({
        NavRoom{-100.f, 0.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 0},  // auto-assign, processed first
        NavRoom{0.f, 100.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 1},   // explicit id 1
    });

    const auto& rooms = nf.rooms();
    CHECK_EQ(rooms.size(), size_t(2));
    CHECK_EQ(rooms[1].id, world::navigation::NavRoomId(1));   // explicit id preserved
    CHECK(rooms[0].id != rooms[1].id);                        // auto-assign got a different, unique id
    CHECK(rooms[0].id != world::navigation::NavRoomId(0));    // and was actually assigned something
}

// --- Topology version counter + obstacle application (segment-blocking) ----------------------

TEST_CASE(navfield_topology_version_bumps_on_door_change) {
    NavField nf;
    nf.setRooms({NavRoom{0, 100, 0, 100, 1, 0,0,0,0, 1}, NavRoom{100, 200, 0, 100, 1, 0,0,0,0, 2}});
    const auto before = nf.topologyVersion();
    nf.setDoors({world::navigation::NavDoor{1, 2, Vector3(100, 40, 0), Vector3(100, 60, 0)}});
    CHECK(nf.topologyVersion() != before);
}

TEST_CASE(navfield_apply_obstacle_blocks_the_overlapped_rooms_and_bumps_version) {
    // Obstacles block ROOMS, not segments. Each segment carries two separate fields -- an enabled
    // flag and a set of blocked rooms -- and the room-acceptance predicate consults them together
    // for each candidate room.
    //
    // This used to disable the whole segment, which on a real level meant one gate switched off a
    // nav segment and severed everything routed through it.
    NavField nf = threeRoomChain();
    const auto before = nf.topologyVersion();
    const auto affected = nf.applyObstacle(Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    CHECK_EQ(affected.size(), size_t(1));
    CHECK(!affected.empty() && affected[0] == uint64_t(2));   // room 2, not segment 2
    CHECK(nf.topologyVersion() != before);

    // The covered room is impassable, so the chain is severed...
    CHECK(nf.isRoomBlocked(2));
    CHECK(!nf.findDetailedPath({Vector3(-50.f, 0.f, 0.f), Vector3(450.f, 0.f, 0.f)}).has_value());
    // ...but its SEGMENT is untouched: nothing else in segment 2 is collateral damage, and the
    // segment is still a segment.
    CHECK(nf.isSegmentEnabled(2));
    CHECK(nf.hasSegment(2));
}

TEST_CASE(navfield_remove_obstacle_effect_unblocks_only_what_it_blocked) {
    NavField nf = threeRoomChain();
    nf.setSegmentEnabled(3, false);  // disabled for an unrelated reason, BEFORE any obstacle

    const auto affected = nf.applyObstacle(Vector3(100.f, -100.f, -10.f), Vector3(500.f, 100.f, 10.f));
    CHECK(nf.isRoomBlocked(2));
    CHECK(nf.isRoomBlocked(3));
    // Blocking a room never touches its segment's own flag, in either direction.
    CHECK(nf.isSegmentEnabled(2));
    CHECK(!nf.isSegmentEnabled(3));

    const auto beforeRemove = nf.topologyVersion();
    nf.removeObstacleEffect(affected);
    CHECK(nf.topologyVersion() != beforeRemove);

    CHECK(!nf.isRoomBlocked(2));
    CHECK(!nf.isRoomBlocked(3));
    CHECK(!nf.isSegmentEnabled(3));  // still disabled for its own unrelated reason

    CHECK(nf.findDetailedPath({Vector3(-50.f, 0.f, 0.f), Vector3(250.f, 0.f, 0.f)}).has_value());
    // Segment 3 remains disabled, so routing into it still fails: removeObstacleEffect undoes only
    // the obstacle's own effect.
    CHECK(!nf.findDetailedPath({Vector3(-50.f, 0.f, 0.f), Vector3(450.f, 0.f, 0.f)}).has_value());
}

TEST_CASE(navfield_overlapping_obstacles_refcount_per_room) {
    // Two obstacles both covering room 2: the room stays blocked until BOTH are removed.
    NavField nf = threeRoomChain();
    const auto first = nf.applyObstacle(Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    const auto second = nf.applyObstacle(Vector3(120.f, -100.f, -10.f), Vector3(280.f, 100.f, 10.f));
    CHECK(nf.isRoomBlocked(2));
    nf.removeObstacleEffect(first);
    CHECK(nf.isRoomBlocked(2));
    nf.removeObstacleEffect(second);
    CHECK(!nf.isRoomBlocked(2));
}

TEST_CASE(navfield_nav_link_is_obstructed_when_an_endpoint_room_is_blocked) {
    // A nav link is obstructed when either endpoint ROOM is in its segment's blocked-room set.
    // The port used to ask whether either endpoint SEGMENT had disappeared from hasSegment(),
    // which only made sense under the old whole-segment model.
    NavField nf = threeRoomChain();
    nf.setNavLinks({{Vector3(-50.f, 0.f, 0.f), Vector3(150.f, 0.f, 0.f), 0, 0, 77}});
    CHECK(!nf.isNavLinkObstructed(77));

    const auto affected = nf.applyObstacle(Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    CHECK(nf.isNavLinkObstructed(77));   // end room (2) is blocked
    nf.removeObstacleEffect(affected);
    CHECK(!nf.isNavLinkObstructed(77));

    CHECK(!nf.isNavLinkObstructed(12345));  // an id this field never saw is not obstructed
}

TEST_CASE(navfield_search_may_leave_a_blocked_room_into_its_own_starting_segment) {
    // One exception, computed per expansion step by the driver: when the room being expanded is
    // itself closed, the search may still step into rooms whose segment equals the START room's
    // segment. It lets an AI standing inside a closed area walk out; it does not let anyone route
    // THROUGH other closed areas.
    //
    // Room 1 and room 2 share segment 1 here, so a search starting in a blocked room 1 must still
    // be able to reach room 2.
    NavField nf;
    nf.setRooms({NavRoom{-100.f, 0.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f},
                 NavRoom{0.f, 100.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f}});
    nf.setDoors({{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)}});
    nf.upsertSegment(world::navigation::NavSegment{1, Vector3(0.f, 0.f, 0.f)});
    nf.applyObstacle(Vector3(-100.f, -100.f, -10.f), Vector3(-1.f, 100.f, 10.f));
    CHECK(nf.isRoomBlocked(1));
    CHECK(!nf.isRoomBlocked(2));

    // The destination room is in the start room's own segment, so the escape hatch applies.
    CHECK(nf.findDetailedPath({Vector3(-50.f, 0.f, 0.f), Vector3(50.f, 0.f, 0.f)}).has_value());
}

TEST_CASE(navfield_apply_obstacle_floor_aligned_bottom_still_blocks_the_room) {
    // threeRoomChain's rooms all have their 4 corner heights at the default floor value 0. An
    // obstacle whose AABB bottom sits EXACTLY at that floor value -- the normal case for an object
    // resting on the ground -- must still block the room. A strict Z test (zHi <= minCorner.z)
    // silently skipped every room in this exact common case: id valid, affected list EMPTY,
    // nothing blocked, topologyVersion() not even bumped.
    NavField nf = threeRoomChain();
    const auto before = nf.topologyVersion();
    const auto affected = nf.applyObstacle(Vector3(100.f, -100.f, 0.f), Vector3(300.f, 100.f, 10.f));
    CHECK_EQ(affected.size(), size_t(1));
    CHECK(!affected.empty() && affected[0] == uint64_t(2));
    CHECK(nf.topologyVersion() != before);
    CHECK(nf.isRoomBlocked(2));
}

TEST_CASE(navfield_clear_resets_obstruction_tracking_not_just_clear_all) {
    // clear() alone (not clearAll()) must also reset obstruction state. Without it a room id left
    // blocked by an obstacle survives a plain clear() and taints freshly loaded topology -- and
    // setRooms reassigns ids, so a brand new room can inherit a stale block purely by reusing one.
    NavField nf = threeRoomChain();
    const auto affected = nf.applyObstacle(Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    CHECK(!affected.empty());
    CHECK(nf.isRoomBlocked(2));

    nf.clear();  // NOT clearAll() -- this is the direct regression target

    nf.setRooms({NavRoom{-100.f, 100.f, -100.f, 100.f, 1},
                 NavRoom{100.f, 300.f, -100.f, 100.f, 1}});
    nf.upsertSegment(world::navigation::NavSegment{1, Vector3(0.f, 0.f, 0.f)});
    CHECK(!nf.isRoomBlocked(2));  // must NOT still be blocked from before clear()
}

TEST_CASE(navfield_clear_all_resets_every_navfield_subsystem) {
    NavField nf = threeRoomChain();
    nf.addPositionReservation(Vector3(0.f, 0.f, 0.f), 10.f, -1.f, -1.f, 0, false);
    const auto before = nf.topologyVersion();

    nf.clearAll();

    CHECK(nf.rooms().empty());
    CHECK(!nf.hasSegment(1));
    CHECK(!nf.hasSegment(2));
    CHECK(!nf.hasSegment(3));
    CHECK(nf.isPositionUnreserved(Vector3(0.f, 0.f, 0.f), 10.f, -1.f, -1.f, 0, false));
    CHECK(nf.topologyVersion() != before);

    // Doors are gone too -- rooms 1/2/3 no longer exist as room ids, so a fresh setRooms/setDoors
    // call must not silently inherit stale door data from before clearAll().
    const auto path = nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(50, 0, 0)});
    CHECK(!path.has_value());
}

TEST_CASE(navfield_walkability_off_mesh_start_with_entry_disallowed_blocks_at_from) {
    // allowEntry=false must keep blocking immediately at `from` with no walk at all when `from`
    // itself is off-mesh -- unrelated to the new border-crossing logic, but must survive it.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1},
        NavRoom{0, 100, -100, 100, 1},
    });
    const Vector3 offMesh(-500.f, 0.f, 0.f);
    const auto hit = nf.testWalkability(offMesh, Vector3(50, 0, 0), false);
    CHECK(hit.blocked);
    CHECK(nearf3(hit.tracePos, offMesh));
}

// --- Task 6: isPositionOffMesh (the faithful off-mesh primitive for NavTracker:lost) ----------

TEST_CASE(navfield_is_position_off_mesh_true_outside_all_rooms) {
    NavField nf;
    nf.setRooms({ NavRoom{-100.f, 100.f, -100.f, 100.f, 1} });
    nf.upsertSegment(NavSegment{1, Vector3(0.f, 0.f, 0.f)});  // registered + enabled
    CHECK(!nf.isPositionOffMesh(Vector3(0.f, 0.f, 0.f)));
    CHECK(nf.isPositionOffMesh(Vector3(9999.f, 9999.f, 0.f)));
}

TEST_CASE(navfield_is_position_off_mesh_true_when_room_segment_never_registered) {
    // Room resolves, but its owning segment id was never upserted -- unknown native state, which
    // for an off-mesh predicate must read OFF-mesh, never a permissive "on mesh".
    NavField nf;
    nf.setRooms({ NavRoom{-100.f, 100.f, -100.f, 100.f, 42} });
    CHECK(nf.isPositionOffMesh(Vector3(0.f, 0.f, 0.f)));
}

TEST_CASE(navfield_is_position_off_mesh_true_inside_a_disabled_room) {
    // A position squarely inside a room is off-mesh when that room's owning segment is disabled —
    // move() only accepts an ENABLED room. This is the behaviour that distinguishes
    // isPositionOffMesh from bare findRoomId.
    NavField nf;
    nf.setRooms({ NavRoom{-100.f, 100.f, -100.f, 100.f, 7} });
    nf.upsertSegment(NavSegment{7, Vector3(0.f, 0.f, 0.f)});
    const Vector3 inside(0.f, 0.f, 0.f);
    CHECK(!nf.isPositionOffMesh(inside));
    nf.setSegmentEnabled(7, false);
    CHECK(nf.isPositionOffMesh(inside));
    nf.setSegmentEnabled(7, true);
    CHECK(!nf.isPositionOffMesh(inside));
}

TEST_CASE(navfield_detailed_path_routes_from_a_caller_supplied_room_for_an_offmesh_start) {
    // The case that silently failed every AI advance_path: a unit standing just off the mesh whose
    // TRACKER still holds a real room. detailed_search reads that room out of the tracker and
    // never looks the position up, so the search runs normally — the endpoint being off-mesh is
    // not a reason to fail.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
    });
    nf.setDoors({
        world::navigation::NavDoor{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)},
    });

    world::navigation::NavPathQuery q;
    q.from = Vector3(-110.f, 0.f, 0.f);       // off-mesh, as the unit really stands
    q.to = Vector3(50.f, 0.f, 0.f);
    q.fromRoom = 1;                            // what the tracker holds
    q.fromSnap = Vector3(-100.f, 0.f, 0.f);    // native's tracker+76 entry point
    const auto path = nf.findDetailedPath(q);
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(3));
    CHECK(nearf3((*path)[0].position, Vector3(-100.f, 0.f, 0.f)));
    CHECK(nearf3((*path)[1].position, Vector3(0.f, 0.f, 0.f)));
    CHECK(nearf3((*path)[2].position, Vector3(50.f, 0.f, 0.f)));
}

TEST_CASE(navfield_detailed_path_two_offmesh_trackers_still_route_on_their_stored_rooms) {
    // Both endpoints off-mesh is only fail-closed when this function GUESSED both rooms by
    // snapping. Two trackers supply two resolved rooms, and native routes them like any other pair
    // (`if (v152 == v135)` compares those stored rooms, then queues an ordinary search).
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
    });
    nf.setDoors({
        world::navigation::NavDoor{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)},
    });

    world::navigation::NavPathQuery q;
    q.from = Vector3(-110.f, 0.f, 500.f);
    q.to = Vector3(110.f, 0.f, 500.f);
    q.fromRoom = 1;
    q.fromSnap = Vector3(-100.f, 0.f, 0.f);
    q.toRoom = 2;
    q.toSnap = Vector3(100.f, 0.f, 0.f);
    CHECK(nf.findDetailedPath(q).has_value());
}

TEST_CASE(navfield_detailed_path_same_stored_room_is_a_direct_two_point_route) {
    // Native's synchronous fast path: equal stored room pointers return {from, to} with no search
    // queued and no way to fail.
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f}});

    world::navigation::NavPathQuery q;
    q.from = Vector3(-50.f, 0.f, 0.f);
    q.to = Vector3(50.f, 0.f, 0.f);
    q.fromRoom = 1;
    q.toRoom = 1;
    const auto path = nf.findDetailedPath(q);
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(1));
    CHECK(nearf3((*path)[0].position, Vector3(50.f, 0.f, 0.f)));
}

TEST_CASE(navfield_detailed_path_guessing_both_rooms_itself_routes_like_a_caller_supplied_pair) {
    // A position-only request whose endpoints both snap is not refused: the endpoint resolver
    // resolves both (snap slot pre-set, strict-only flag clear), so the search sees two real room
    // identities and treats them exactly like a caller-supplied pair — same room, direct route;
    // different rooms, queued door search.
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f}});
    CHECK(nf.findDetailedPath({Vector3(-1000.f, 0.f, 0.f), Vector3(1000.f, 0.f, 0.f)}).has_value());
}

TEST_CASE(navfield_room_floor_heights_decide_which_stacked_room_a_position_belongs_to) {
    // Regression for the set_navfield parser dropping the room "height" table: with every corner
    // height left at 0 the point-in-room test measured |pos.z - 0| against its 150 tolerance, so a
    // level whose floor sits at z ~ 140-160 resolved by a few centimetres of luck and two storeys
    // sharing an XY footprint were indistinguishable. Same footprint, two floors, 300 apart.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 100, -100, 100, 11, 150.f, 150.f, 150.f, 150.f},
        NavRoom{-100, 100, -100, 100, 22, 450.f, 450.f, 450.f, 450.f},
    });
    CHECK(nf.findNavSegment(Vector3(0.f, 0.f, 150.f)) == 11);
    CHECK(nf.findNavSegment(Vector3(0.f, 0.f, 450.f)) == 22);
    // A position standing on the lower floor is ON the mesh, not 150 units away from a z==0 plane.
    CHECK(nf.findRoomId(Vector3(0.f, 0.f, 155.f)) != 0);
}

TEST_CASE(navfield_room_floor_height_is_interpolated_across_a_sloped_room) {
    // The four corners are a bilinear floor, not one flat value: a ramp resolves along its slope.
    NavField nf;
    nf.setRooms({NavRoom{0, 100, 0, 100, 7, 200.f, 200.f, 0.f, 0.f}});
    CHECK(nf.findRoomId(Vector3(0.f, 50.f, 0.f)) != 0);     // low end
    CHECK(nf.findRoomId(Vector3(100.f, 50.f, 200.f)) != 0); // high end
    CHECK(nf.findRoomId(Vector3(100.f, 50.f, 0.f)) == 0);   // 200 below the floor there
}

TEST_CASE(navfield_detailed_path_crosses_an_animated_nav_link) {
    // Two rooms with NO door between them, joined only by a nav link (a ladder/vault/animated
    // doorway). The search expands the current room's link list alongside its doors, so this route
    // exists; a door-only graph has no route at all, which is how an escort or scripted AI walked
    // partway and then failed its advance path silently.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 2, 0.f, 0.f, 0.f, 0.f},
    });
    CHECK(!nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(50, 0, 0)}).has_value());

    nf.setNavLinks({{Vector3(-10.f, 0.f, 0.f), Vector3(10.f, 0.f, 0.f), 0, 0, 42}});
    const auto path = nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(50, 0, 0)});
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(2));
    CHECK(nearf3((*path)[0].position, Vector3(10.f, 0.f, 0.f)));   // the link's end position
    // The step is TAGGED with the link id: the binding swaps it for the Lua link object, which is
    // how CopActionWalk knows to play the traversal animation instead of walking the line.
    CHECK((*path)[0].navLinkId == 42);
    CHECK(nearf3((*path)[1].position, Vector3(50.f, 0.f, 0.f)));
    CHECK((*path)[1].navLinkId == 0);
}

TEST_CASE(navfield_nav_links_are_one_way) {
    // Nav links are one-way: the search matches the link's START room only — the reverse direction
    // needs its own link, exactly as the level author placed them.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 2, 0.f, 0.f, 0.f, 0.f},
    });
    nf.setNavLinks({{Vector3(-10.f, 0.f, 0.f), Vector3(10.f, 0.f, 0.f), 0, 0, 42}});
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(50, 0, 0)}).has_value());
    CHECK(!nf.findDetailedPath({Vector3(50, 0, 0), Vector3(-50, 0, 0)}).has_value());
}

TEST_CASE(navfield_detailed_path_respects_nav_link_access) {
    // Линк несёт access-маску (ладдер «только для копов»), а запрос — свой фильтр.
    // Формула та же, что в NavLink:check_access:
    //   (access & forbidden) == 0 && (required & access) == required
    // Без этой проверки гражданский получал маршрут через копский линк, а потом
    // CopActionWalk упирался в шаг, который юнит не умеет проигрывать.
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        NavRoom{0, 100, -100, 100, 2, 0.f, 0.f, 0.f, 0.f},
    });
    // access = 4 (бит 2, «cop»), дверей между комнатами нет — только этот линк.
    nf.setNavLinks({{Vector3(-10.f, 0.f, 0.f), Vector3(10.f, 0.f, 0.f), 0, 0, 42, 4}});

    // Запрос без требований проходит: линк ничего не запрещает.
    {
        NavPathQuery q;
        q.from = Vector3(-50, 0, 0);
        q.to = Vector3(50, 0, 0);
        CHECK(nf.findDetailedPath(q).has_value());
    }
    // Требуем бит 2 — линк его несёт, маршрут есть.
    {
        NavPathQuery q;
        q.from = Vector3(-50, 0, 0);
        q.to = Vector3(50, 0, 0);
        q.accessRequired = 4;
        CHECK(nf.findDetailedPath(q).has_value());
    }
    // Требуем бит 1 — у линка его нет, маршрута нет.
    {
        NavPathQuery q;
        q.from = Vector3(-50, 0, 0);
        q.to = Vector3(50, 0, 0);
        q.accessRequired = 2;
        CHECK(!nf.findDetailedPath(q).has_value());
    }
    // Бит 2 запрещён, а линк его несёт — маршрута нет.
    {
        NavPathQuery q;
        q.from = Vector3(-50, 0, 0);
        q.to = Vector3(50, 0, 0);
        q.accessForbidden = 4;
        CHECK(!nf.findDetailedPath(q).has_value());
    }
}

TEST_CASE(navfield_nav_link_endpoints_snap_instead_of_dropping_the_link) {
    // The nav link constructor resolves BOTH ends through the two-pass strict-then-ring-snap
    // resolver -- the same one detailed_search uses -- and then writes the snapped point back into
    // the link's END position, leaving the start position as given. This used to be strict
    // containment on both ends, which dropped the link outright.
    //
    // That mattered far more than it looks: nav links are hand-placed and normally sit slightly
    // off the floor, so strict resolution discarded most of them, and nav links are what joins
    // regions the door graph leaves separate. The symptom was a room graph in islands and AI
    // failing "no route" whenever a route crossed an island boundary.
    NavField nf;
    nf.setRooms({NavRoom{-100.f, -10.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f},
                 NavRoom{10.f, 100.f, -100.f, 100.f, 2, 0.f, 0.f, 0.f, 0.f}});
    // Both ends are in the gap between the rooms, off-mesh for a strict test: the start beside
    // room 1, the end beside room 2.
    nf.setNavLinks({{Vector3(-5.f, 0.f, 0.f), Vector3(5.f, 0.f, 0.f), 0, 0, 7}});

    CHECK(nf.navLinks().size() == 1);
    if (nf.navLinks().size() == 1) {
        const auto& link = nf.navLinks().front();
        CHECK(link.startRoom == 1);
        CHECK(link.endRoom == 2);
        // The start keeps the position it was given...
        CHECK(link.startPos.x == -5.f);
        // ...while the end is replaced by its snap point, which must lie inside room 2.
        CHECK(link.endPos.x >= 10.f);
    }
}

TEST_CASE(navfield_nav_link_with_no_room_at_all_is_not_registered) {
    // The one case that still drops: a field with no rooms leaves both ends unresolved, so the
    // link can never be an edge. Native stores it with a null room pointer instead, which is
    // equally untraversable — keeping it here would only add an unreachable roomLinks_ entry.
    NavField nf;
    nf.setNavLinks({{Vector3(-10.f, 0.f, 0.f), Vector3(9999.f, 0.f, 0.f), 0, 0, 7}});
    CHECK(nf.navLinks().empty());
}

TEST_CASE(navfield_clear_bumps_the_topology_version) {
    // NavSearchService fails a queued search whose topology moved under it by comparing this
    // counter. clear() wipes rooms, doors, segments and reservations — the largest topology
    // change there is — so a search submitted before it must not be allowed to complete as if
    // nothing happened. clearAll() already bumped; clear() alone did not, and clearWorldStubs()
    // calls exactly that.
    NavField nf;
    nf.setRooms({ NavRoom{-100.f, 100.f, -100.f, 100.f, 1} });
    const std::uint64_t before = nf.topologyVersion();
    nf.clear();
    CHECK(nf.topologyVersion() != before);
}

TEST_CASE(navfield_upsert_segment_bumps_the_topology_version) {
    // Adding a segment is a topology change by this class's own definition, and a queued search
    // reasoned about a graph that did not contain it.
    NavField nf;
    const std::uint64_t before = nf.topologyVersion();
    nf.upsertSegment(NavSegment{ 1, Vector3(0.f, 0.f, 0.f) });
    CHECK(nf.topologyVersion() != before);
}

TEST_CASE(navfield_upsert_segment_does_not_accumulate_identical_doors) {
    // load_nav_data upserts the same segment more than once (once for the segment itself, again
    // per door while deriving adjacency). Appending unconditionally meant every reload doubled
    // neighbourDoors, which both wastes memory and slows the coarse search's min_element scan.
    NavField nf;
    NavSegment seg{ 1, Vector3(0.f, 0.f, 0.f) };
    seg.neighbourDoors[2].push_back(Vector3(50.f, 0.f, 0.f));
    nf.upsertSegment(seg);
    nf.upsertSegment(seg);
    CHECK_EQ(nf.neighbourDoorsOf(1).at(2).size(), size_t(1));
}

TEST_CASE(navfield_upsert_segment_still_keeps_genuinely_distinct_doors) {
    // The dedup above must not collapse the real case it looks like: two SEPARATE doors between
    // the same pair of segments are legitimate level topology and both must survive.
    NavField nf;
    NavSegment first{ 1, Vector3(0.f, 0.f, 0.f) };
    first.neighbourDoors[2].push_back(Vector3(50.f, 0.f, 0.f));
    nf.upsertSegment(first);
    NavSegment second{ 1, Vector3(0.f, 0.f, 0.f) };
    second.neighbourDoors[2].push_back(Vector3(50.f, 200.f, 0.f));
    nf.upsertSegment(second);
    CHECK_EQ(nf.neighbourDoorsOf(1).at(2).size(), size_t(2));
}

TEST_CASE(navfield_room_lookup_survives_a_room_set_replacement) {
    // findRoomById is about to be backed by an id->index map instead of a linear scan. The map's
    // one real hazard is going stale, and setRooms (which replaces the whole room set and can
    // reassign ids) is the only place that can make it so.
    NavField nf;
    nf.setRooms({ NavRoom{-100.f, 0.f, -100.f, 100.f, 7, 0.f, 0.f, 0.f, 0.f, 42} });
    CHECK_EQ(nf.segmentOfRoom(42), uint64_t(7));

    nf.setRooms({ NavRoom{0.f, 100.f, -100.f, 100.f, 9, 0.f, 0.f, 0.f, 0.f, 43} });
    CHECK_EQ(nf.segmentOfRoom(42), uint64_t(0));   // the old id is gone, not stale
    CHECK_EQ(nf.segmentOfRoom(43), uint64_t(9));

    nf.clear();
    CHECK_EQ(nf.segmentOfRoom(43), uint64_t(0));   // clear() drops the index too
}

TEST_CASE(navfield_detailed_path_is_greedy_best_first_toward_the_target) {
    // The search is ordered by the SQUARED straight-line distance from each crossing point to the
    // target, popping the smallest. Neither fewest doorways nor shortest walked distance: a pure
    // heuristic.
    //
    //   A --(door at 50,950)--> X --(door at 250,950)--> G     2 doors, ~2000 units
    //   A --(100,50)--> Y --(150,50)--> Z --(200,50)--> G      3 doors, ~200 units
    //
    // Target (250, 50). The first expansion offers (100,50) at key 150^2 = 22500 and (50,950) at
    // key 200^2 + 900^2 = 850000, so the corridor is entered and never left. The corridor is also
    // the shorter route here, which is why this fixture cannot tell greedy from Dijkstra on its
    // own — the test below does that.
    NavField nf;
    nf.setRooms({
        NavRoom{   0.f, 100.f,   0.f,  100.f, 1, 0.f, 0.f, 0.f, 0.f, 1 },  // A (start)
        NavRoom{   0.f, 100.f, 900.f, 1000.f, 1, 0.f, 0.f, 0.f, 0.f, 2 },  // X (far detour)
        NavRoom{ 100.f, 150.f,   0.f,  100.f, 1, 0.f, 0.f, 0.f, 0.f, 3 },  // Y
        NavRoom{ 150.f, 200.f,   0.f,  100.f, 1, 0.f, 0.f, 0.f, 0.f, 4 },  // Z
        NavRoom{ 200.f, 300.f,   0.f,  100.f, 1, 0.f, 0.f, 0.f, 0.f, 5 },  // G (goal)
    });
    nf.setDoors({
        NavDoor{ 1, 2, Vector3( 50.f, 950.f, 0.f), Vector3( 50.f, 950.f, 0.f) },
        NavDoor{ 2, 5, Vector3(250.f, 950.f, 0.f), Vector3(250.f, 950.f, 0.f) },
        NavDoor{ 1, 3, Vector3(100.f,  50.f, 0.f), Vector3(100.f,  50.f, 0.f) },
        NavDoor{ 3, 4, Vector3(150.f,  50.f, 0.f), Vector3(150.f,  50.f, 0.f) },
        NavDoor{ 4, 5, Vector3(200.f,  50.f, 0.f), Vector3(200.f,  50.f, 0.f) },
    });

    NavPathQuery q;
    q.from = Vector3(50.f, 50.f, 0.f);
    q.to = Vector3(250.f, 50.f, 0.f);
    const auto path = nf.findDetailedPath(q);
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(4));
    if (path->size() != 4) return;
    CHECK(nearf3((*path)[0].position, Vector3(100.f, 50.f, 0.f)));
    CHECK(nearf3((*path)[1].position, Vector3(150.f, 50.f, 0.f)));
    CHECK(nearf3((*path)[2].position, Vector3(200.f, 50.f, 0.f)));
    CHECK(nearf3((*path)[3].position, Vector3(250.f, 50.f, 0.f)));
}

TEST_CASE(navfield_detailed_path_keeps_the_first_route_that_reaches_a_room) {
    // THE discriminator between greedy best-first and any shortest-path search, and the reason an
    // AI can visibly take a strange way round. Native settles a room the first time it is reached
    // and never relaxes it, so a promising-looking door that leads to an awkward crossing wins over
    // a route found later that is far shorter.
    //
    // Target (300, 300).
    //   A's door to B is at (150,   0) -> key 150^2 + 300^2 = 112500   <- popped first
    //   A's door to C is at (  0, 140) -> key 300^2 + 160^2 = 115600
    //   B's door to G is at (250, -90) -> key  50^2 + 390^2 = 154600   <- G settled HERE
    //   C's door to G is at (290, 290) -> key  10^2 +  10^2 =    200   (never used: G is taken)
    //
    // Walked: via B ~677 units, via C ~480. A Dijkstra on length would take C; native takes B.
    NavField nf;
    nf.setRooms({
        NavRoom{-100.f, 100.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 1 },  // A (start)
        NavRoom{ 200.f, 400.f, -100.f, 100.f, 1, 0.f, 0.f, 0.f, 0.f, 2 },  // B
        NavRoom{-100.f, 100.f,  200.f, 400.f, 1, 0.f, 0.f, 0.f, 0.f, 3 },  // C
        NavRoom{ 200.f, 400.f,  200.f, 400.f, 1, 0.f, 0.f, 0.f, 0.f, 4 },  // G (goal)
    });
    nf.setDoors({
        NavDoor{ 1, 2, Vector3(150.f,   0.f, 0.f), Vector3(150.f,   0.f, 0.f) },
        NavDoor{ 1, 3, Vector3(  0.f, 140.f, 0.f), Vector3(  0.f, 140.f, 0.f) },
        NavDoor{ 2, 4, Vector3(250.f, -90.f, 0.f), Vector3(250.f, -90.f, 0.f) },
        NavDoor{ 3, 4, Vector3(290.f, 290.f, 0.f), Vector3(290.f, 290.f, 0.f) },
    });

    NavPathQuery q;
    q.from = Vector3(0.f, 0.f, 0.f);
    q.to = Vector3(300.f, 300.f, 0.f);
    const auto path = nf.findDetailedPath(q);
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(3));
    if (path->size() != 3) return;
    CHECK(nearf3((*path)[0].position, Vector3(150.f,   0.f, 0.f)));  // through B, not C
    CHECK(nearf3((*path)[1].position, Vector3(250.f, -90.f, 0.f)));  // the awkward crossing
    CHECK(nearf3((*path)[2].position, Vector3(300.f, 300.f, 0.f)));
}

TEST_CASE(navfield_detailed_path_prefers_the_door_nearer_the_target) {
    // Two routes of equal doorway count whose first doors sit at wildly different distances from
    // the target: the heuristic picks the near one, which is the common case that keeps AI looking
    // sensible.
    //
    //   A --(100,50)--> N --(200,50)--> G      first door key 150^2  = 22500  <- taken
    //   A --(50,950)--> F --(250,950)--> G     first door key 850000
    NavField nf;
    nf.setRooms({
        NavRoom{   0.f, 100.f,   0.f,  100.f, 1, 0.f, 0.f, 0.f, 0.f, 1 },  // A (start)
        NavRoom{ 100.f, 200.f,   0.f,  100.f, 1, 0.f, 0.f, 0.f, 0.f, 2 },  // N (near)
        NavRoom{   0.f, 100.f, 900.f, 1000.f, 1, 0.f, 0.f, 0.f, 0.f, 3 },  // F (far)
        NavRoom{ 200.f, 300.f,   0.f,  100.f, 1, 0.f, 0.f, 0.f, 0.f, 4 },  // G (goal)
    });
    nf.setDoors({
        NavDoor{ 1, 2, Vector3(100.f,  50.f, 0.f), Vector3(100.f,  50.f, 0.f) },
        NavDoor{ 2, 4, Vector3(200.f,  50.f, 0.f), Vector3(200.f,  50.f, 0.f) },
        NavDoor{ 1, 3, Vector3( 50.f, 950.f, 0.f), Vector3( 50.f, 950.f, 0.f) },
        NavDoor{ 3, 4, Vector3(250.f, 950.f, 0.f), Vector3(250.f, 950.f, 0.f) },
    });

    NavPathQuery q;
    q.from = Vector3(50.f, 50.f, 0.f);
    q.to = Vector3(250.f, 50.f, 0.f);
    const auto path = nf.findDetailedPath(q);
    CHECK(path.has_value());
    if (!path) return;
    CHECK_EQ(path->size(), size_t(3));
    if (path->size() != 3) return;
    CHECK(nearf3((*path)[0].position, Vector3(100.f, 50.f, 0.f)));
    CHECK(nearf3((*path)[1].position, Vector3(200.f, 50.f, 0.f)));
    CHECK(nearf3((*path)[2].position, Vector3(250.f, 50.f, 0.f)));
}

TEST_CASE(navfield_random_position_is_reproducible_across_fields) {
    // Two identically-built fields must answer identically. This used to be seeded from
    // std::random_device, so the same level diverged between runs and a reported "the AI
    // wandered somewhere it should not" could not be reproduced.
    const auto build = []() {
        NavField nf;
        nf.setRooms({ NavRoom{0.f, 100.f, 0.f, 100.f, 7, 0.f, 0.f, 0.f, 0.f, 1} });
        nf.upsertSegment(NavSegment{ 7, Vector3(50.f, 50.f, 0.f) });
        return nf;
    };
    NavField a = build();
    NavField b = build();

    for (int i = 0; i < 8; ++i) {
        const auto pa = a.randomPositionInSegment(7);
        const auto pb = b.randomPositionInSegment(7);
        CHECK(pa.has_value());
        CHECK(pb.has_value());
        if (!pa || !pb) return;
        CHECK(nearf3(*pa, *pb));
    }
}

TEST_CASE(navfield_random_position_still_varies_within_one_field) {
    // Deterministic must not mean constant -- successive draws still have to move around, or
    // every AI sent to "a random spot in this segment" would queue on one point.
    NavField nf;
    nf.setRooms({ NavRoom{0.f, 1000.f, 0.f, 1000.f, 7, 0.f, 0.f, 0.f, 0.f, 1} });
    nf.upsertSegment(NavSegment{ 7, Vector3(500.f, 500.f, 0.f) });

    const auto first = nf.randomPositionInSegment(7);
    CHECK(first.has_value());
    if (!first) return;
    bool sawDifferent = false;
    for (int i = 0; i < 8 && !sawDifferent; ++i) {
        const auto next = nf.randomPositionInSegment(7);
        if (next && !nearf3(*next, *first)) sawDifferent = true;
    }
    CHECK(sawDifferent);
}
