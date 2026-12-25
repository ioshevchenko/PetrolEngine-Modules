#pragma once
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerSystemInfo(sol::state_view& lua);
}
