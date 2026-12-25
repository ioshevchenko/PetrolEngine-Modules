#ifndef PETROLENGINE_UTILITYBINDING_HPP
#define PETROLENGINE_UTILITYBINDING_HPP

#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerUtility(sol::state_view& lua);
}

#endif //PETROLENGINE_UTILITYBINDING_HPP