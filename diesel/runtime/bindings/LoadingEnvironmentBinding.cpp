#include "LoadingEnvironmentBinding.hpp"

namespace scripting::bindings {
    void registerLoadingEnvironment(sol::state_view& lua) {
        sol::table le = lua.create_named_table("LoadingEnvironment");
        le["stop"] = []() {};
        le["start"] = [](sol::variadic_args) {};
        le["is_loading"] = []() -> bool { return true; };
        le["set_update_function"] = [](sol::variadic_args) {};
        le["loaded"] = []() -> bool { return true; };
    }
}
