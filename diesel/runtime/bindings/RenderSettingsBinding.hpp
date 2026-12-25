#pragma once
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerRenderSettings(sol::state_view& lua);
}
