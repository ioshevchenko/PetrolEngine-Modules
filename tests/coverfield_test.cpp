// CoverField: find_cover / find_cover_in_cone / find_cover_in_set behavior.
// See CoverField.hpp for which parts of this pipeline are documented approximations.
#include "test_main.hpp"
#include "diesel/navigation/CoverField.hpp"
#include "diesel/navigation/NavField.hpp"

using world::navigation::CoverField;
using world::navigation::CoverQuery;
using world::navigation::CoverResult;
using world::navigation::CoverSlot;
using world::navigation::NavField;
using world::navigation::NavRoom;
using core::math::Vector3;

TEST_CASE(coverfield_reservation_radius_and_future_reservations) {
    // Reservation radius is 40.0, with startT and expireT both 0. The time bounds are the
    // behavioural half: with -1 any overlapping reservation blocks a cover, while with 0 a
    // reservation that only STARTS in the future does not.
    NavField nf;
    nf.setRooms({NavRoom{-1000, 1000, -1000, 1000, 1}});
    CoverField cf(nf);
    const auto id = cf.registerCover(CoverSlot{0, Vector3(0.f, 0.f, 0.f), Vector3(0.f, 1.f, 0.f), 1});

    CoverQuery q;
    q.position = Vector3(0.f, 0.f, 0.f);
    q.forward = Vector3(1.f, 0.f, 0.f);

    // A reservation 50 units away with radius 5: reach 45 under the real radius 40, so it does
    // NOT overlap; under the old 60 it would have (65 > 50) and the cover would have vanished.
    nf.addPositionReservation(Vector3(50.f, 0.f, 0.f), 5.f, -1.f, -1.f, 0, false);
    const auto stillThere = cf.findCover(q);
    CHECK(stillThere.has_value());
    if (stillThere) CHECK_EQ(stillThere->coverId, id);

    // A reservation right on top of the cover does block it.
    const long long blocking =
        nf.addPositionReservation(Vector3(0.f, 0.f, 0.f), 5.f, -1.f, -1.f, 0, false);
    CHECK(!cf.findCover(q).has_value());
    nf.removePositionReservation(blocking);

    // One that only starts in the future does not: startT > 0 fails the second time gate
    // once the query passes expireT = 0.
    nf.addPositionReservation(Vector3(0.f, 0.f, 0.f), 5.f, /*startT*/ 100.f, -1.f, 0, false);
    const auto future = cf.findCover(q);
    CHECK(future.has_value());
    if (future) CHECK_EQ(future->coverId, id);
}

TEST_CASE(coverfield_variation_z_rejects_cover_on_another_storey) {
    // find_cover's `variation_z` is a hard Z band around near_pos, not a soft preference: the
    // search box's z extent uses near.z -/+ v. A generous max_distance must not admit a storey
    // away; the standard query path passes 250.
    NavField nf;
    nf.setRooms({NavRoom{-1000, 1000, -1000, 1000, 1}});
    CoverField field(nf);
    const auto sameId = field.registerCover(
        CoverSlot{0, Vector3(400.f, 0.f, 0.f), Vector3(0.f, 1.f, 0.f), 1});
    // Closer than the same-floor slot even in 3D (304 vs 400), so only the Z band can exclude it.
    const auto uphillId = field.registerCover(
        CoverSlot{0, Vector3(50.f, 0.f, 300.f), Vector3(0.f, 1.f, 0.f), 1});

    CoverQuery q;
    q.position = Vector3(0.f, 0.f, 0.f);
    q.forward = Vector3(1.f, 0.f, 0.f);
    q.maxDistance = 5000.f;

    // Without the band the storey-up slot wins outright on distance.
    const auto unbanded = field.findCover(q);
    CHECK(unbanded.has_value());
    if (unbanded) CHECK_EQ(unbanded->coverId, uphillId);

    q.variationZ = 250.f;
    const auto banded = field.findCover(q);
    CHECK(banded.has_value());
    if (banded) CHECK_EQ(banded->coverId, sameId);
}

