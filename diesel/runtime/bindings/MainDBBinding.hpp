#ifndef PETROLENGINE_MAINDBBINDING_HPP
#define PETROLENGINE_MAINDBBINDING_HPP

#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerDB(sol::state_view &lua);
}

#endif