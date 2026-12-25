#include "DieselTimers.hpp"

#include "core/Timer/ChildTimer.hpp"
#include "core/Timer/Timer.hpp"
#include "core/Timer/TimerManager.hpp"

#include <limits>
#include <memory>
#include <unordered_map>
#include <utility>

namespace {
    struct RampState {
        float target = 1.0f;
        float remaining = 0.0f;
        core::Timer* driver = nullptr;
    };

    struct Timers {
        core::Timer wallTimer;
        core::Timer wallRunningTimer;
        core::ChildTimer mainTimer;
        core::ChildTimer pausableTimer;
        core::ChildTimer gameTimer;
        core::ChildTimer gameAnimationTimer;
        core::ChildTimer physicsTimer;
        std::unordered_map<std::string, std::unique_ptr<core::ChildTimer>> customTimers;
        std::unordered_map<core::Timer*, RampState> ramps;
        bool appPaused = false;

        Timers() {
            for (auto* child : {&mainTimer, &pausableTimer, &gameTimer,
                                &gameAnimationTimer, &physicsTimer}) {
                // Original ChildTimer defaults: max_step = FLT_MAX, min_step = 0, multiplier = 1.
                child->set_max_step(std::numeric_limits<float>::max());
            }
            mainTimer.add_child(&pausableTimer);
            pausableTimer.add_child(&gameTimer);
        }
    };

    Timers& timersFor(core::TimerManager& manager) {
        static std::unordered_map<core::TimerManager*, std::unique_ptr<Timers>> all;
        auto& entry = all[&manager];
        if (!entry) entry = std::make_unique<Timers>();
        return *entry;
    }

    void applyRamps(Timers& timers) {
        for (auto& [timer, ramp] : timers.ramps) {
            if (ramp.remaining <= 0.0f) continue;
            auto* child = dynamic_cast<core::ChildTimer*>(timer);
            if (!child) continue;

            const float driverDelta = ramp.driver ? ramp.driver->delta_time() : 0.0f;
            const float current = child->multiplier();
            const float target = ramp.target;
            float remaining = ramp.remaining;
            float result = target;

            if (driverDelta <= remaining) {
                const float fraction = remaining > 0.0f ? driverDelta / remaining : 1.0f;
                result = current + fraction * (target - current);
                remaining -= driverDelta;
            } else {
                remaining = 0.0f;
            }

            if (timer == &timers.gameTimer && result < 0.03f) {
                if (target > 0.029999999f) {
                    result = 0.029999999f;
                } else {
                    remaining = 0.0f;
                    result = target;
                }
            }

            if (remaining < 0.0f) remaining = 0.0f;
            ramp.remaining = remaining;
            child->set_multiplier(result);
        }
    }
}

namespace diesel::timers {
    void registerNamedTimers(core::TimerManager& manager) {
        (void)timersFor(manager);
    }

    core::Timer& wall(core::TimerManager& manager) {
        return timersFor(manager).wallTimer;
    }

    core::Timer& wallRunning(core::TimerManager& manager) {
        return timersFor(manager).wallRunningTimer;
    }

    core::ChildTimer& game(core::TimerManager& manager) {
        return timersFor(manager).gameTimer;
    }

    core::ChildTimer& pausable(core::TimerManager& manager) {
        return timersFor(manager).pausableTimer;
    }

    core::ChildTimer& mainTimer(core::TimerManager& manager) {
        return timersFor(manager).mainTimer;
    }

    core::ChildTimer& gameAnimation(core::TimerManager& manager) {
        return timersFor(manager).gameAnimationTimer;
    }

    core::ChildTimer& physics(core::TimerManager& manager) {
        return timersFor(manager).physicsTimer;
    }

    void setPaused(core::TimerManager& manager, bool paused) {
        Timers& timers = timersFor(manager);
        if (timers.appPaused == paused) return;
        timers.appPaused = paused;
        if (paused) {
            timers.pausableTimer.pause();
            timers.gameAnimationTimer.pause();
        } else {
            timers.pausableTimer.play();
            timers.gameAnimationTimer.play();
        }
    }

    void update(core::TimerManager& manager, float dt, bool paused) {
        Timers& timers = timersFor(manager);
        setPaused(manager, paused);

        // Wall clocks always consume the raw frame delta.
        timers.wallTimer.update(dt);
        timers.wallRunningTimer.update(dt);

        // Ramp multipliers are evaluated after the wall clocks (matching TimerManager::update
        // calling the ramp processing step from the wall-clock update path).
        applyRamps(timers);

        // The main chain ticks every frame. pausable is paused by Application pause and
        // zeroes its own delta and propagates zero to game and custom child timers.
        timers.mainTimer.update(dt);

        // game_animation has its own pause flag toggled by Application pause.
        timers.gameAnimationTimer.update(dt);

        // The physics clock is a base timer; it is simulation-gated while paused.
        timers.physicsTimer.update(paused ? 0.0f : dt);
    }

    core::Timer* find(core::TimerManager& manager, const std::string& name) {
        if (name == "wall") return &wall(manager);
        if (name == "wall_running") return &wallRunning(manager);
        if (name == "game") return &game(manager);
        if (name == "pausable") return &pausable(manager);
        if (name == "main") return &mainTimer(manager);
        if (name == "game_animation") return &gameAnimation(manager);
        if (name == "physics") return &physics(manager);

        Timers& timers = timersFor(manager);
        const auto it = timers.customTimers.find(name);
        return it != timers.customTimers.end() ? it->second.get() : nullptr;
    }

    core::ChildTimer* makeTimer(core::TimerManager& manager, const std::string& name,
                                core::Timer* parent) {
        if (name.empty()) return nullptr;
        Timers& timers = timersFor(manager);
        if (const auto it = timers.customTimers.find(name); it != timers.customTimers.end())
            return it->second.get();

        auto timer = std::make_unique<core::ChildTimer>();
        timer->set_max_step(std::numeric_limits<float>::max());
        auto* ptr = timer.get();
        // PD2 always passes TimerManager:pausable() as the parent. If no parent is supplied,
        // keep the timer driven by the pausable chain rather than leaving it dangling.
        core::Timer* attachTo = parent ? parent : static_cast<core::Timer*>(&timers.pausableTimer);
        attachTo->add_child(ptr);
        timers.customTimers.emplace(name, std::move(timer));
        return ptr;
    }

    void jump(core::TimerManager& manager, float hours) {
        Timers& timers = timersFor(manager);
        const float seconds = hours * 3600.0f;
        timers.wallTimer.update(seconds);
        timers.wallRunningTimer.update(seconds);
        timers.mainTimer.update(seconds);

        const float extra = 0.033333335f;
        timers.wallTimer.update(extra);
        timers.wallRunningTimer.update(extra);
        timers.mainTimer.update(extra);
    }

    void rampMultiplier(core::TimerManager& manager, core::Timer* timer, float speed,
                        float duration, core::Timer* driver) {
        if (!timer) return;
        auto* child = dynamic_cast<core::ChildTimer*>(timer);
        if (!child) return;
        if (duration <= 0.0f) {
            child->set_multiplier(speed);
            timersFor(manager).ramps.erase(timer);
            return;
        }
        timersFor(manager).ramps[timer] = RampState{speed, duration, driver};
    }
}