TEST_CASE(coverfield_register_and_find_returns_the_registered_slot) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    const auto id = cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});
    const auto result = cf.findCover(CoverQuery{Vector3(0, 0, 0), Vector3(1, 0, 0)});
    CHECK(result.has_value());
    CHECK(result->coverId == id);
}

TEST_CASE(coverfield_find_cover_returns_nullopt_when_no_cover_registered) {
    NavField nf;
    CoverField cf(nf);
    CHECK(!cf.findCover(CoverQuery{Vector3(0, 0, 0), Vector3(1, 0, 0)}).has_value());
}

TEST_CASE(coverfield_remove_cover_excludes_it_from_later_queries) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    const auto id = cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});
    cf.removeCover(id);
    CHECK(!cf.findCover(CoverQuery{Vector3(0, 0, 0), Vector3(1, 0, 0)}).has_value());
}

TEST_CASE(coverfield_clear_removes_all_covers) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});
    cf.clear();
    CHECK(!cf.findCover(CoverQuery{Vector3(0, 0, 0), Vector3(1, 0, 0)}).has_value());
}

TEST_CASE(coverfield_find_cover_skips_cover_in_blocked_segment) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    // setSegmentBlockedMask/setSegmentEnabled only affect a segment already present in NavField's
    // own segment map (matches navfield_test.cpp's convention of upsertSegment before mutating it).
    nf.upsertSegment(world::navigation::NavSegment{1, Vector3(0, 0, 0)});
    // Block segment 1 for every access filter (mask ~0ull matches any nonzero query filter).
    nf.setSegmentBlockedMask(1, ~0ull);
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});

    CoverQuery query{Vector3(0, 0, 0), Vector3(1, 0, 0)};
    query.accessFilter = 1;
    CHECK(!cf.findCover(query).has_value());
}

TEST_CASE(coverfield_find_cover_skips_cover_in_disabled_segment) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    nf.upsertSegment(world::navigation::NavSegment{1, Vector3(0, 0, 0)});
    nf.setSegmentEnabled(1, false);
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});

    CHECK(!cf.findCover(CoverQuery{Vector3(0, 0, 0), Vector3(1, 0, 0)}).has_value());
}

TEST_CASE(coverfield_find_cover_skips_cover_reserved_with_overlapping_filter) {
    // See CoverField.cpp's passesAccessFilter: reservation filtering (open question 2) is
    // implemented as a documented inference by reusing NavField::isPositionUnreserved, keyed off
    // the same accessFilter the query passes for segment-blocked-mask filtering.
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    nf.addPositionReservation(Vector3(10, 0, 0), 5.f, -1.f, -1.f, 1, true);
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});

    CoverQuery query{Vector3(0, 0, 0), Vector3(1, 0, 0)};
    query.accessFilter = 1; // Same filter as the reservation -> per NavField's own contract,
                             // same-filter reservations never block each other... but
                             // isPositionUnreserved is called with hasFilter=true and a DIFFERENT
                             // filter value below to force an overlap.
    CHECK(cf.findCover(query).has_value()); // same filter: reservation does not block.

    CoverQuery blockedQuery{Vector3(0, 0, 0), Vector3(1, 0, 0)};
    blockedQuery.accessFilter = 2; // Different filter than the reservation's -> overlaps and blocks.
    CHECK(!cf.findCover(blockedQuery).has_value());
}

TEST_CASE(coverfield_find_cover_rejects_cover_facing_away_from_threat) {
    // Cover at (10,0,0) whose stored `direction` is +X (the direction it protects against).
    // A threat on the -X side of the cover means the cover's protected direction points AWAY
    // from the threat, so facesThreat() (dot(direction, normalize(threat - cover)) >= 0.7)
    // should reject it.
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});

    CoverQuery query{Vector3(0, 0, 0), Vector3(1, 0, 0)};
    query.threat = Vector3(-50, 0, 0); // Threat is on the -X side, opposite the cover's +X direction.
    CHECK(!cf.findCover(query).has_value());
}

