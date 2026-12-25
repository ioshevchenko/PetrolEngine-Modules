#ifndef PETROLENGINE_IDSTRINGBINDING_HPP
#define PETROLENGINE_IDSTRINGBINDING_HPP

#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerIdstring(sol::state_view &lua);
}

#endif
