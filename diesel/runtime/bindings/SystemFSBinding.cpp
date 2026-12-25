#include "SystemFSBinding.hpp"

namespace scripting::bindings {
    void registerSystemFS(sol::state_view& lua) {
        sol::table fs = lua.create_named_table("SystemFS");
        fs["exists"] = [](sol::variadic_args) -> bool { return false; };
        fs["make_dir"] = [](sol::variadic_args) -> bool { return true; };
        fs["list"] = [](sol::this_state ts, sol::variadic_args) -> sol::table {
            return sol::state_view(ts).create_table();
        };
        fs["delete_file"] = [](sol::variadic_args) {};
        fs["copy_file"] = [](sol::variadic_args) -> bool { return true; };
        fs["copy_files_async"] = [](sol::variadic_args) {};
        fs["rename"] = [](sol::variadic_args) -> bool { return true; };
        fs["is_dir"] = [](sol::variadic_args) -> bool { return false; };
        fs["last_modified"] = [](sol::variadic_args) -> int { return 0; };
        fs["open"] = [](sol::variadic_args) -> sol::object { return sol::nil; };
        fs["close"] = [](sol::variadic_args) {};
        fs["parse_xml"] = [](sol::variadic_args) -> sol::object { return sol::nil; };
    }
}
