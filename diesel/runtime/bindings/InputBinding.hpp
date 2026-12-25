#pragma once
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerInput(sol::state_view& lua);
    void updateInputTriggers();
    // Release every sol::protected_function held in the static trigger maps BEFORE the lua_State
    // is torn down. Without this, the maps' dtors run at program exit (after the state is gone) and
    // unref a dead lua_State -> crash. Called from ScriptEngine teardown/resetForExec alongside the
    // other clear*() hooks.
    void clearInputTriggers();
}
