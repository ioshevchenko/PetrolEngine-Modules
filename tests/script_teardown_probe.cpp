// Integration teardown probe for the script-callback seam.
//
// GameObject tests cover the registry/handle contract in isolation. This probe adds the part they
// cannot: a REAL sol::state with a real Lua function inside a registry entry, destroyed and
// recreated the same way ScriptEngine::resetForExec does it. It pins down the scenario that
// used to crash at exit:
//
//   register callback -> invalidate -> close state -> call old handle  (must be a no-op)
//   new state -> register a new callback -> old handle must stay dead, new handle works.
//
// It deliberately does not build a full ScriptEngine: that would drag every binding and its
// engine singletons into the probe. ScriptEngine's part of the contract is "invalidateAll()
// before replacing/closing the state", which is exactly what is exercised here.
#include "scripting/ScriptCallback.hpp"
#include "scripting/ScriptCallbackLua.hpp"

#include <sol/sol.hpp>

#include <cstdio>

namespace {
    int g_failures = 0;

    void check(bool ok, const char *what) {
        std::printf("[ %s ] %s\n", ok ? "PASS" : "FAIL", what);
        if (!ok) ++g_failures;
    }
}

int main() {
    auto registry = std::make_shared<scripting::ScriptCallbackRegistry>();
    scripting::ScriptCallback<void()> oldHandle;

    // --- State 1: register, invoke, invalidate, destroy (resetForExec/shutdown shape) -------
    {
        sol::state lua;
        lua.open_libraries(sol::lib::base);
        scripting::installCallbackRegistry(lua.lua_state(), registry.get());
        check(scripting::callbackRegistry(lua.lua_state()) == registry.get(),
              "registry is reachable from the Lua state");

        lua.script("calls = 0; function on_event() calls = calls + 1 end");
        auto fn = lua["on_event"].get<sol::protected_function>();
        oldHandle = registry->own<void()>([fn]() { fn(); });

        check(oldHandle.valid(), "handle is valid before teardown");
        oldHandle();
        check(lua["calls"].get<int>() == 1, "handle invokes the live Lua function");
        check(registry->size() == 1, "registry owns one entry");

        // ScriptEngine::resetForExec: drop script refs while the state is still alive.
        registry->invalidateAll();
        check(!oldHandle.valid(), "handle is invalid after invalidateAll");
        check(registry->empty(), "registry is empty after invalidateAll");
        oldHandle(); // must not touch the still-live state through a destroyed entry
        check(lua["calls"].get<int>() == 1, "calling an invalidated handle is a no-op");

        // State dies here, as it does when sol::state is replaced.
    }

    // The handle outlives the state. This is the access-violation path the seam removed.
    oldHandle();
    check(!oldHandle.valid(), "handle stays dead after the state is destroyed");

    // --- State 2: a fresh state re-registers; the old handle must not become valid ----------
    {
        sol::state lua;
        lua.open_libraries(sol::lib::base);
        scripting::installCallbackRegistry(lua.lua_state(), registry.get());
        lua.script("calls2 = 0; function on_event2() calls2 = calls2 + 1 end");
        auto fn = lua["on_event2"].get<sol::protected_function>();
        auto newHandle = registry->own<void()>([fn]() { fn(); });

        check(newHandle.valid(), "new handle is valid in the recreated state");
        newHandle();
        check(lua["calls2"].get<int>() == 1, "new handle invokes the new Lua function");

        // Re-registration must not revive the old id or make it alias the new entry.
        check(!oldHandle.valid(), "old handle is still invalid after re-registration");
        oldHandle();
        check(lua["calls2"].get<int>() == 1, "old handle does not reach the new state");

        // Replacing the new callback releases its entry without touching the old handle.
        newHandle.reset();
        check(registry->empty(), "dropping the last handle releases the entry");
        check(!oldHandle.valid(), "dropping the new handle leaves the old one dead");
    }

    // --- Two execs in a row, registry reused across states --------------------------------
    for (int exec = 0; exec < 2; ++exec) {
        sol::state lua;
        lua.open_libraries(sol::lib::base);
        scripting::installCallbackRegistry(lua.lua_state(), registry.get());
        lua.script("n = 0; function tick() n = n + 1 end");
        auto fn = lua["tick"].get<sol::protected_function>();
        auto h = registry->own<void()>([fn]() { fn(); });
        h();
        registry->invalidateAll();
        h();
        const bool ok = !h.valid() && lua["n"].get<int>() == 1 && registry->empty();
        check(ok, exec == 0 ? "first exec: call, invalidate, no-op"
                            : "second exec: registry is reusable after a swap");
    }

    if (g_failures == 0) std::printf("\n0 probe check(s) failed\n");
    else std::printf("\n%d probe check(s) failed\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
