#ifndef PETROLENGINE_ROTATIONBINDING_HPP
#define PETROLENGINE_ROTATIONBINDING_HPP

#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerRotation(sol::state_view &lua);
    void registerMRotation(sol::state_view &lua);
}

#endif
