// PD2 timer hierarchy and pause semantics:
//   - Application pause pauses only the pausable chain (pausable -> game -> custom timers)
//     and game_animation; main/wall/wall_running keep ticking.
//   - TimerManager:pausable()/game_animation() report paused while Application pause is active.
//   - make_timer(name, parent) attaches the new timer to the parent chain (pausable by default
//     for the player/camera timers), so it freezes with the parent.
#include "test_main.hpp"
#include "diesel/runtime/DieselTimers.hpp"
#include "core/Timer/TimerManager.hpp"

#include <cmath>
#include <limits>

namespace {
    bool near(float value, float expected) {
        return std::fabs(value - expected) < 1e-4f;
    }

    void resetTimers(core::TimerManager& manager) {
        auto& main = diesel::timers::mainTimer(manager);
        auto& pausable = diesel::timers::pausable(manager);
        auto& game = diesel::timers::game(manager);
        auto& animation = diesel::timers::gameAnimation(manager);
        auto& physics = diesel::timers::physics(manager);

        diesel::timers::setPaused(manager, false);
        pausable.play();
        animation.play();
        game.set_multiplier(1.0f);
        animation.set_multiplier(1.0f);
        physics.set_multiplier(1.0f);

        diesel::timers::wall(manager).reset();
        diesel::timers::wallRunning(manager).reset();
        main.reset();
        animation.reset();
        physics.reset();
    }
}

TEST_CASE(diesel_timers_pause_freezes_game_chain_but_main_and_wall_keep_running) {
    auto& manager = *core::TimerManager::instance();
    diesel::timers::registerNamedTimers(manager);
    resetTimers(manager);

    diesel::timers::update(manager, 0.1f, false);
    CHECK(near(static_cast<float>(diesel::timers::wall(manager).time()), 0.1f));
    CHECK(near(static_cast<float>(diesel::timers::wallRunning(manager).time()), 0.1f));
    CHECK(near(static_cast<float>(diesel::timers::mainTimer(manager).time()), 0.1f));
    CHECK(near(static_cast<float>(diesel::timers::game(manager).time()), 0.1f));
    CHECK(near(static_cast<float>(diesel::timers::gameAnimation(manager).time()), 0.1f));
    CHECK(!diesel::timers::pausable(manager).is_paused());
    CHECK(!diesel::timers::gameAnimation(manager).is_paused());

    // Single-player pause / multiplayer drop-in pause: Application:set_pause(true).
    diesel::timers::update(manager, 0.1f, true);
    CHECK(diesel::timers::pausable(manager).is_paused());
    CHECK(diesel::timers::gameAnimation(manager).is_paused());
    CHECK(near(static_cast<float>(diesel::timers::pausable(manager).delta_time()), 0.0f));
    CHECK(near(static_cast<float>(diesel::timers::game(manager).delta_time()), 0.0f));
    CHECK(near(static_cast<float>(diesel::timers::gameAnimation(manager).delta_time()), 0.0f));
    // Main/Application clock continues while paused.
    CHECK(near(static_cast<float>(diesel::timers::mainTimer(manager).time()), 0.2f));
    CHECK(near(static_cast<float>(diesel::timers::game(manager).time()), 0.1f));
    CHECK(near(static_cast<float>(diesel::timers::gameAnimation(manager).time()), 0.1f));
    CHECK(near(static_cast<float>(diesel::timers::wall(manager).time()), 0.2f));
    CHECK(near(static_cast<float>(diesel::timers::wallRunning(manager).time()), 0.2f));

    // Unpause resumes the game clock from where it stopped (no jump over the pause).
    diesel::timers::update(manager, 0.1f, false);
    CHECK(!diesel::timers::pausable(manager).is_paused());
    CHECK(!diesel::timers::gameAnimation(manager).is_paused());
    CHECK(near(static_cast<float>(diesel::timers::game(manager).time()), 0.2f));
    CHECK(near(static_cast<float>(diesel::timers::gameAnimation(manager).time()), 0.2f));
    CHECK(near(static_cast<float>(diesel::timers::mainTimer(manager).time()), 0.3f));
}

TEST_CASE(diesel_timers_make_timer_attaches_to_parent_and_inherits_pause_and_multiplier) {
    auto& manager = *core::TimerManager::instance();
    diesel::timers::registerNamedTimers(manager);
    resetTimers(manager);

    auto* player = diesel::timers::makeTimer(manager, "test_player_timer",
                                             &diesel::timers::pausable(manager));
    CHECK(player != nullptr);
    CHECK(diesel::timers::find(manager, "test_player_timer") == player);
    CHECK(diesel::timers::find(manager, "game") == &diesel::timers::game(manager));
    CHECK(diesel::timers::find(manager, "missing_timer") == nullptr);

    player->reset();
    player->set_multiplier(1.0f);
    diesel::timers::update(manager, 0.1f, false);
    CHECK(near(static_cast<float>(player->time()), 0.1f));

    diesel::timers::update(manager, 0.1f, true);
    CHECK(near(static_cast<float>(player->time()), 0.1f));
    CHECK(near(static_cast<float>(player->delta_time()), 0.0f));

    diesel::timers::update(manager, 0.1f, false);
    CHECK(near(static_cast<float>(player->time()), 0.2f));

    player->set_multiplier(0.5f);
    diesel::timers::update(manager, 0.1f, false);
    CHECK(near(static_cast<float>(player->time()), 0.25f));
    player->set_multiplier(1.0f);
}

TEST_CASE(diesel_timers_jump_advances_wall_running_and_main_only) {
    auto& manager = *core::TimerManager::instance();
    diesel::timers::registerNamedTimers(manager);
    resetTimers(manager);

    diesel::timers::jump(manager, 1.0f / 3600.0f); // one second + the 1/30 s original step
    const float expected = 1.0f + 0.033333335f;
    CHECK(near(static_cast<float>(diesel::timers::wall(manager).time()), expected));
    CHECK(near(static_cast<float>(diesel::timers::wallRunning(manager).time()), expected));
    CHECK(near(static_cast<float>(diesel::timers::mainTimer(manager).time()), expected));
    // game is a child of pausable which is a child of main and therefore followed the jump.
    CHECK(near(static_cast<float>(diesel::timers::game(manager).time()), expected));
}
