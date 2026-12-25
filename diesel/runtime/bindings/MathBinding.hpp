#pragma once
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerMathExtensions(sol::state_view& lua);
}
