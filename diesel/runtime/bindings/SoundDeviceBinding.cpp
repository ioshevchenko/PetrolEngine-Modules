#include "SoundDeviceBinding.hpp"

#include <string>

namespace scripting::bindings {
    void registerSoundDevice(sol::state_view& lua) {
        sol::table sd = lua.create_named_table("SoundDevice");
        sd["device_info"] = []() -> std::string { return "Wwise device"; };
        sd["set_default_environment"] = [](sol::variadic_args) {};
        sd["set_rtpc"] = [](sol::variadic_args) {};
        sd["set_state"] = [](sol::variadic_args) {};
        sd["stop"] = [](sol::variadic_args) {};
        sd["set_environments"] = [](sol::variadic_args) {};
        sd["environments"] = [](sol::this_state ts) -> sol::table { return sol::state_view(ts).create_table(); };
        sd["default_environment"] = []() -> std::string { return "padded_cell"; };
        sd["add_environment"] = [](sol::variadic_args) {};
        sd["remove_environment"] = [](sol::variadic_args) {};
        sd["update_environment"] = [](sol::variadic_args) {};
        sd["sound_banks"] = [](sol::this_state ts) -> sol::table { return sol::state_view(ts).create_table(); };
        sd["events"] = [](sol::this_state ts) -> sol::table { return sol::state_view(ts).create_table(); };
        sd["switch_groups"] = [](sol::this_state ts) -> sol::table { return sol::state_view(ts).create_table(); };
        sd["switches"] = [](sol::this_state ts) -> sol::table { return sol::state_view(ts).create_table(); };
        sd["rtpcs"] = [](sol::this_state ts) -> sol::table { return sol::state_view(ts).create_table(); };
        sd["triggers"] = [](sol::this_state ts) -> sol::table { return sol::state_view(ts).create_table(); };
        sd["effects"] = [](sol::this_state ts) -> sol::table { return sol::state_view(ts).create_table(); };
        sd["string_to_id"] = [](sol::object) -> int { return 0; };
        sd["create_source"] = [](sol::variadic_args, sol::this_state ts) -> sol::table {
            sol::state_view l(ts);
            sol::table src = l.create_table();
            src["set_position"] = [](sol::variadic_args) {};
            src["set_orientation"] = [](sol::variadic_args) {};
            src["link"] = [](sol::variadic_args) {};        // link source to an object (no audio sim)
            src["set_rtpc"] = [](sol::variadic_args) {};
            src["set_switch"] = [](sol::variadic_args) {};
            src["post_event"] = [](sol::variadic_args) {};
            src["stop"] = [](sol::variadic_args) {};
            src["enable_env"] = [](sol::variadic_args) {};   // env-reverb toggle (no audio sim)
            src["alive"] = []() -> bool { return true; };
            src["delete_source"] = [](sol::variadic_args) {};
            // delete(): the method ElementPlaySound:destroy actually calls (delete_source is a
            // different, SoundDevice-level call). Its absence threw inside managers.mission:destroy()
            // during a level swap, which aborted CoreSetup's exec branch before it reached
            // CoreEngineAccess._exec — so setup.__exec was never consumed and the whole teardown
            // (including managers.network:save) re-ran every frame forever. That was the day-change
            // hang: not a stalled block_exec gate, but an exception on the way to exec.
            // A sweep of the corpus shows sources are only ever sent post_event/stop/set_position/
            // set_switch/delete/set_rtpc/set_orientation/link — all covered here now.
            src["delete"] = [](sol::variadic_args) {};
            return src;
        };
        sd["create_listener"] = [](sol::variadic_args, sol::this_state ts) -> sol::table {
            static int s_listener_id = 0;
            int id = ++s_listener_id;
            sol::state_view l(ts);
            sol::table lst = l.create_table();
            lst["link_position"] = [](sol::variadic_args) {};
            lst["link_orientation"] = [](sol::variadic_args) {};
            lst["set_position"] = [](sol::variadic_args) {};
            lst["set_orientation"] = [](sol::variadic_args) {};
            lst["activate"] = [](sol::variadic_args) {};
            lst["deactivate"] = [](sol::variadic_args) {};
            lst["delete"] = [](sol::variadic_args) {};
            lst["key"] = [id]() -> int { return id; };
            return lst;
        };
    }
}
