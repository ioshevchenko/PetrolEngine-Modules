#include <string>
#include "TimerManagerBinding.hpp"

#include "core/Timer/TimerManager.hpp"
#include "core/Idstring.hpp"
#include "diesel/runtime/DieselTimers.hpp"

namespace scripting::bindings {

    // Timer names arrive as an Idstring at least as often as a string: PlayerManager:init does
    //     local ids_player = Idstring("player")
    //     self._player_timer = TimerManager:timer(ids_player)
    //                          or TimerManager:make_timer(ids_player, TimerManager:pausable())
    // Binding these to std::string outright left both calls unable to convert their argument.
    static std::string timerName(const sol::object& o) {
        if (o.is<std::string>()) return o.as<std::string>();
        if (o.is<core::Idstring>()) return o.as<core::Idstring>().tostring();
        return {};
    }

    static core::Timer* timerObject(const sol::object& o) {
        if (o.get_type() != sol::type::userdata) return nullptr;
        if (o.is<core::ChildTimer*>()) return o.as<core::ChildTimer*>();
        if (o.is<core::Timer*>()) return o.as<core::Timer*>();
        return nullptr;
    }

    void registerTimerManager(sol::state_view &lua) {
        auto& timerManager = *core::TimerManager::instance();
        diesel::timers::registerNamedTimers(timerManager);

        // Timer (base class)
        // PD2 registers time/delta_time as callable methods (Timer:time(), Timer:delta_time())
        lua.new_usertype<core::Timer>(
            "Timer",
            sol::no_constructor,
            // key(): Lua uses timers as TABLE KEYS (TimeSpeedManager:play_effect builds
            // affect_timers[timer:key()] = timer). Any stable per-instance identity works; the
            // pointer value is exactly that.
            "key", [](const core::Timer& t) { return std::to_string(reinterpret_cast<uintptr_t>(&t)); },
            "time", &core::Timer::time,
            "delta_time", &core::Timer::delta_time,
            // Lua reaches timers through several paths (TimerManager:timer(name), tables in tweak
            // data) and some of them hand back the BASE type, where these methods do not exist —
            // TimeSpeedManager then threw mid-update on every slow-motion effect. Downcast when the
            // object really is a ChildTimer, ignore the call when it is not.
            "set_multiplier", [](core::Timer& t, float m) {
                if (auto* c = dynamic_cast<core::ChildTimer*>(&t)) c->set_multiplier(m);
            },
            "multiplier", [](core::Timer& t) -> float {
                const auto* c = dynamic_cast<const core::ChildTimer*>(&t);
                return c ? c->multiplier() : 1.f;
            },
            "pause", [](core::Timer& t) {
                if (auto* c = dynamic_cast<core::ChildTimer*>(&t)) c->pause();
            },
            "play", [](core::Timer& t) {
                if (auto* c = dynamic_cast<core::ChildTimer*>(&t)) c->play();
            },
            "is_paused", [](core::Timer& t) -> bool {
                const auto* c = dynamic_cast<const core::ChildTimer*>(&t);
                return c && c->is_paused();
            },
            "reset", &core::Timer::reset,
            "type_name", sol::var("Timer")
        );

        // ChildTimer (extends Timer)
        lua.new_usertype<core::ChildTimer>(
            "ChildTimer",
            sol::no_constructor,
            sol::base_classes, sol::bases<core::Timer>(),
            // key(): Lua uses timers as TABLE KEYS (TimeSpeedManager:play_effect builds
            // affect_timers[timer:key()] = timer). Any stable per-instance identity works; the
            // pointer value is exactly that.
            "key", [](const core::ChildTimer& t) { return std::to_string(reinterpret_cast<uintptr_t>(&t)); },
            "time", &core::ChildTimer::time,
            "delta_time", &core::ChildTimer::delta_time,
            "reset", &core::ChildTimer::reset,
            "multiplier", &core::ChildTimer::multiplier,
            "is_paused", &core::ChildTimer::is_paused,
            "max_step", &core::ChildTimer::max_step,
            "min_step", &core::ChildTimer::min_step,
            "set_multiplier", &core::ChildTimer::set_multiplier,
            "set_max_step", &core::ChildTimer::set_max_step,
            "set_min_step", &core::ChildTimer::set_min_step,
            "pause", &core::ChildTimer::pause,
            "play", &core::ChildTimer::play,
            "type_name", sol::var("ChildTimer")
        );

        // TimerManager (singleton)
        // PD2 registers all timer accessors as callable methods: TimerManager:game(), TimerManager:main(), etc.
        lua.new_usertype<core::TimerManager>(
            "TimerManager",
            sol::no_constructor,
            "game", [](core::TimerManager& self) -> core::ChildTimer& { return diesel::timers::game(self); },
            "pausable", [](core::TimerManager& self) -> core::ChildTimer& { return diesel::timers::pausable(self); },
            "wall", [](core::TimerManager& self) -> core::Timer& { return diesel::timers::wall(self); },
            "wall_running", [](core::TimerManager& self) -> core::Timer& { return diesel::timers::wallRunning(self); },
            "main", [](core::TimerManager& self) -> core::ChildTimer& { return diesel::timers::mainTimer(self); },
            "game_animation", [](core::TimerManager& self) -> core::ChildTimer& { return diesel::timers::gameAnimation(self); },
            "physics", [](core::TimerManager& self) -> core::ChildTimer& { return diesel::timers::physics(self); },
            "timer", [](core::TimerManager& self, sol::object name) -> core::Timer* {
                const std::string n = timerName(name);
                return n.empty() ? nullptr : diesel::timers::find(self, n);
            },
            // make_timer(name, parent): the new child timer joins the parent's chain. PD2 passes
            // TimerManager:pausable(), which keeps per-player/camera timers frozen on pause.
            "make_timer", [](core::TimerManager& self, sol::object name,
                             sol::variadic_args va) -> core::ChildTimer* {
                const std::string n = timerName(name);
                if (n.empty()) return nullptr;
                core::Timer* parent = nullptr;
                if (va.size() > 0) {
                    sol::object parentObj = va[0];
                    parent = timerObject(parentObj);
                }
                return diesel::timers::makeTimer(self, n, parent);
            },
            "jump", [](core::TimerManager& self, float hours) {
                diesel::timers::jump(self, hours);
            },
            // Original signature: ramp_multiplier(timer, speed, duration, driver_timer).
            "ramp_multiplier", [](core::TimerManager& self, sol::variadic_args va) -> float {
                if (va.size() >= 3) {
                    sol::object timerObj = va[0];
                    core::Timer* timer = timerObject(timerObj);
                    const float speed = va[1].get<float>();
                    const float duration = va[2].get<float>();
                    core::Timer* driver = nullptr;
                    if (va.size() >= 4) {
                        sol::object driverObj = va[3];
                        driver = timerObject(driverObj);
                    }
                    if (timer) diesel::timers::rampMultiplier(self, timer, speed, duration, driver);
                }
                return self.ramp_multiplier();
            },
            "type_name", sol::var("TimerManager")
        );

        // Expose singleton instance as global
        lua["TimerManager"] = &timerManager;
    }

}
