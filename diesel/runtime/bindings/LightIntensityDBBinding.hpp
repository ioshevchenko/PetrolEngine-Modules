#ifndef PETROLENGINE_LIGHTINTENSITYDBBINDING_HPP
#define PETROLENGINE_LIGHTINTENSITYDBBINDING_HPP

#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerLightIntensityDB(sol::state_view &lua);
}

#endif