#include "ModWorkshopBinding.hpp"

namespace scripting::bindings {
    void registerModWorkshop(sol::state_view& lua) {
        sol::table workshop = lua.create_named_table("ModWorkshop");
        const auto unavailable = [](sol::variadic_args) { return false; };
        const auto noPendingWork = [](sol::variadic_args) {};

        // Lua handles rejected requests and an absent installed-mod catalog.
        workshop["init"] = unavailable;
        workshop["installed_mods"] = [](sol::variadic_args) { return sol::lua_nil; };
        workshop["get_tags"] = unavailable;
        workshop["get_categories"] = unavailable;
        workshop["get_mod"] = unavailable;
        workshop["get_mods"] = unavailable;
        workshop["download_mod"] = unavailable;
        workshop["remove_mod"] = unavailable;
        workshop["abort_download"] = noPendingWork;
        workshop["abort_callbacks"] = noPendingWork;
        workshop["clear_image_cache"] = noPendingWork;
        workshop["shutdown"] = noPendingWork;
    }
}
