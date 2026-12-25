#pragma once
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerSystemFS(sol::state_view& lua);
}
