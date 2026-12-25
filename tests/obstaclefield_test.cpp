// ObstacleField: id-lifecycle bookkeeping on top of NavField::applyObstacle/removeObstacleEffect
// (Task 4). See ObstacleField.hpp for what this class does and does not own.
//
// Fixtures deliberately span TWO distinct rooms/segments connected by an explicit door (mirroring
// NavField's own threeRoomChain fixture in navfield_test.cpp), not a single room: findDetailedPath
// takes a synchronous same-room fast path (NavField.hpp: "same start/end room is the synchronous
// {query.to} fast path") that returns success unconditionally, without consulting segment
// enabled/blocked state at all -- so a single-room from/to pair can never actually observe an
// obstacle's blocking effect.
#include "test_main.hpp"
#include "diesel/navigation/ObstacleField.hpp"
#include "diesel/navigation/NavField.hpp"

using world::navigation::NavField;
using world::navigation::NavRoom;
using world::navigation::NavDoor;
using world::navigation::NavSegment;
using world::navigation::ObstacleField;
using core::math::Vector3;

namespace {
    // Two rooms side by side (room 1: x in [-100,100], room 2: x in [100,300]) joined by a door,
    // each owning its own segment -- so a path from room 1 to room 2 must cross segment 2, and an
    // obstacle over room 2's footprint can sever it (observable via both findPath's segment graph
    // and findDetailedPath's room-door graph).
    NavField twoRoomsWithDoor() {
        NavField nf;
        nf.setRooms({
            NavRoom{-100.f, 100.f, -100.f, 100.f, 1, 0, 0, 0, 0, 1},
            NavRoom{100.f, 300.f, -100.f, 100.f, 2, 0, 0, 0, 0, 2},
        });
        nf.setDoors({NavDoor{1, 2, Vector3(100.f, -20.f, 0.f), Vector3(100.f, 20.f, 0.f)}});
        NavSegment s1{1, Vector3(0.f, 0.f, 0.f)};
        s1.neighbourDoor[2] = Vector3(100.f, 0.f, 0.f);
        NavSegment s2{2, Vector3(200.f, 0.f, 0.f)};
        s2.neighbourDoor[1] = Vector3(100.f, 0.f, 0.f);
        nf.upsertSegment(s1);
        nf.upsertSegment(s2);
        return nf;
    }
}

TEST_CASE(obstaclefield_add_blocks_the_affected_segment_from_pathing) {
    NavField nf = twoRoomsWithDoor();
    ObstacleField of(nf);
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());
    const auto id = of.addObstacle(Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    CHECK(!nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());
    of.removeObstacle(id);
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());
}

TEST_CASE(obstaclefield_add_obstacle_bumps_topology_version) {
    NavField nf = twoRoomsWithDoor();
    ObstacleField of(nf);
    const auto before = nf.topologyVersion();
    of.addObstacle(Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    CHECK(nf.topologyVersion() != before);
}

TEST_CASE(obstaclefield_removing_same_id_twice_is_a_noop_the_second_time) {
    NavField nf = twoRoomsWithDoor();
    ObstacleField of(nf);
    const auto id = of.addObstacle(Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    of.removeObstacle(id);
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());

    const auto versionAfterFirstRemove = nf.topologyVersion();
    of.removeObstacle(id);  // second removal of the same id: must be a genuine no-op
    CHECK_EQ(nf.topologyVersion(), versionAfterFirstRemove);
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());
}

TEST_CASE(obstaclefield_removing_unknown_id_is_a_noop) {
    NavField nf = twoRoomsWithDoor();
    ObstacleField of(nf);
    const auto before = nf.topologyVersion();
    of.removeObstacle(999);  // never returned by addObstacle
    CHECK_EQ(nf.topologyVersion(), before);
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());
}

