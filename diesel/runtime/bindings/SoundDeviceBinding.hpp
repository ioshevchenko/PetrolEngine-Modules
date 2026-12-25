#pragma once
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerSoundDevice(sol::state_view& lua);
}
