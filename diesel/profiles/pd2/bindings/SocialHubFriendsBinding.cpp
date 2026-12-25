#include "SocialHubFriendsBinding.hpp"

namespace scripting::bindings {
    void registerSocialHubFriends(sol::state_view& lua) {
        sol::table shf = lua.create_named_table("SocialHubFriends");
        shf["is_initialized"] = []() -> bool { return false; };
        shf["sync_friends"] = [](sol::variadic_args) {};
        shf["sync_blocked"] = [](sol::variadic_args) {};
        shf["add_friend"] = [](sol::variadic_args) {};
        shf["remove_friend"] = [](sol::variadic_args) {};
        shf["is_friend"] = [](sol::variadic_args) -> bool { return false; };
        shf["is_friend_global"] = [](sol::variadic_args) -> bool { return false; };
        shf["add_blocked"] = [](sol::variadic_args) {};
        shf["remove_blocked"] = [](sol::variadic_args) {};
        shf["is_blocked"] = [](sol::variadic_args) -> bool { return false; };
    }
}
