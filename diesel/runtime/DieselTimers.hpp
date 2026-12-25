#pragma once

#include <string>

namespace core {
    class TimerManager;
    class Timer;
    class ChildTimer;
}

namespace diesel::timers {
    // Installs the PD2 named-timer set ("wall", "wall_running", "game", "pausable", "main",
    // "game_animation", "physics") with the original parent/child relationships. Idempotent.
    //
    // Timer hierarchy:
    //   main (unpausable frame clock)
    //     └─ pausable (paused by Application:set_pause)
    //          ├─ game (mission/game clock)
    //          └─ custom timers created via make_timer(name, pausable)
    //   game_animation (paused by Application:set_pause)
    //   wall, wall_running, physics (independent clocks)
    void registerNamedTimers(core::TimerManager& manager);

    core::Timer& wall(core::TimerManager& manager);
    core::Timer& wallRunning(core::TimerManager& manager);
    core::ChildTimer& game(core::TimerManager& manager);
    core::ChildTimer& pausable(core::TimerManager& manager);
    core::ChildTimer& mainTimer(core::TimerManager& manager);
    core::ChildTimer& gameAnimation(core::TimerManager& manager);
    core::ChildTimer& physics(core::TimerManager& manager);

    // Advances the timer hierarchy for one frame. wall/wall_running always tick with raw dt;
    // main ticks with raw dt and drives pausable/game/custom timers; Application pause stops
    // pausable and game_animation exactly like the original pause sync.
    void update(core::TimerManager& manager, float dt, bool paused);

    // Mirrors Application:set_pause() -> original pause sync: on a state change it pauses/plays
    // the pausable and game_animation child timers. Idempotent.
    void setPaused(core::TimerManager& manager, bool paused);

    // TimerManager:timer(name) lookup (built-ins + custom timers).
    core::Timer* find(core::TimerManager& manager, const std::string& name);

    // TimerManager:make_timer(name, parent): creates a child timer attached to parent.
    core::ChildTimer* makeTimer(core::TimerManager& manager, const std::string& name, core::Timer* parent);

    // TimerManager:jump(hours): advances wall, wall_running and main by hours * 3600 seconds,
    // then by the original extra 1/30 s step.
    void jump(core::TimerManager& manager, float hours);

    // TimerManager:ramp_multiplier(timer, speed, duration, driver_timer): ramps the timer's
    // multiplier to speed over duration seconds measured with the driver timer's delta.
    void rampMultiplier(core::TimerManager& manager, core::Timer* timer, float speed, float duration,
                        core::Timer* driver);
}