TEST_CASE(coverfield_find_cover_accepts_cover_facing_threat) {
    // Same cover, but the threat is on the +X side, matching the cover's +X protected direction,
    // so it should be accepted.
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    const auto id = cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});

    CoverQuery query{Vector3(0, 0, 0), Vector3(1, 0, 0)};
    query.threat = Vector3(50, 0, 0);
    const auto result = cf.findCover(query);
    CHECK(result.has_value());
    CHECK(result->coverId == id);
}

TEST_CASE(coverfield_forbid_fwd_rejects_cover_when_near_pos_is_on_the_far_side_of_the_threat) {
    // forbid_fwd rejects a candidate when
    // `dot(near_pos - cover.position, normalize(threat - cover.position)) < 0` --
    // near_pos must not sit on the opposite side of the cover from the threat.
    NavField nf;
    nf.setRooms({NavRoom{-200, 200, -100, 100, 1}});
    CoverField cf(nf);
    // Direction faces the threat exactly (+X), so facesThreat's own gate never interferes here.
    cf.registerCover(CoverSlot{0, Vector3(0, 0, 0), Vector3(1, 0, 0), 1});

    CoverQuery query{Vector3(-50, 0, 0), Vector3(1, 0, 0)}; // near_pos on the -X side of the cover
    query.threat = Vector3(100, 0, 0);                      // threat on the +X side
    query.forbidFwd = true;
    CHECK(!cf.findCover(query).has_value());
}

TEST_CASE(coverfield_forbid_fwd_accepts_cover_when_near_pos_is_on_the_threat_side) {
    NavField nf;
    nf.setRooms({NavRoom{-200, 200, -100, 100, 1}});
    CoverField cf(nf);
    const auto id = cf.registerCover(CoverSlot{0, Vector3(0, 0, 0), Vector3(1, 0, 0), 1});

    CoverQuery query{Vector3(50, 0, 0), Vector3(1, 0, 0)}; // near_pos on the SAME (+X) side as the threat
    query.threat = Vector3(100, 0, 0);
    query.forbidFwd = true;
    const auto result = cf.findCover(query);
    CHECK(result.has_value());
    CHECK(result->coverId == id);
}

TEST_CASE(coverfield_forbid_fwd_is_ignored_when_not_set) {
    // Same geometry as the rejecting case above, but forbidFwd left at its default (false): the
    // gate must not fire when the option was not explicitly set.
    NavField nf;
    nf.setRooms({NavRoom{-200, 200, -100, 100, 1}});
    CoverField cf(nf);
    const auto id = cf.registerCover(CoverSlot{0, Vector3(0, 0, 0), Vector3(1, 0, 0), 1});

    CoverQuery query{Vector3(-50, 0, 0), Vector3(1, 0, 0)};
    query.threat = Vector3(100, 0, 0);
    const auto result = cf.findCover(query);
    CHECK(result.has_value());
    CHECK(result->coverId == id);
}

TEST_CASE(coverfield_find_cover_picks_closest_candidate_to_query_position) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(50, 0, 0), Vector3(1, 0, 0), 1});
    const auto nearId = cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});

    const auto result = cf.findCover(CoverQuery{Vector3(0, 0, 0), Vector3(1, 0, 0)});
    CHECK(result.has_value());
    CHECK(result->coverId == nearId);
}

TEST_CASE(coverfield_find_cover_in_cone_finds_candidate_within_angle_and_distance) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    // Threat at origin; near/far both along +X from the threat; a cover sitting directly along
    // that same +X axis, well within [0, far] distance, should qualify.
    const auto id = cf.registerCover(CoverSlot{0, Vector3(20, 0, 0), Vector3(-1, 0, 0), 1});

    const auto result = cf.findCoverInCone(
        Vector3(30, 0, 0), Vector3(0, 0, 0), 45.f, Vector3(40, 0, 0), 0);
    CHECK(result.has_value());
    CHECK(result->coverId == id);
}

