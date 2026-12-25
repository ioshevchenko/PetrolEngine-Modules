#pragma once
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerSocialHubFriends(sol::state_view& lua);
}
