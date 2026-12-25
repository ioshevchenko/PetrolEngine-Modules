#pragma once
#include <sol/sol.hpp>

namespace core { class Color; }

namespace scripting::bindings {
    void registerColor(sol::state_view& lua);
}