TEST_CASE(coverfield_find_cover_in_cone_rejects_candidate_outside_far_distance) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    // Cover far beyond the threat-to-far distance bound.
    cf.registerCover(CoverSlot{0, Vector3(200, 0, 0), Vector3(-1, 0, 0), 1});

    const auto result = cf.findCoverInCone(
        Vector3(30, 0, 0), Vector3(0, 0, 0), 45.f, Vector3(40, 0, 0), 0);
    CHECK(!result.has_value());
}

TEST_CASE(coverfield_find_cover_in_cone_rejects_candidate_outside_angle) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    // Cover sits along +Y from the threat, well outside a narrow +X-axis cone.
    cf.registerCover(CoverSlot{0, Vector3(0, 20, 0), Vector3(-1, 0, 0), 1});

    const auto result = cf.findCoverInCone(
        Vector3(30, 0, 0), Vector3(0, 0, 0), 20.f, Vector3(40, 0, 0), 0);
    CHECK(!result.has_value());
}

TEST_CASE(coverfield_cone_axis_points_at_furthest_pos_not_near_pos) {
    // The three cone cases above all put near_pos and furthest_pos on the SAME ray from the
    // threat, so none of them can tell which one the axis comes from. The axis is built from
    // `furthest_pos - threat_pos`, rotated by +/- half the angle to form the search box. Here
    // near_pos is 90 degrees away from the axis, and the cover sits on the furthest_pos side:
    // an axis taken from near_pos would reject it outright.
    NavField nf;
    nf.setRooms({NavRoom{-1000, 1000, -1000, 1000, 1}});
    CoverField cf(nf);
    const auto id = cf.registerCover(CoverSlot{0, Vector3(300, 0, 0), Vector3(-1, 0, 0), 1});

    const auto result = cf.findCoverInCone(
        /*near*/ Vector3(0, 500, 0), /*threat*/ Vector3(0, 0, 0), /*angle*/ 60.f,
        /*far*/ Vector3(1000, 0, 0), 0);
    CHECK(result.has_value());
    if (result) CHECK_EQ(result->coverId, id);
}

TEST_CASE(coverfield_cone_angle_is_the_full_angle_not_a_half_angle) {
    // 0x84bdc0: angle * (1/180) * pi, then * 0.5, then cosf. So the argument is the FULL cone
    // angle and the test runs against cos(angle/2). A cover 30 degrees off-axis is inside an
    // 80-degree cone (half 40) and outside a 50-degree one (half 25) -- where reading the argument
    // as a half-angle would have admitted it at 50 as well.
    NavField nf;
    nf.setRooms({NavRoom{-1000, 1000, -1000, 1000, 1}});
    CoverField cf(nf);
    const Vector3 at30(259.8f, 150.f, 0.f);          // 300 units out, 30 degrees off +X
    cf.registerCover(CoverSlot{0, at30, Vector3(-0.866f, -0.5f, 0.f), 1});

    CHECK(cf.findCoverInCone(Vector3(0, 500, 0), Vector3(0, 0, 0), 80.f,
                             Vector3(1000, 0, 0), 0).has_value());
    CHECK(!cf.findCoverInCone(Vector3(0, 500, 0), Vector3(0, 0, 0), 50.f,
                              Vector3(1000, 0, 0), 0).has_value());
}

TEST_CASE(coverfield_cone_requires_the_cover_to_face_the_threat) {
    // 0x84c65f: reject when dot(cover.direction, normalize(threat - cover)) < 0.7. This port had
    // no facing test in the cone path at all, so a cover broadside to the threat qualified.
    NavField nf;
    nf.setRooms({NavRoom{-1000, 1000, -1000, 1000, 1}});
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(300, 0, 0), Vector3(0, 1, 0), 1});   // faces sideways

    CHECK(!cf.findCoverInCone(Vector3(0, 500, 0), Vector3(0, 0, 0), 60.f,
                              Vector3(1000, 0, 0), 0).has_value());
}

