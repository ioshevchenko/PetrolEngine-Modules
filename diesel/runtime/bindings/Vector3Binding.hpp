#ifndef PETROLENGINE_VECTOR3BINDING_HPP
#define PETROLENGINE_VECTOR3BINDING_HPP

#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerVector3(sol::state_view& lua);
}

#endif
