#include "ApplicationBinding.hpp"
#include "diesel/runtime/Application.h"
#include "core/Timer/TimerManager.hpp"
#include "diesel/runtime/DieselTimers.hpp"
#include "input/InputSystem.hpp"
#include <iostream>
#include <cstdio>
#include <ctime>
#include <chrono>

namespace scripting::bindings {

    static std::string formatLogArguments(sol::this_state state, sol::variadic_args args) {
        std::string message;
        for (auto arg : args) {
            std::size_t length = 0;
            const char* text = luaL_tolstring(state, arg.stack_index(), &length);
            message.append(text, length);
            lua_pop(state, 1);
        }
        return message;
    }

    void registerApplication(sol::state_view &lua) {
        lua.new_usertype<core::Application>(
            "Application",
            sol::no_constructor,
            "argv", [](const core::Application &self, sol::this_state L) {
                sol::state_view lua(L);
                sol::table t = lua.create_table();
                int i = 1;
                for (const auto &arg: self.argv()) {
                    t[i++] = arg;
                }
                return t;
            },
            "debug", &core::Application::debug,
            "exec", [](core::Application &app, const std::string &path, sol::optional<std::string> ctx) {
                app.exec(path, ctx.value_or(""));
            },
            "quit", [](core::Application &app) { app.quit(); },
            "base_path", &core::Application::basePath,
            "ews_enabled", &core::Application::ewsEnabled,
            "editor", &core::Application::editor,
            "production_build", &core::Application::productionBuild,
            "debug_enabled", &core::Application::debug,
            "region", []() {
                return "ru";
            },
            // throw_exception(msg): in the release build this is a no-op (only the editor/debug
            // build installs a real raiser). Binding it as a no-op makes missing-data paths continue instead of
            // aborting — e.g. CoreWorldInstanceManager:_serialize_to_script calls it when an instance
            // package isn't loaded (the absent locke/sah "harasser" instance), and release just
            // proceeds. Faithful to release behaviour.
            "throw_exception", [](core::Application&, sol::variadic_args) {},
            // file_streamer_workload(): number of pending streaming tasks. We stream nothing
            // asynchronously, so 0 = idle (dynamicresourcemanager:is_file_streamer_idle gates the
            // waiting-for-players state transition on this).
            "file_streamer_workload", [](core::Application&) { return 0; },
            "error", [](core::Application &app, sol::this_state ts, sol::variadic_args args) {
                app.error(formatLogArguments(ts, args));
            },
            // Engine-level error report without a Lua traceback. Used by validation paths
            // (e.g. AchievementsTweakData job_list consistency checks) that must log and
            // keep loading instead of raising a Lua error.
            "error_no_stack", [](core::Application &app, sol::this_state ts, sol::variadic_args args) {
                app.error(formatLogArguments(ts, args));
            },
            "warn", [](core::Application&, sol::this_state ts, sol::variadic_args args) {
                std::fprintf(stderr, "[warn] %s\n", formatLogArguments(ts, args).c_str());
            },
            // Application:trace(...) — Diesel's verbose debug print. Missing it was not cosmetic:
            // PlayerStandard:_start_action_reload calls it between starting the reload animation and
            // doing the actual reload, so the throw ("attempt to call method 'trace'") aborted the
            // action before reload_expire_t, weapon:start_reload() and the network send — reloading
            // appeared to do nothing. Prints rather than routing to error(), since it is not one.
            "trace", [](core::Application&, sol::this_state ts, sol::variadic_args args) {
                std::printf("[trace] %s\n", formatLogArguments(ts, args).c_str());
            },
            "stack_dump", &core::Application::stackDump,
            "is_northamerica", [] {
                return false;
            },
            "set_clipboard", [](core::Application&, const std::string& text) {
                input::InputSystem::setClipboard(text);
            },
            "get_clipboard", [](core::Application&) -> std::string {
                return input::InputSystem::getClipboard();
            },
            "set_pause", [](core::Application& app, bool paused) {
                app.requestPause(paused);
            },
            "is_paused", [](core::Application& app) { return app.paused(); },
            // Diesel frees soft (script-owned) resources here during a setup swap.
            // We have no such pool to flush, so this is a no-op.
            "resource_soft_reset", [](core::Application&) {},
            // Pumped during long blocking loads to honor a pending quit; nothing to do here.
            "check_termination", [](core::Application&) {},
            // Diesel serializes a value into an opaque LuaBuffer that survives the
            // script-state reset across a setup swap; it is read back via
            // buffer:get_data() and freed via buffer:destroy(). Our Lua state is not
            // reset, so we just wrap the value in a table exposing those two methods.
            "create_luabuffer", [](core::Application&, sol::this_state ts, sol::object value) {
                sol::state_view lua(ts);
                sol::table buf = lua.create_table();
                buf["_data"] = value;
                buf.set_function("get_data", [](sol::table self) -> sol::object { return self["_data"]; });
                buf.set_function("destroy", [](sol::table self) { self["_data"] = sol::lua_nil; });
                return buf;
            },
            "digest_value",
            [](core::Application &app, const sol::this_state L, const sol::object &input, const bool encode) -> sol::object {
                if (encode) {
                    double val = 0.0;
                    if (input.get_type() == sol::type::number)
                        val = input.as<double>();
                    else if (input.get_type() == sol::type::string)
                        val = std::stod(input.as<std::string>());
                    return sol::make_object(L, app.digestEncode(val));
                }

                std::string str;
                if (input.get_type() == sol::type::string)
                    str = input.as<std::string>();
                else {
                    sol::stack::push(L, input);
                    luaL_tolstring(L, -1, nullptr);
                    str = lua_tostring(L, -1);
                    lua_pop(L, 2);
                }
                return sol::make_object(L, app.digestDecode(str));
            },
            "set_default_letter", [](core::Application&, sol::object) {},
            "set_file_streamer_settings", [](core::Application&, sol::variadic_args) {},
            "stack_dump_error", [](core::Application&, const std::string& msg) {
                std::cerr << "[Application] " << msg << std::endl;
            },
            "installer", [](core::Application&, sol::this_state ts) -> sol::table {
                sol::state_view l(ts);
                sol::table inst = l.create_table();
                inst["get_progress"] = []() -> float { return 1.0f; };
                return inst;
            },
            "destroy_viewport", [](core::Application&, sol::object) {},
            "create_world_viewport", [](core::Application&, sol::variadic_args va, sol::this_state ts) -> sol::object {
                sol::state_view l(ts);
                sol::object factory = l["_create_viewport"];
                if (factory.valid() && factory.get_type() == sol::type::function) {
                    return sol::protected_function(factory)(va);
                }
                return sol::nil;
            },
            "create_scene_viewport", [](core::Application&, sol::variadic_args va, sol::this_state ts) -> sol::object {
                sol::state_view l(ts);
                sol::object factory = l["_create_viewport"];
                if (factory.valid() && factory.get_type() == sol::type::function) {
                    return sol::protected_function(factory)(va);
                }
                return sol::nil;
            },
            "apply_render_settings", [](core::Application&) {},
            "save_render_settings", [](core::Application&) {},
            "reset_render_settings", [](core::Application&, sol::variadic_args) {},
            "set_brightness", [](core::Application&, float) {},
            "set_material_texture", [](core::Application&, sol::variadic_args) {},
            "cap_framerate", [](core::Application&, sol::object) {},
            "cleanup_thread_garbage", [](core::Application&) {},
            "global_material", [](core::Application&) -> sol::object { return sol::nil; },
            // TEMPORARY: must equal the live game's version — Lua builds the lobby key
            // `payday2_v3_<version>` from it, and a mismatch fails the join with "Wrong version!!".
            // Matches the 2026-09-25 Steam build (crates.shipping_manifest header "assets.159028...").
            // How newer builds derive this string is not implemented yet; this breaks on the next
            // game update.
            "version", [](core::Application&) -> std::string { return "1.0.0-159028"; },
            "data_compile", [](core::Application&, sol::object) {},
            // Application:time() is the game clock (TimerManager game timer time), so it freezes while
            // the pausable chain is paused (single-player menu pause and multiplayer drop-in
            // pause), which is what the heist timer and other Lua timers rely on.
            "time", [](core::Application&) -> double {
                auto* tm = core::TimerManager::instance();
                return tm ? diesel::timers::game(*tm).time() : 0.0;
            },
            // FPCameraPlayerBase and GUI animations use the pause adopted at the frame boundary.
            "paused", [](core::Application& a) { return a.paused(); },
            "date", [](core::Application&, sol::optional<std::string> fmt) -> std::string {
                const std::time_t t = std::time(nullptr);
                std::tm tm{};
                #if defined(_WIN32)
                    localtime_s(&tm, &t);
                #else
                    localtime_r(&t, &tm);
                #endif
                const std::string format = fmt.value_or("%Y-%m-%d %H:%M:%S");
                char buf[128];
                const size_t n = std::strftime(buf, sizeof(buf), format.c_str(), &tm);
                return std::string(buf, n);
            },
            "nice_path", [](core::Application&, const std::string& path, sol::optional<bool>) -> std::string {
                std::string r = path;
                for (auto& ch : r) if (ch == '\\') ch = '/';
                return r;
            },
            "create_temporary_folder", [](core::Application&) -> std::string { return ""; },
            "render", [](core::Application&, sol::variadic_args) {},
            "screen_resolution", [](core::Application&, sol::this_state ts) -> sol::table {
                sol::state_view l(ts);
                sol::table r = l.create_table();
                r["x"] = 1920.f;
                r["y"] = 1080.f;
                return r;
            },
            "type_name", sol::var("Application")
        );

        lua["Application"] = core::Application::instance();
    }
}
