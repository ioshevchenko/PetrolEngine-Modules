#pragma once
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerLoadingEnvironment(sol::state_view& lua);
}
