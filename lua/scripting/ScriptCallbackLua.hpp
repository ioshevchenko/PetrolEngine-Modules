#ifndef PETROLENGINE_SCRIPTCALLBACKLUA_HPP
#define PETROLENGINE_SCRIPTCALLBACKLUA_HPP

struct lua_State;

namespace scripting {

    class ScriptCallbackRegistry;

    // Associates the callback registry with a Lua state. Called by ScriptEngine on every
    // initLua() so bindings can reach it without a process-wide static.
    void installCallbackRegistry(lua_State* L, ScriptCallbackRegistry* registry);

    // Returns the registry installed for this state, or nullptr when none is installed.
    // The registry is owned by ScriptEngine, not by the Lua state; it must be used while
    // that state is alive.
    ScriptCallbackRegistry* callbackRegistry(lua_State* L);

} // namespace scripting

#endif // PETROLENGINE_SCRIPTCALLBACKLUA_HPP
