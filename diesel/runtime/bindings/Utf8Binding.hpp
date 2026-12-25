#pragma once
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerUtf8(sol::state_view& lua);
}
