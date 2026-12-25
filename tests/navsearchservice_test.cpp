// NavSearchService: search-id-based submit/cancel/update/clear lifecycle wrapping
// NavField::findDetailedPath, backing the detailed_search / abort_detailed_search binding.
// Completion is SYNCHRONOUS, before the call returns, exactly when start/end resolve to the
// same room (NavField::isSameRoom); every other request is queued and only resolved inside
// update(), in FIFO order, so cancel() always has a real pending request to intercept for the
// non-trivial case.
#include "test_main.hpp"
#include "diesel/navigation/NavSearchService.hpp"

using world::navigation::NavField;
using world::navigation::NavRoom;
using world::navigation::NavDoor;
using world::navigation::NavPathQuery;
using world::navigation::NavSearchService;
using world::navigation::NavSearchId;
using core::math::Vector3;

namespace {
    // Two rooms connected by an explicit door at x=0 (same fixture shape as
    // navfield_detailed_path_crosses_an_explicit_door_and_returns_its_midpoint).
    NavField twoConnectedRooms() {
        NavField nf;
        nf.setRooms({
            NavRoom{-100, 0, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
            NavRoom{0, 100, -100, 100, 1, 0.f, 0.f, 0.f, 0.f},
        });
        nf.setDoors({ NavDoor{1, 2, Vector3(0.f, -20.f, 0.f), Vector3(0.f, 20.f, 0.f)} });
        return nf;
    }

    // Two rooms with NO door between them -- findDetailedPath returns std::nullopt.
    NavField twoDisconnectedRooms() {
        NavField nf;
        nf.setRooms({
            NavRoom{-100, 0, -100, 100, 1},
            NavRoom{0, 100, -100, 100, 1},
        });
        return nf;
    }

    // A single room: any from/to pair inside it resolves to the SAME room id, taking
    // findDetailedPath's own same-room fast path -- and, per Task 2 evidence, submit()'s
    // synchronous branch.
    NavField oneRoom() {
        NavField nf;
        nf.setRooms({ NavRoom{-100, 100, -100, 100, 1} });
        return nf;
    }
}

TEST_CASE(navsearchservice_update_completes_a_successful_search) {
    NavField nf = twoConnectedRooms();
    NavSearchService svc(nf);

    int callCount = 0;
    NavSearchId gotId = 0;
    std::optional<std::vector<world::navigation::NavPathPoint>> gotResult;
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId id, const std::optional<std::vector<world::navigation::NavPathPoint>>& result) {
            ++callCount;
            gotId = id;
            gotResult = result;
        }));

    // Start (-50,0,0) and end (50,0,0) resolve to DIFFERENT rooms here (door-connected, not the
    // same room), so this is the genuinely-queued case -- nothing fires before update().
    CHECK_EQ(callCount, 0);

    svc.update();

    CHECK_EQ(callCount, 1);
    CHECK_EQ(gotId, NavSearchId(1));
    CHECK(gotResult.has_value());
    if (gotResult) CHECK_EQ(gotResult->size(), size_t(2));
}

TEST_CASE(navsearchservice_update_reports_a_failed_route_as_nullopt) {
    NavField nf = twoDisconnectedRooms();
    NavSearchService svc(nf);

    int callCount = 0;
    std::optional<std::vector<world::navigation::NavPathPoint>> gotResult = std::vector<world::navigation::NavPathPoint>{ {Vector3(1,2,3)} };
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>& result) {
            ++callCount;
            gotResult = result;
        }));

    svc.update();

    CHECK_EQ(callCount, 1);
    CHECK(!gotResult.has_value());
}

TEST_CASE(navsearchservice_cancel_removes_a_pending_search_without_invoking_its_callback) {
    NavField nf = twoConnectedRooms();
    NavSearchService svc(nf);

    int callCount = 0;
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>&) { ++callCount; }));

    CHECK(svc.cancel(1));
    svc.update();

    CHECK_EQ(callCount, 0);
}

TEST_CASE(navsearchservice_cancel_of_unknown_id_is_a_no_op) {
    NavField nf = twoConnectedRooms();
    NavSearchService svc(nf);
    CHECK(!svc.cancel(999));
}

