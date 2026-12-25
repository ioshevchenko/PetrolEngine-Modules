#include "test_main.hpp"
#include "diesel/navigation/NavTrackerState.hpp"

using world::nav::NavTrackerState;

namespace {
constexpr float kGrid = 100.f;
const NavTrackerState::Resolution kStrictRoom7{7, false};
const NavTrackerState::Resolution kStrictRoom9{9, false};
const NavTrackerState::Resolution kSnappedRoom7{7, true};
} // namespace

TEST_CASE(navtracker_keeps_its_stored_room_while_the_position_stays_inside_it) {
    // move() tests the position against the room it ALREADY holds and skips the lookup entirely
    // when it is still inside. Without that
    // hysteresis every call re-resolved, so a unit near a room border flickered between segments.
    NavTrackerState t;
    t.seed({0.f, 0.f, 0.f}, kStrictRoom7, kGrid);
    CHECK(t.room() == 7);
    CHECK(!t.lost());
    CHECK(!t.needsResolve({50.f, 50.f, 0.f}, /*stillInStoredRoom=*/true, kGrid));
}

TEST_CASE(navtracker_resolves_again_once_the_position_leaves_the_stored_room) {
    NavTrackerState t;
    t.seed({0.f, 0.f, 0.f}, kStrictRoom7, kGrid);
    CHECK(t.needsResolve({900.f, 0.f, 0.f}, /*stillInStoredRoom=*/false, kGrid));
    t.applyResolve({900.f, 0.f, 0.f}, kStrictRoom9, kGrid);
    CHECK(t.room() == 9);
    CHECK(!t.lost());
}

TEST_CASE(navtracker_latches_lost_when_a_resolve_had_to_snap) {
    // lost() is native's `tracker+76 != 0` — the snap box move() allocates when the strict test
    // finds no room. The room is still stored (native assigns the lookup result either way), but
    // consumers can now tell a snapped answer from a real one.
    NavTrackerState t;
    t.seed({0.f, 0.f, 0.f}, kStrictRoom7, kGrid);
    t.applyResolve({10000.f, 0.f, 0.f}, kSnappedRoom7, kGrid);
    CHECK(t.lost());
    CHECK(t.room() == 7);
}

TEST_CASE(navtracker_while_lost_re_resolves_only_when_the_grid_cell_changes) {
    // The lost branch compares ceil(pos / grid_size) per axis and does nothing until it moves.
    NavTrackerState t;
    t.seed({0.f, 0.f, 0.f}, kSnappedRoom7, kGrid);
    CHECK(t.lost());
    // Same cell: stillInStoredRoom is irrelevant in this branch, no lookup.
    CHECK(!t.needsResolve({-10.f, -10.f, 0.f}, /*stillInStoredRoom=*/false, kGrid));
    // A different cell re-resolves.
    CHECK(t.needsResolve({250.f, 0.f, 0.f}, /*stillInStoredRoom=*/false, kGrid));
}

TEST_CASE(navtracker_clears_lost_when_a_later_resolve_succeeds_strictly) {
    NavTrackerState t;
    t.seed({0.f, 0.f, 0.f}, kSnappedRoom7, kGrid);
    CHECK(t.lost());
    t.applyResolve({250.f, 0.f, 0.f}, kStrictRoom9, kGrid);
    CHECK(!t.lost());
    CHECK(t.room() == 9);
}

TEST_CASE(navtracker_position_follows_every_move_even_without_a_resolve) {
    NavTrackerState t;
    t.seed({0.f, 0.f, 0.f}, kStrictRoom7, kGrid);
    t.setPosition({12.f, 34.f, 56.f});
    CHECK(t.position().x == 12.f);
    CHECK(t.position().y == 34.f);
    CHECK(t.position().z == 56.f);
    CHECK(t.room() == 7);
}
