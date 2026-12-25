// Standalone smoke test for the petrol_lua static library.
//
// Verifies that ScriptEngine initializes a real LuaJIT/sol2 VM, runs Lua code,
// dispatches frame callbacks, wires the hang probe through the neutral installer,
// and that the callback registry is reachable from the state and invalidated on reset.
#include "scripting/ScriptEngine.hpp"
#include "scripting/ScriptCallback.hpp"
#include "scripting/ScriptCallbackLua.hpp"

#include <sol/sol.hpp>

#include <cstdio>
#include <cstdlib>

namespace {
    int g_failures = 0;

    void check(bool ok, const char *what) {
        std::printf("[ %s ] %s\n", ok ? "PASS" : "FAIL", what);
        std::fflush(stdout);
        if (!ok) ++g_failures;
    }
}

int main() {
    using namespace scripting;

    ScriptEngine engine;
    int probeArmCalls = 0;
    int probeDisarmCalls = 0;
    bool armedProbeCallable = false;

    engine.setHangProbeInstaller([&](ScriptProbe probe) {
        if (probe) {
            ++probeArmCalls;
            armedProbeCallable = true;
        } else {
            ++probeDisarmCalls;
        }
    });

    engine.init();

    check(engine.state().lua_state() != nullptr, "ScriptEngine creates a Lua state");
    check(callbackRegistry(engine.state().lua_state()) != nullptr,
          "callback registry is installed in the Lua state");
    check(probeArmCalls == 1 && armedProbeCallable,
          "hang probe installer is armed during init");

    ScriptCallback<void(double, float)> cb;

    // Keep sol::state_view / sol::protected_function locals scoped to the state they
    // belong to: sol2 references unref on destruction and must not outlive reset().
    {
        auto state = engine.state();

        // LuaJIT JIT library and sol2 bindings are available and executing.
        engine.runString(R"(
            jit_ok = (type(jit) == "table" and jit.version ~= nil)
            calls = 0
            last_t = -1
            last_dt = -1
            function on_frame(t, dt)
                calls = calls + 1
                last_t = t
                last_dt = dt
            end
        )");
        check(state["jit_ok"].get<bool>(), "LuaJIT jit library is available");
        check(state["calls"].get<int>() == 0, "initial Lua state is coherent");

        engine.callCallback("on_frame", 12.5, 0.25f);
        check(state["calls"].get<int>() == 1, "callCallback invokes a Lua function");
        check(state["last_t"].get<double>() == 12.5, "callCallback forwards double argument");
        check(state["last_dt"].get<float>() == 0.25f, "callCallback forwards float argument");

        // A callback handle owned by the state's registry must invoke the live Lua function.
        auto* registry = callbackRegistry(engine.state().lua_state());
        check(registry != nullptr, "registry remains reachable after script execution");
        {
            auto fn = state["on_frame"].get<sol::protected_function>();
            cb = registry->own<void(double, float)>([fn](double t, float dt) { fn(t, dt); });
        }
        cb(1.0, 0.5f);
        check(state["calls"].get<int>() == 2, "registry handle invokes the live Lua function");
    }

    // reset() invalidates the old callback handle and re-arms the hang probe.
    engine.reset();
    check(!cb.valid(), "reset invalidates registry handles before the old state dies");
    cb(2.0, 0.5f);

    {
        auto state2 = engine.state();
        check(state2.lua_state() != nullptr, "Lua state is recreated after reset");
        engine.runString("fresh_nil = (calls == nil)");
        check(state2["fresh_nil"].get<bool>(), "fresh state after reset starts clean");
        check(probeDisarmCalls == 1, "reset disarms the previous hang probe");
        check(probeArmCalls == 2, "reset arms a hang probe for the new state");
        check(callbackRegistry(state2.lua_state()) != nullptr,
              "callback registry is re-installed in the new state");

        // Scripts execute after reset, and old handles cannot reach the new state.
        engine.runString("calls = 41; function add(a, b) return a + b end");
        check(state2["add"](2, 3).get<int>() == 5, "Lua executes after reset");

        engine.gcStep();
        engine.runString("collectgarbage('collect')");
        check(state2["calls"].get<int>() == 41, "GC step does not corrupt the state");
    }

    if (g_failures == 0) std::printf("\n0 smoke check(s) failed\n");
    else std::printf("\n%d smoke check(s) failed\n", g_failures);
    std::fflush(stdout);
    return g_failures == 0 ? 0 : 1;
}