TEST_CASE(navsearchservice_submit_rejects_a_duplicate_active_id) {
    NavField nf = twoConnectedRooms();
    NavSearchService svc(nf);

    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>&) {}));
    // Same id, still pending (update() hasn't run) -- must be rejected, not silently overwritten.
    CHECK(!svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>&) {}));

    svc.update();

    // Once drained, the id is free again.
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>&) {}));
}

TEST_CASE(navsearchservice_update_completes_pending_searches_in_fifo_order) {
    NavField nf = twoConnectedRooms();
    NavSearchService svc(nf);

    std::vector<NavSearchId> completionOrder;
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId id, const std::optional<std::vector<world::navigation::NavPathPoint>>&) { completionOrder.push_back(id); }));
    CHECK(svc.submit(2, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId id, const std::optional<std::vector<world::navigation::NavPathPoint>>&) { completionOrder.push_back(id); }));
    CHECK(svc.submit(3, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId id, const std::optional<std::vector<world::navigation::NavPathPoint>>&) { completionOrder.push_back(id); }));

    svc.update();

    CHECK_EQ(completionOrder.size(), size_t(3));
    if (completionOrder.size() == 3) {
        CHECK_EQ(completionOrder[0], NavSearchId(1));
        CHECK_EQ(completionOrder[1], NavSearchId(2));
        CHECK_EQ(completionOrder[2], NavSearchId(3));
    }
}

TEST_CASE(navsearchservice_clear_drops_pending_callbacks_without_invoking_them) {
    NavField nf = twoConnectedRooms();
    NavSearchService svc(nf);

    int callCount = 0;
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>&) { ++callCount; }));
    CHECK(svc.submit(2, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>&) { ++callCount; }));

    svc.clear();
    svc.update();

    CHECK_EQ(callCount, 0);

    // clear() also frees active ids -- a fresh submit with a previously-pending id must succeed.
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>&) { ++callCount; }));
}

TEST_CASE(navsearchservice_fail_all_pending_invokes_every_callback_with_nullopt) {
    // Fix-round-2 (final review Fix 5): contrast with clear() above. failAllPending() exists for
    // LIVE-state resets (clear_all()'s Lua binding) where a pending search's caller (e.g. CopBrain)
    // is still running and would otherwise wait forever for a pathing_results callback that never
    // arrives -- unlike clear(), which stays silent for the Lua-state-teardown case
    // (clearWorldStubs()) where no callback could safely be invoked into a dead state.
    NavField nf = twoConnectedRooms();
    NavSearchService svc(nf);

    int callCount = 0;
    bool sawNullopt = false;
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>& result) {
            ++callCount;
            sawNullopt = !result.has_value();
        }));
    CHECK(svc.submit(2, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>& result) {
            ++callCount;
            sawNullopt = sawNullopt && !result.has_value();
        }));

    svc.failAllPending();

    CHECK_EQ(callCount, 2);  // unlike clear(), BOTH pending callbacks WERE invoked
    CHECK(sawNullopt);       // with std::nullopt -- this codebase's standard failure representation

    svc.update();
    CHECK_EQ(callCount, 2);  // and state was fully cleared -- update() finds nothing left to drain

    // failAllPending() also frees active ids, same as clear() -- a fresh submit succeeds.
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>&) { ++callCount; }));
}

// --- Same-room synchronous completion ---------------------------------------------------------

TEST_CASE(navsearchservice_submit_completes_a_same_room_search_synchronously) {
    NavField nf = oneRoom();
    NavSearchService svc(nf);

    int callCount = 0;
    NavSearchId gotId = 0;
    std::optional<std::vector<world::navigation::NavPathPoint>> gotResult;
    bool firedDuringSubmit = false;

    const bool accepted = svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId id, const std::optional<std::vector<world::navigation::NavPathPoint>>& result) {
            ++callCount;
            gotId = id;
            gotResult = result;
            firedDuringSubmit = true;
        });

    // The callback must already have fired, synchronously, before submit() returned -- no
    // update() call anywhere yet.
    CHECK(accepted);
    CHECK(firedDuringSubmit);
    CHECK_EQ(callCount, 1);
    CHECK_EQ(gotId, NavSearchId(1));
    CHECK(gotResult.has_value());

    // Nothing left pending: a subsequent update() must not re-invoke it.
    svc.update();
    CHECK_EQ(callCount, 1);

    // The id was never tracked as active (it resolved fully inside submit()) -- an immediate
    // resubmission under the same id must succeed, not be rejected as a duplicate.
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>&) {}));
}