TEST_CASE(coverfield_cone_bounds_height_to_250_around_near_pos) {
    // 0x84c18f: the search box's z extent is near_pos.z +/- 250, the constant inlined. The cover
    // below is inside the cone by angle and distance and faces the threat correctly; only the
    // height band excludes it.
    NavField nf;
    nf.setRooms({NavRoom{-1000, 1000, -1000, 1000, 1}});
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(300, 0, 400), Vector3(-0.6f, 0.f, -0.8f), 1});

    CHECK(!cf.findCoverInCone(Vector3(0, 500, 0), Vector3(0, 0, 0), 120.f,
                              Vector3(1000, 0, 0), 0).has_value());
    // The same cover within the band is accepted, so the rejection above is the band and not one
    // of the other filters.
    CoverField near_cf(nf);
    const auto id = near_cf.registerCover(
        CoverSlot{0, Vector3(300, 0, 200), Vector3(-0.83f, 0.f, -0.55f), 1});
    const auto ok = near_cf.findCoverInCone(Vector3(0, 500, 0), Vector3(0, 0, 0), 120.f,
                                            Vector3(1000, 0, 0), 0);
    CHECK(ok.has_value());
    if (ok) CHECK_EQ(ok->coverId, id);
}

TEST_CASE(coverfield_find_cover_in_set_returns_cover_in_requested_segment) {
    NavField nf;
    nf.setRooms({
        NavRoom{-100, 100, -100, 100, 1},
        NavRoom{100, 300, -100, 100, 2},
    });
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});
    const auto idSeg2 = cf.registerCover(CoverSlot{0, Vector3(200, 0, 0), Vector3(1, 0, 0), 2});

    const auto result = cf.findCoverInSet(2);
    CHECK(result.has_value());
    CHECK(result->coverId == idSeg2);
}

TEST_CASE(coverfield_find_cover_in_set_returns_nullopt_for_unknown_segment) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});

    CHECK(!cf.findCoverInSet(99).has_value());
}

TEST_CASE(coverfield_find_cover_skips_cover_with_nearby_reservation_when_no_access_filter_given) {
    // Regression test (Task 7 review, 2026-08-28): CoverQuery.accessFilter defaults to 0
    // whenever the Lua caller omits the optional rsrv_filter key (the common case per Task 1's
    // field table -- rsrv_filter is documented optional). NavField::isPositionUnreserved's own
    // contract is "hasFilter=false means ANY overlapping reservation blocks, regardless of
    // filter" -- passesAccessFilter must still run that check in the no-filter case, not skip it
    // just because accessFilter == 0. An earlier version of this function gated the reservation
    // check on accessFilter != 0, which silently disabled reservation-conflict filtering for
    // every no-filter find_cover/find_cover_in_cone call (the common case) -- exactly the
    // regression this test guards against.
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    // Reservation under an arbitrary filter value, well within the 60-unit reservation radius of
    // the cover position -- the filter value is irrelevant here, since hasFilter=false means "any
    // reservation blocks regardless of filter."
    nf.addPositionReservation(Vector3(15, 0, 0), 5.f, -1.f, -1.f, 7, true);
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});

    // Default CoverQuery: accessFilter == 0 (no rsrv_filter given).
    CoverQuery query{Vector3(0, 0, 0), Vector3(1, 0, 0)};
    CHECK(!cf.findCover(query).has_value());
}

TEST_CASE(coverfield_find_cover_accepts_cover_with_distant_reservation_when_no_access_filter_given) {
    // Control case for the regression above: a reservation far outside the 60-unit reservation
    // radius must NOT block, confirming the fix checks actual proximity rather than "any
    // reservation exists anywhere."
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    nf.addPositionReservation(Vector3(1000, 0, 0), 5.f, -1.f, -1.f, 7, true);
    CoverField cf(nf);
    const auto id = cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});

    CoverQuery query{Vector3(0, 0, 0), Vector3(1, 0, 0)};
    const auto result = cf.findCover(query);
    CHECK(result.has_value());
    CHECK(result->coverId == id);
}

