#include "ScriptEngine.hpp"
#include "scripting/ScriptRefRegistry.hpp"
#include "scripting/ScriptCallback.hpp"
#include "ScriptCallbackLua.hpp"

#include <sol/sol.hpp>

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <unordered_map>
#include <utility>

namespace scripting {

    static int exceptionHandler(lua_State* L, sol::optional<const std::exception&> maybe_exception, sol::string_view description) {
        luaL_traceback(L, L, nullptr, 1);
        const char* traceback = lua_tostring(L, -1);
        lua_pop(L, 1);

        std::string error_msg;
        if (maybe_exception) {
            error_msg = std::string("C++ exception: ") + maybe_exception->what();
        } else {
            error_msg = std::string("Error: ") + std::string(description.data(), description.size());
        }

        if (traceback) {
            error_msg += "\n";
            error_msg += traceback;
        }

        // Mirror to stdout so the real C++ exception text + Lua traceback (which binding / .lua
        // line threw) lands in captured stdout logs, not just an uncaptured stderr stream.
        std::printf("[Lua][C++ exception handler] %s\n", error_msg.c_str());
        std::fflush(stdout);
        std::cerr << error_msg << std::endl;
        return sol::stack::push(L, error_msg);
    }

    struct ScriptEngine::Impl {
        StateSetup setup;
        ScriptProbeInstaller hangProbeInstaller;
        sol::state lua;
        // Declared after `lua` so it is destroyed BEFORE the Lua state: clearAll() must
        // release C++-held Lua refs while the state is still alive.
        // Owns every ScriptCallback entry. Declared before `cleanups`, so that if the
        // registry destructor ever runs with a non-empty cleanup list, the
        // "script-callbacks" lambda still points at a live registry.
        std::shared_ptr<ScriptCallbackRegistry> callbacks = std::make_shared<ScriptCallbackRegistry>();
        ScriptRefRegistry cleanups;

        [[nodiscard]] lua_State* L() const { return lua.lua_state(); }

        void initLua() {
            lua_atpanic(L(), [](lua_State* L) -> int {
                const char* msg = lua_tostring(L, -1);
                std::cerr << "[LUA PANIC] " << (msg ? msg : "unknown error") << std::endl;

                luaL_traceback(L, L, msg, 1);
                const char* tb = lua_tostring(L, -1);
                if (tb) std::cerr << tb << std::endl;

                return 0;
            });

            lua.set_exception_handler(&exceptionHandler);

            lua.open_libraries(
                sol::lib::base, sol::lib::math, sol::lib::table,
                sol::lib::string, sol::lib::jit, sol::lib::io,
                sol::lib::os, sol::lib::coroutine, sol::lib::package,
                sol::lib::bit32, sol::lib::debug
            );

            // Bindings reach the callback registry through this state instead of a
            // process-wide static. Re-installed by every initLua(), i.e. on each exec.
            installCallbackRegistry(L(), callbacks.get());

            // A Lua infinite loop that LuaJIT has compiled into a trace is invisible to every
            // debugging tool we have: compiled traces never check the hook mask, so the hang
            // probe below stays silent, and the trace's mcode is anonymous executable memory
            // with no unwind data, so the native stack is a single nameless frame. Running the
            // interpreter instead costs speed but makes such a loop report itself precisely.
            if (const char* off = std::getenv("PETROL_JIT_OFF"); off && *off && *off != '0') {
                lua.script("jit.off(); jit.flush()");
                std::printf("[jit] PETROL_JIT_OFF is set — JIT disabled, hangs in Lua will now "
                            "produce a traceback\n");
                std::fflush(stdout);
            }

            cleanups.add("script-callbacks", [registry = callbacks.get()] {
                registry->invalidateAll();
            });
            if (hangProbeInstaller) {
                cleanups.add("hang-watchdog", [installer = hangProbeInstaller] {
                    installer(ScriptProbe{});
                });
                armHangProbe();
            }

            if (setup) {
                sol::state_view view(L());
                setup(view, cleanups);
            }
            installErrorHandler();
        }

        // Let the hang watchdog interrupt a stuck script. lua_sethook is the standard way to
        // break into a running state from another thread: the watchdog only flips the hook
        // mask, and the hook itself then runs on the stalled thread, where taking a traceback
        // is safe. One-shot — it disarms itself so the game keeps running (and keeps JIT) if
        // the stall turns out to be a slow load rather than a deadlock.
        void armHangProbe() const {
            hangProbeInstaller(ScriptProbe{[L = L()] {
                lua_sethook(L, [](lua_State* s, lua_Debug*) {
                    lua_sethook(s, nullptr, 0, 0);
                    luaL_traceback(s, s, "[hang] Lua is where the main thread is stuck:", 1);
                    if (const char* tb = lua_tostring(s, -1)) std::printf("%s\n", tb);
                    lua_pop(s, 1);
                    std::fflush(stdout);
                }, LUA_MASKCOUNT, 1);
            }});
        }

