#pragma once
#include "../DieselLua.hpp"
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerPackageManager(sol::state_view& lua, diesel::lua::TempUnitRequest requestTempUnit);
}
