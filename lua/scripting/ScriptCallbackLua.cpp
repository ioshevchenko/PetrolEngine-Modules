#include "ScriptCallbackLua.hpp"

#include "scripting/ScriptCallback.hpp"

#include "lua.hpp"

namespace scripting {

    namespace {
        // Key inside the Lua registry. The value is a light userdata pointer to the
        // ScriptCallbackRegistry owned by ScriptEngine; it carries no Lua reference of its own.
        constexpr const char* kRegistryKey = "__petrol_script_callback_registry";
    }

    void installCallbackRegistry(lua_State* L, ScriptCallbackRegistry* registry) {
        if (!L) return;
        lua_pushlightuserdata(L, registry);
        lua_setfield(L, LUA_REGISTRYINDEX, kRegistryKey);
    }

    ScriptCallbackRegistry* callbackRegistry(lua_State* L) {
        if (!L) return nullptr;
        lua_getfield(L, LUA_REGISTRYINDEX, kRegistryKey);
        auto* registry = static_cast<ScriptCallbackRegistry*>(lua_touserdata(L, -1));
        lua_pop(L, 1);
        return registry;
    }

} // namespace scripting
