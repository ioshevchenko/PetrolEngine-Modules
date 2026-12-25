#ifndef PETROLENGINE_GUIBINDING_HPP
#define PETROLENGINE_GUIBINDING_HPP
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerGui(sol::state_view& lua);
    // Clears the cached main lua_State used to bind animation coroutines. Must run before
    // the state is replaced/closed; otherwise s_guiMainLua dangles.
    void clearGuiBindingState();
}

#endif