TEST_CASE(coverfield_find_cover_max_distance_rejects_far_candidate) {
    // Fix-round-2 (final review Fix 1): max_distance hard-rejects candidates farther than this
    // from near_pos (query.position), even when they'd otherwise be the only/closest candidate.
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(8000, 0, 0), Vector3(1, 0, 0), 1});

    CoverQuery query{Vector3(0, 0, 0), Vector3(1, 0, 0)};
    query.maxDistance = 1000.f;
    CHECK(!cf.findCover(query).has_value());
}

TEST_CASE(coverfield_find_cover_max_distance_accepts_candidate_within_range) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    const auto id = cf.registerCover(CoverSlot{0, Vector3(500, 0, 0), Vector3(1, 0, 0), 1});

    CoverQuery query{Vector3(0, 0, 0), Vector3(1, 0, 0)};
    query.maxDistance = 1000.f;
    const auto result = cf.findCover(query);
    CHECK(result.has_value());
    CHECK(result->coverId == id);
}

TEST_CASE(coverfield_find_cover_optimal_threat_distance_prefers_mid_distance_over_closest) {
    // Fix-round-2 (final review Fix 1): optimal_threat_dis is the PRIMARY scoring rule when
    // present alongside threat_pos -- candidates are preferred by closeness of their
    // dist-to-threat to this value, not by raw closest-to-near_pos. A candidate right next to the
    // threat (dist ~0) should lose to one sitting near the requested optimal distance, even though
    // the close one is nearer to near_pos.
    NavField nf;
    nf.setRooms({NavRoom{-1000, 1000, -1000, 1000, 1}});
    CoverField cf(nf);
    const auto closeToThreatId = cf.registerCover(CoverSlot{0, Vector3(1, 0, 0), Vector3(1, 0, 0), 1});
    const auto midDistId = cf.registerCover(CoverSlot{0, Vector3(200, 0, 0), Vector3(-1, 0, 0), 1});

    CoverQuery query{Vector3(0, 0, 0), Vector3(1, 0, 0)};
    query.threat = Vector3(0, 0, 0);
    query.optimalThreatDistance = 200.f;
    const auto result = cf.findCover(query);
    CHECK(result.has_value());
    CHECK(result->coverId == midDistId);
    CHECK(result->coverId != closeToThreatId);
}

TEST_CASE(coverfield_find_cover_in_set_skips_cover_with_nearby_reservation) {
    // Fix-round-2 (final review Fix 6): findCoverInSet calls passesAccessFilter(slot, 0), and
    // accessFilter==0 is now the STRICTEST reservation rejection (hasFilter=false: any nearby
    // reservation blocks), not "no reservation rejection" as an earlier doc comment claimed. This
    // test demonstrates that interaction, which previously had no coverage at all.
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    nf.addPositionReservation(Vector3(15, 0, 0), 5.f, -1.f, -1.f, 7, true);
    CoverField cf(nf);
    cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});

    CHECK(!cf.findCoverInSet(1).has_value());
}

TEST_CASE(coverfield_find_cover_in_set_is_deterministic_with_multiple_matches) {
    NavField nf;
    nf.setRooms({NavRoom{-100, 100, -100, 100, 1}});
    CoverField cf(nf);
    const auto firstId = cf.registerCover(CoverSlot{0, Vector3(10, 0, 0), Vector3(1, 0, 0), 1});
    cf.registerCover(CoverSlot{0, Vector3(20, 0, 0), Vector3(1, 0, 0), 1});

    const auto result = cf.findCoverInSet(1);
    CHECK(result.has_value());
    CHECK(result->coverId == firstId);
}