// --- Topology-version invalidation (Task 5) ------------------------------------------------------

// Control case FIRST (per the plan's methodology note): the exact same submit()-then-update()
// sequence used by the invalidation test below, but with NO topology change in between, must
// still succeed. This rules out the invalidation test passing for the wrong reason (e.g. the
// route becoming genuinely unreachable for geometric reasons rather than because of the version
// check) before that test is trusted as evidence the version-check mechanism itself works.
TEST_CASE(navsearchservice_update_succeeds_when_topology_is_unchanged_since_submit) {
    NavField nf;
    nf.setRooms({ NavRoom{0, 100, 0, 100, 1, 0,0,0,0, 1}, NavRoom{100, 200, 0, 100, 1, 0,0,0,0, 2} });
    nf.setDoors({ NavDoor{1, 2, Vector3(100, 40, 0), Vector3(100, 60, 0)} });
    NavSearchService svc(nf);

    std::optional<std::vector<world::navigation::NavPathPoint>> gotResult;
    bool gotCallback = false;
    CHECK(svc.submit(1, NavPathQuery{Vector3(10, 10, 0), Vector3(150, 50, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>& r) {
            gotCallback = true;
            gotResult = r;
        }));

    // No topology change here -- same field, same version.
    svc.update();

    CHECK(gotCallback);
    CHECK(gotResult.has_value());
}

// NOTE ON METHODOLOGY: an earlier version of this test removed the door entirely between
// submit() and update() (nf.setDoors({})). That made the test pass even BEFORE the version
// check was implemented -- for the wrong reason: removing the door also genuinely disconnects
// the route, so findDetailedPath() itself returns std::nullopt regardless of any version check.
// To actually exercise the version-check mechanism (not just "topology changed enough to break
// the route"), this test instead re-applies the EXACT SAME door data. Per NavField::setDoors'
// doc comment, setDoors "[b]umps topologyVersion() unconditionally" even when data-identical to
// the previous call -- so the route is still geometrically intact (the control case above proves
// an identical, unchanged field succeeds), yet the version has moved. Only a real version-mismatch
// check can turn this into a failure.
// A graph change that leaves ROOM IDENTITIES intact must NOT fail the search -- it must be
// recomputed against current topology. The previous rule failed every in-flight search on ANY
// topology bump, so a door opening, a segment being blocked, or an obstacle appearing anywhere
// on the map answered "no route" to every AI mid-search, which the shipped Lua reads as
// unreachable. Native has no version counter at all; it computes against live state.
TEST_CASE(navsearchservice_update_recomputes_after_a_non_room_topology_change) {
    NavField nf;
    nf.setRooms({ NavRoom{0, 100, 0, 100, 1, 0,0,0,0, 1}, NavRoom{100, 200, 0, 100, 1, 0,0,0,0, 2} });
    NavDoor door{1, 2, Vector3(100, 40, 0), Vector3(100, 60, 0)};
    nf.setDoors({ door });
    NavSearchService svc(nf);
    std::optional<std::vector<world::navigation::NavPathPoint>> gotResult;
    bool gotCallback = false;
    CHECK(svc.submit(1, NavPathQuery{Vector3(10, 10, 0), Vector3(150, 50, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>& r) {
            gotCallback = true;
            gotResult = r;
        }));
    // Re-apply the IDENTICAL door data: bumps topologyVersion() but the route is geometrically
    // intact and room ids are untouched, so the search must still resolve to a path.
    nf.setDoors({ door });
    svc.update();
    CHECK(gotCallback);
    CHECK(gotResult.has_value());
}

// The case that DOES have to fail: a queued search captured its endpoints' ROOM IDS at submit
// time (NavPathQuery::fromRoom/toRoom, taken straight from the caller's trackers). setRooms
// replaces the room set and may reassign those ids, so the captured ones can silently name
// different rooms. That, not "the graph moved", is what makes a queued search unsafe to finish.
TEST_CASE(navsearchservice_update_fails_a_search_after_the_room_set_is_replaced) {
    NavField nf;
    nf.setRooms({ NavRoom{0, 100, 0, 100, 1, 0,0,0,0, 1}, NavRoom{100, 200, 0, 100, 1, 0,0,0,0, 2} });
    NavDoor door{1, 2, Vector3(100, 40, 0), Vector3(100, 60, 0)};
    nf.setDoors({ door });
    NavSearchService svc(nf);
    bool sawFailure = false;
    bool gotCallback = false;
    CHECK(svc.submit(1, NavPathQuery{Vector3(10, 10, 0), Vector3(150, 50, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>& r) {
            gotCallback = true;
            sawFailure = !r.has_value();
        }));
    // Same geometry, but the room set is REPLACED -- room identities are no longer guaranteed.
    nf.setRooms({ NavRoom{0, 100, 0, 100, 1, 0,0,0,0, 1}, NavRoom{100, 200, 0, 100, 1, 0,0,0,0, 2} });
    nf.setDoors({ door });
    svc.update();
    CHECK(gotCallback);
    CHECK(sawFailure);
}

// clear() wipes the room set outright, so it must invalidate a queued search the same way.
TEST_CASE(navsearchservice_update_fails_a_search_after_the_field_is_cleared) {
    NavField nf;
    nf.setRooms({ NavRoom{0, 100, 0, 100, 1, 0,0,0,0, 1}, NavRoom{100, 200, 0, 100, 1, 0,0,0,0, 2} });
    nf.setDoors({ NavDoor{1, 2, Vector3(100, 40, 0), Vector3(100, 60, 0)} });
    NavSearchService svc(nf);
    bool sawFailure = false;
    bool gotCallback = false;
    CHECK(svc.submit(1, NavPathQuery{Vector3(10, 10, 0), Vector3(150, 50, 0)},
        [&](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>& r) {
            gotCallback = true;
            sawFailure = !r.has_value();
        }));
    nf.clear();
    svc.update();
    CHECK(gotCallback);
    CHECK(sawFailure);
}

// --- Reentrant cancel: cancelling a later same-batch id from within a callback ------------------

TEST_CASE(navsearchservice_cancel_from_within_a_callback_skips_a_later_same_batch_search) {
    NavField nf = twoConnectedRooms();
    NavSearchService svc(nf);

    std::vector<NavSearchId> completed;

    // id 1's callback reaches into the service and cancels id 3, which is still sitting later in
    // the same update() batch (both were queued before this update() call started).
    CHECK(svc.submit(1, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId id, const std::optional<std::vector<world::navigation::NavPathPoint>>&) {
            completed.push_back(id);
            CHECK(svc.cancel(3));
        }));
    CHECK(svc.submit(2, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId id, const std::optional<std::vector<world::navigation::NavPathPoint>>&) { completed.push_back(id); }));
    CHECK(svc.submit(3, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [&](NavSearchId id, const std::optional<std::vector<world::navigation::NavPathPoint>>&) { completed.push_back(id); }));

    svc.update();

    // id 3's callback must never fire, even though it was already part of this update()'s batch
    // when cancel(3) ran.
    CHECK_EQ(completed.size(), size_t(2));
    if (completed.size() == 2) {
        CHECK_EQ(completed[0], NavSearchId(1));
        CHECK_EQ(completed[1], NavSearchId(2));
    }

    // The id is free again immediately (cancel() during update() still fully releases it).
    CHECK(svc.submit(3, NavPathQuery{Vector3(-50, 0, 0), Vector3(50, 0, 0)},
        [](NavSearchId, const std::optional<std::vector<world::navigation::NavPathPoint>>&) {}));
}