TEST_CASE(obstaclefield_clear_removes_every_tracked_obstacle) {
    NavField nf = twoRoomsWithDoor();
    ObstacleField of(nf);
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());

    // Two OVERLAPPING obstacles, both covering the destination room's footprint (segment 2),
    // so removing just one via clear()'s per-obstacle removeObstacleEffect call must still leave
    // the path blocked until the refcount the underlying NavField keeps (see NavField.hpp
    // applyObstacle: "Multiple overlapping obstacles are reference-counted per segment") drops to
    // zero on the second removal -- proving clear() reverses every tracked obstacle, not just one.
    of.addObstacle(Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    of.addObstacle(Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    CHECK(!nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());

    of.clear();
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());
}

// Object-identity layer (addObstacleForObject/removeObstacleForObject/removeObstacleForId),
// moved here from WorldBinding.cpp's own s_obstacleIdByObject map (see ObstacleField.hpp). `obj`
// is only ever used as an opaque pointer-identity key here -- never dereferenced -- so a fake
// pointer to the forward-declared, never-defined SceneNode is enough; no real SceneNode instance
// or its .cpp needs linking into this target.
namespace {
    SceneNode* const kFakeObjA = reinterpret_cast<SceneNode*>(0x1);
    SceneNode* const kFakeObjB = reinterpret_cast<SceneNode*>(0x2);
}

TEST_CASE(obstaclefield_add_obstacle_for_object_is_find_or_insert) {
    NavField nf = twoRoomsWithDoor();
    ObstacleField of(nf);
    const auto before = nf.topologyVersion();
    const auto id1 = of.addObstacleForObject(kFakeObjA, Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    const auto afterFirst = nf.topologyVersion();
    CHECK(afterFirst != before);  // the first call actually applied the obstacle

    // Same object again: must return the SAME id and must NOT re-apply (no second topology bump).
    const auto id2 = of.addObstacleForObject(kFakeObjA, Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    CHECK_EQ(id1, id2);
    CHECK_EQ(nf.topologyVersion(), afterFirst);
}

TEST_CASE(obstaclefield_remove_obstacle_for_object_releases_it_and_is_a_noop_for_unknown_objects) {
    NavField nf = twoRoomsWithDoor();
    ObstacleField of(nf);
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());

    of.addObstacleForObject(kFakeObjA, Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    CHECK(!nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());

    // An object never registered (kFakeObjB) is a silent no-op -- must not disturb kFakeObjA's
    // still-active obstacle.
    of.removeObstacleForObject(kFakeObjB);
    CHECK(!nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());

    of.removeObstacleForObject(kFakeObjA);
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());
}

TEST_CASE(obstaclefield_remove_obstacle_for_id_also_forgets_the_object_identity) {
    NavField nf = twoRoomsWithDoor();
    ObstacleField of(nf);
    const auto id = of.addObstacleForObject(kFakeObjA, Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));

    // Removing by the raw id (as Lua's remove_obstacle(id_number) path does) must forget the
    // object<->id mapping too, not just the underlying obstacle -- otherwise a later
    // addObstacleForObject(kFakeObjA, ...) would wrongly hand back the now-dead id instead of
    // applying a fresh obstacle.
    of.removeObstacleForId(id);
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());

    const auto id2 = of.addObstacleForObject(kFakeObjA, Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    CHECK(!nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());  // really re-applied
    of.removeObstacleForId(id2);
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());
}

TEST_CASE(obstaclefield_clear_also_forgets_object_identities) {
    NavField nf = twoRoomsWithDoor();
    ObstacleField of(nf);
    of.addObstacleForObject(kFakeObjA, Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    of.clear();
    CHECK(nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());

    // If clear() had left the identity mapping behind, this would wrongly be treated as a repeat
    // of the same (now-forgotten) obstacle and skip re-applying it.
    const auto before = nf.topologyVersion();
    of.addObstacleForObject(kFakeObjA, Vector3(100.f, -100.f, -10.f), Vector3(300.f, 100.f, 10.f));
    CHECK(nf.topologyVersion() != before);
    CHECK(!nf.findDetailedPath({Vector3(-50, 0, 0), Vector3(200, 0, 0)}).has_value());
}
