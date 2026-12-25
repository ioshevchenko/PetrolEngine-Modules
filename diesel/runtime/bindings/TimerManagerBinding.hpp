#pragma once

#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerTimerManager(sol::state_view &lua);
}