        void installErrorHandler() {
            // Diagnostic error handler: on a Lua error, dump each stack frame with its locals
            // (name/value/type). Lets us pin "attempt to call a nil value" failures whose source
            // line numbers (compiled .luac) don't map to the source asset files — we read the
            // runtime values directly instead. Applied to one-shot callbacks (init/setup), not the
            // per-frame update path (would spam).
            lua.safe_script(R"(
                function __petrol_err_handler(err)
                    local out = { "ERR: " .. tostring(err) }
                    for level = 2, 9 do
                        local info = debug.getinfo(level, "nSl")
                        if not info then break end
                        out[#out+1] = string.format("  [%d] %s '%s' %s:%d",
                            level, info.namewhat or "", info.name or "?",
                            info.short_src or "?", info.currentline or -1)
                        local i = 1
                        while i < 40 do
                            local n, v = debug.getlocal(level, i)
                            if not n then break end
                            if n:sub(1, 1) ~= "(" then
                                -- Never tostring() a userdata: our __tostring derefs the C++ object,
                                -- and a local may be a stale handle to a freed unit (native crash).
                                local t = type(v)
                                local sv
                                if t == "userdata" or t == "thread" then
                                    sv = "<" .. t .. ">"
                                else
                                    local ok, r = pcall(tostring, v)
                                    sv = ok and r or "<tostring-error>"
                                end
                                out[#out+1] = string.format("        %s = %s [%s]", n, sv, t)
                            end
                            i = i + 1
                        end
                    end
                    return table.concat(out, "\n")
                end
            )", sol::script_pass_on_error);

        }

    };

    ScriptEngine::ScriptEngine() : m_impl(std::make_unique<Impl>()) {}
    ScriptEngine::~ScriptEngine() {
        m_impl->cleanups.clearAll();
    }

    void ScriptEngine::setHangProbeInstaller(ScriptProbeInstaller installer) const {
        m_impl->hangProbeInstaller = std::move(installer);
    }

    void ScriptEngine::init(StateSetup setup) const {
        m_impl->setup = std::move(setup);
        m_impl->initLua();
    }

    void ScriptEngine::reset(StateTransfer transfer) const {
        // Preserve caller-selected data in a temporary state while tearing down the old VM.
        if (transfer) {
            sol::state holder;
            transfer(m_impl->L(), holder.lua_state());
            reset();
            transfer(holder.lua_state(), m_impl->L());
            return;
        }

        m_impl->cleanups.clearAll();
        m_impl->lua = sol::state{};
        m_impl->initLua();
    }

    sol::state_view ScriptEngine::state() const {
        return sol::state_view(m_impl->L());
    }

    void ScriptEngine::callCallback(const std::string& name) const {
        sol::object fn = m_impl->lua[name];
        if (fn.valid() && fn.get_type() == sol::type::function) {
            sol::protected_function pf(fn);
            // Rich diagnostic handler (dumps frame locals) for one-shot callbacks like init/setup.
            sol::object h = m_impl->lua["__petrol_err_handler"];
            if (h.is<sol::protected_function>()) pf.set_error_handler(h);
            try {
                sol::protected_function_result result = pf();
                if (!result.valid()) {
                    sol::error err = result;
                    static std::unordered_map<std::string, std::string> s_lastErr;
                    std::string msg = err.what();
                    auto it = s_lastErr.find(name);
                    if (it == s_lastErr.end() || it->second != msg) {
                        s_lastErr[name] = msg;
                        printf("[Lua] %s() error: %s\n", name.c_str(), msg.c_str());
                    }
                }
            } catch (const std::exception& e) {
                printf("[callCallback] %s C++ exception: %s\n", name.c_str(), e.what());
            }
        }
    }

    void ScriptEngine::callCallback(const std::string& name, double t, float dt) const {
        sol::object fn = m_impl->lua[name];
        if (fn.valid() && fn.get_type() == sol::type::function) {
            sol::protected_function pf(fn);

            try {
                sol::protected_function_result result = pf(t, dt);
                if (!result.valid()) {
                    sol::error err = result;
                    // Per-frame callbacks (update/end_update) can error EVERY frame; printing the full
                    // message + traceback each time (with fflush) is a massive perf sink — it alone can
                    // drag the whole engine to a crawl. De-dup: only log when the error text changes for
                    // this callback, so a recurring failure is reported once, not 60×/s.
                    static std::unordered_map<std::string, std::string> s_lastErr;
                    std::string msg = err.what();
                    auto it = s_lastErr.find(name);
                    if (it == s_lastErr.end() || it->second != msg) {
                        s_lastErr[name] = msg;
                        printf("[Lua] %s error: %s\n", name.c_str(), msg.c_str());
                    }
                }
            } catch (const std::exception& e) {
                printf("[callCallback] %s C++ exception: %s\n", name.c_str(), e.what());
            }
        }
    }

    void ScriptEngine::runString(const std::string& code) const {
        sol::protected_function_result result = m_impl->lua.safe_script(code, sol::script_pass_on_error);
        if (!result.valid()) {
            sol::error err = result;
            std::cerr << "[Lua] runString error: " << err.what() << std::endl;
        }
    }

    void ScriptEngine::gcStep() const {
        lua_gc(m_impl->L(), LUA_GCSTEP, 1);
    }
}
