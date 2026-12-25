#include "DiscordBinding.hpp"

namespace scripting::bindings {
    void registerDiscord(sol::state_view& lua) {
        sol::table discord = lua.create_named_table("Discord");
        discord["init"] = [](sol::variadic_args) {};
        discord["update"] = [](sol::variadic_args) {};
        discord["set_activity"] = [](sol::variadic_args) {};
        discord["clear_activity"] = [](sol::variadic_args) {};
        discord["set_status"] = [](sol::variadic_args) {};
        discord["set_start_time"] = [](sol::variadic_args) {};
        discord["set_start_time_relative"] = [](sol::variadic_args) {};
        discord["set_large_image"] = [](sol::variadic_args) {};
        discord["set_small_image"] = [](sol::variadic_args) {};
        discord["set_party_size"] = [](sol::variadic_args) {};
    }
}
