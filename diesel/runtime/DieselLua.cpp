#include "DieselLua.hpp"

#include "IDieselGameProfile.hpp"

#include "scripting/ScriptRefRegistry.hpp"
#include "core/Idstring.hpp"
#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include "core/Math/Quaternion.hpp"
#include "core/Math/Vector3.hpp"
#include "world/Light.hpp"
#include "../mount/BundleDecrypt.hpp"

#include "bindings/HttpCurlBinding.hpp"
#include "bindings/IdstringBinding.hpp"
#include "bindings/SystemInfoBinding.hpp"
#include "bindings/Vector3Binding.hpp"
#include "bindings/PolarBinding.hpp"
#include "bindings/ApplicationBinding.hpp"
#include "bindings/ColorBinding.hpp"
#include "bindings/EffectManagerBinding.hpp"
#include "bindings/LightIntensityDBBinding.hpp"
#include "diesel/runtime/DieselUnitRegistry.hpp"
#include "bindings/Utf8Binding.hpp"
#include "bindings/RotationBinding.hpp"
#include "bindings/SteamBinding.hpp"
#include "bindings/UtilityBinding.hpp"
#include "bindings/WorldBinding.hpp"
#include "bindings/GuiBinding.hpp"
#include "bindings/MainDBBinding.hpp"
#include "bindings/TimerManagerBinding.hpp"
#include "bindings/LocalizerBinding.hpp"
#include "bindings/InputBinding.hpp"
#include "bindings/PackageManagerBinding.hpp"
#include "bindings/MathBinding.hpp"
#include "bindings/TextureCacheBinding.hpp"
#include "bindings/SoundDeviceBinding.hpp"
#include "bindings/LoadingEnvironmentBinding.hpp"
#include "bindings/SaveGameManagerBinding.hpp"
#include "bindings/RenderSettingsBinding.hpp"
#include "bindings/NetworkBinding.hpp"
#include "bindings/AnimationManagerBinding.hpp"
#include "bindings/SystemFSBinding.hpp"
#include "bindings/EventManagerBinding.hpp"
#include "bindings/PetrolBinding.hpp"

#include <sol/sol.hpp>

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace diesel::lua {
    namespace bindings = scripting::bindings;
    using scripting::ScriptRefRegistry;

    // Try loading a Lua script from bundle (bytecode) first, then fall back to
    // disk (source files). bundlePath is the extension-less, '/'-separated
    // path used by bundle_db (e.g. "lib/setups/setup").
    static sol::load_result loadFromBundleOrFile(sol::state_view lua, const std::string& bundlePath,
                                                const std::string& diskPath, const std::string& chunkName) {
        if (auto* pm = core::manager::PackageManager::instance()) {
            const uint64_t pathHash = core::math::Hash64::hashString(bundlePath, 0);
            const uint64_t extHash = core::math::Hash64::hashString("lua", 0);
            if (auto span = pm->read(pathHash, extHash); span && !span->empty()) {
                // Bundle (2.x) .lua payloads are XOR-encrypted; decrypt a private copy
                // (the source span may be a read-only mmap) before handing the LuaJIT
                // bytecode to the loader. Crate (3.0) assets are zlib+RSA, NOT XOR-encrypted
                // — XOR'ing an inflated crate .lua would corrupt it, so gate on the format.
                std::vector<uint8_t> buf(span->begin(), span->end());
                if (pm->format() == core::package::PackageFormat::Bundle)
                    core::bundle_decrypt_lua(buf.data(), buf.size());
                sol::load_result r = lua.load(
                    std::string_view(reinterpret_cast<const char*>(buf.data()), buf.size()),
                    chunkName);
                // Bundle bytecode that won't load here (e.g. a LuaJIT version/arch
                // mismatch) falls through to the source on disk.
                if (r.valid())
                    return r;
                sol::error err = r;
                std::cerr << "[WARN] bundle load failed for '" << bundlePath
                          << "', falling back to disk: " << err.what() << std::endl;
            }
        }
        return lua.load_file(diskPath);
    }

    // Convert a full disk path to a bundle-relative path (no extension).
    // e.g. "C:/.../bin/AMD64/Debug/assets/lib/setups/setup.lua" -> "lib/setups/setup"
    static std::string diskPathToBundlePath(const std::string& diskPath, const std::string& basePath) {
        std::string assetsDir = basePath + "assets/";
        for (auto& c : assetsDir) if (c == '\\') c = '/';

        std::string normalized = diskPath;
        for (auto& c : normalized) if (c == '\\') c = '/';

        size_t pos = normalized.find(assetsDir);
        std::string rel;
        if (pos != std::string::npos) {
            rel = normalized.substr(pos + assetsDir.size());
        } else {
            // Try case-insensitive or just take filename part after "assets/"
            size_t apos = normalized.find("assets/");
            if (apos != std::string::npos)
                rel = normalized.substr(apos + 7);
            else
                rel = normalized;
        }
        if (rel.size() > 4 && rel.substr(rel.size() - 4) == ".lua") {
            rel = rel.substr(0, rel.size() - 4);
        }
        for (auto& c : rel) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return rel;
    }

    static void setupPaths(sol::state_view lua, const std::string& bp) {
        const std::string current_path = lua["package"]["path"];

        lua["package"]["path"] =
            bp + "assets/?.lua;" +
            bp + "assets/?/?.lua;" +
            bp + "assets/?/init.lua;" +
            current_path;
    }

    // Make sol usertypes' metatable __index reflectable as a TABLE, so Diesel's engine-class
    // reflection (CoreEngineAccess.get_method_table -> rawget(getmetatable(class), "__index"),
    // then table[name] to read and table[name]=stub to hide) works for ANY hidden method in ANY
    // Diesel game — no hardcoded list. We wrap the sol __index FUNCTION in a table whose own
    // __index falls back to it: reads resolve methods through the function, writes (the "hide")
    // shadow them in the table, and normal o:method() still dispatches (the trampoline reads self
    // from arg 1). Applied to instance globals (userdata: Application/PackageManager/... — the
    // classes the reflection targets) right after registration, before any script loads.
    static void makeReflectable(sol::state_view lua) {
        // Debug-draw API (Draw:brush(...)/Draw:pen(...):line/sphere/... ). Native debug
        // visualization we don't render. Define it as a real global (so Diesel's strict-global
        // guard in corepatchlua accepts it) whose every method is a no-op, and whose brush/pen
        // return universal no-op objects (metatable __index -> no-op returning self), covering any
        // brush/pen method without enumerating them. Must exist before the guard / mission init.
        lua.safe_script(R"(
            if not Draw then
                local function noop_object()
                    local o = {}
                    return setmetatable(o, { __index = function() return function() return o end end })
                end
                Draw = setmetatable({}, { __index = function() return function() return noop_object() end end })
            end
            if not Pen then
                local function noop_object()
                    local o = {}
                    return setmetatable(o, { __index = function() return function() return o end end })
                end
                Pen = setmetatable({}, { __index = function() return function() return noop_object() end end })
            end
        )", sol::script_pass_on_error);
        // Polar is a real usertype now — registerPolar, core::math::Polar. It used to be
        // defined here as a Lua table with a metatable; see PolarBinding.cpp for why that had
        // to change (the savefile serializer cannot reliably recognise a table).
        lua.safe_script(R"(
            for _, v in pairs(_G) do
                if type(v) == "userdata" then
                    local mt = getmetatable(v)
                    if type(mt) == "table" then
                        local idx = rawget(mt, "__index")
                        if type(idx) == "function" and rawget(mt, "__reflectable") == nil then
                            rawset(mt, "__reflectable", true)
                            rawset(mt, "__index", setmetatable({}, { __index = function(_, k) return idx(v, k) end }))
                        end
                    end
                end
            end
        )", sol::script_pass_on_error);

    }

    static std::string resolveModulePath(sol::state_view lua, const std::string& module_name) {
        // Заменить '.' на '/' (Lua стиль) — но PD2 уже использует '/'
        std::string file = module_name;

        // Получить package.path и пройти по шаблонам
        std::string ppath = lua["package"]["path"];
        std::istringstream stream(ppath);
        std::string pattern;

        while (std::getline(stream, pattern, ';')) {
            // Заменить '?' на имя модуля
            std::string candidate = pattern;
            size_t pos = candidate.find('?');
            while (pos != std::string::npos) {
                candidate.replace(pos, 1, file);
                pos = candidate.find('?', pos + file.size());
            }

            if (std::filesystem::exists(candidate)) {
                return candidate;
            }
        }

        return "";
    }

    static void overrideBuiltins(sol::state_view lua) {
        lua_State* state = lua.lua_state();

        lua.set_function("require", [state](const std::string& module_name) -> sol::object {
            sol::state_view lua(state);
            if (module_name.empty()) {
                std::cerr << "[WARN] require('') called with empty name, ignoring" << std::endl;
                return sol::make_object(lua, sol::nil);
            }

            std::string key = module_name;
            for (auto& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

            // 1. Уже загружен — вернуть
            sol::table loaded = lua["package"]["loaded"];
            sol::object cached = loaded[key];
            if (cached.valid() && cached.get_type() != sol::type::lua_nil) {
                return cached;
            }

            // 2. Try bundle first (bytecode), then disk (source)
            std::string bundlePath = key;
            for (auto& c : bundlePath)
                if (c == '.') c = '/';

            // 3. Sentinel ДО выполнения — циклы получат true
            loaded[key] = true;

            // 4. Загрузить: сначала бандл, потом файл с диска
            std::string chunkName = "@" + bundlePath + ".lua";
            std::string diskPath = resolveModulePath(lua, module_name);

            sol::load_result lr = loadFromBundleOrFile(lua, bundlePath, diskPath, chunkName);
            if (!lr.valid()) {
                sol::error err = lr;
                printf("[ERROR] require('%s') load: %s\n", module_name.c_str(), err.what());
                fflush(stdout);
                return loaded[key];
            }

            // 5. Выполнить
            sol::protected_function chunk = lr;
            sol::protected_function_result result = chunk();

            if (!result.valid()) {
                sol::error err = result;
                printf("[ERROR] require('%s') exec: %s\n", module_name.c_str(), err.what());
                fflush(stdout);
                return loaded[key];
            }

            // 6. Если чанк вернул значение — сохранить
            sol::object ret = result;
            if (ret.valid() && ret.get_type() != sol::type::lua_nil) {
                loaded[key] = ret;
            }

            return loaded[key];
        });

        lua["load"] = sol::nil;
        lua["loadfile"] = sol::nil;

        lua.set_function("pcall", [state](const sol::function& func, sol::variadic_args va) -> sol::variadic_results {
            sol::variadic_results results;
            try {
                const sol::protected_function& pf(func);

                if (sol::protected_function_result pfr = pf(va); pfr.valid()) {
                    results.push_back({ state, sol::in_place, true });
                    for (int i = 0; i < pfr.return_count(); i++) {
                        results.push_back(pfr.get<sol::object>(i));
                    }
                } else {
                    sol::error err = pfr;
                    results.push_back({ state, sol::in_place, false });
                    results.push_back({ state, sol::in_place, std::string(err.what()) });
                }
            } catch (const std::exception& e) {
                std::cerr << "[pcall C++ exception] " << e.what() << std::endl;
                results.clear();
                results.push_back({ state, sol::in_place, false });
                results.push_back({ state, sol::in_place, std::string("C++ exception: ") + e.what() });
            } catch (...) {
                results.clear();
                results.push_back({ state, sol::in_place, false });
                results.push_back({ state, sol::in_place, std::string("unknown C++ exception") });
            }
            return results;
        });

        lua.set_function("xpcall", [state](const sol::function &func, const sol::function& msgh, sol::variadic_args va) -> sol::variadic_results {
            sol::variadic_results results;
            try {
                sol::protected_function pf(func);
                pf.set_error_handler(msgh);
                sol::protected_function_result pfr = pf(va);

                if (pfr.valid()) {
                    results.push_back({ state, sol::in_place, true });
                    for (int i = 0; i < pfr.return_count(); i++) {
                        results.push_back(pfr.get<sol::object>(i));
                    }
                } else {
                    sol::error err = pfr;
                    results.push_back({ state, sol::in_place, false });
                    results.push_back({ state, sol::in_place, std::string(err.what()) });
                }
            } catch (const std::exception& e) {
                std::cerr << "[xpcall C++ exception] " << e.what() << std::endl;
                try {
                    sol::object msg = msgh(std::string("C++ exception: ") + e.what());
                    results.push_back({ state, sol::in_place, false });
                    results.push_back(msg);
                } catch (...) {
                    results.push_back({ state, sol::in_place, false });
                    results.push_back({ state, sol::in_place, std::string("C++ exception: ") + e.what() });
                }
            } catch (...) {
                results.clear();
                results.push_back({ state, sol::in_place, false });
                results.push_back({ state, sol::in_place, std::string("unknown C++ exception") });
            }
            return results;
        });
    }

    void configureLua(sol::state_view& view, ScriptRefRegistry& cleanups, IDieselGameProfile& profile,
                      SaveGameManager& saveGameManager, const std::string& basePath,
                      std::unordered_set<uint64_t>& parsedStrings, const TempUnitRequest& requestTempUnit) {
        bindings::registerIdstring(view);
        bindings::registerVector3(view);
        bindings::registerPolar(view);
        bindings::registerUtf8(view);
        bindings::registerSystemInfo(view);
        bindings::registerHttpCurl(view);
        bindings::registerApplication(view);
        bindings::registerColor(view);
        bindings::registerRotation(view);
        bindings::registerMRotation(view);
        bindings::registerSteam(view);
        bindings::registerEffectManager(view);
        bindings::registerWorld(view);
        bindings::registerGui(view);
        bindings::registerLightIntensityDB(view);
        bindings::registerUtility(view);
        bindings::registerDB(view);
        bindings::registerTimerManager(view);
        cleanups.add("package-manager", [] {
            if (auto* pm = core::manager::PackageManager::instance()) pm->setPackageLoadedHook({});
            diesel::DieselUnitRegistry::instance()->detachScriptCallbacks();
        });
        bindings::registerLocalizer(view, parsedStrings);
        bindings::registerInput(view);
        bindings::registerPackageManager(view, requestTempUnit);
        bindings::registerMathExtensions(view);
        bindings::registerRenderSettings(view);
        bindings::registerTextureCache(view);
        bindings::registerSoundDevice(view);
        bindings::registerLoadingEnvironment(view);
        bindings::registerSaveGameManager(view, saveGameManager);
        bindings::registerNetwork(view);
        bindings::registerAnimationManager(view);
        bindings::registerSystemFS(view);
        bindings::registerEventManager(view);
        bindings::registerPetrol(view, cleanups);

        view["Global"] = view.create_table();
        view["Global"]["render_debug"] = view.create_table();

        // Drops the cached main lua_State used for animation-coroutine binding.
        cleanups.add("gui", [] { bindings::clearGuiBindingState(); });
        cleanups.add("steam", [] { bindings::clearSteamStubCallbacks(); });
        cleanups.add("world", [] { bindings::clearWorldStubs(); });
        cleanups.add("localizer", [] { bindings::clearLocalizerCallbacks(); });
        cleanups.add("event-manager", [] { bindings::clearEventManagerCallbacks(); });
        cleanups.add("network", [] { bindings::clearNetworkReceivers(); });
        cleanups.add("input", [] { bindings::clearInputTriggers(); });
        setupPaths(view, basePath);
        overrideBuiltins(view);
        profile.registerExtraBindings(view, cleanups);
        makeReflectable(view);
    }

    void loadScript(sol::state_view lua, const std::string& path, const std::string& basePath) {
        std::string bundlePath = diskPathToBundlePath(path, basePath);
        std::string chunkName = "@" + bundlePath + ".lua";
        sol::load_result script = loadFromBundleOrFile(lua, bundlePath, path, chunkName);
        if (!script.valid()) {
            sol::error err = script;
            std::cerr << "Error loading Lua file: " << err.what() << std::endl;
            return;
        }

        sol::protected_function_result result = script();
        if (!result.valid()) {
            sol::error err = result;
            sol::function traceback = lua["debug"]["traceback"];
            std::string stacktrace = traceback(err.what());
            std::cerr << "Lua error:\n" << stacktrace << std::endl;
        }
    }

    namespace {
        // Cross-Lua-state deep copy: copy the value at src[srcIdx] onto the top of dst. Tables are
        // copied recursively with cycle detection (src table pointer -> dst registry ref).
        // Functions/userdata/threads are skipped (nil) — Diesel's exec only carries the Global DATA
        // table across states. Lua 5.1 / LuaJIT C API.
        void crossCopyValue(lua_State* src, int srcIdx, lua_State* dst,
                            std::unordered_map<const void*, int>& seen);

        // Does the table (transitively) hold any function value? Such tables are "live objects" —
        // in Diesel these are userdata that exec re-boxes into the new state (the original engine case 7);
        // ours are Lua method-table stubs (e.g. SoundDevice:create_source). Functions can't cross
        // states, so we DON'T carry these tables — the owning manager re-creates them in the fresh
        // state (its `if not Global.x then x = ... end` guard then fires because we left x nil).
        bool tableHasFunc(lua_State* L, int idx, std::unordered_set<const void*>& seen) {
            const int abs = idx > 0 ? idx : lua_gettop(L) + idx + 1;
            if (!seen.insert(lua_topointer(L, abs)).second) return false; // cycle
            if (!lua_checkstack(L, 3)) return true;                       // too deep — treat as live
            lua_pushnil(L);
            while (lua_next(L, abs)) {
                const int vt = lua_type(L, -1);
                if (vt == LUA_TFUNCTION || (vt == LUA_TTABLE && tableHasFunc(L, -1, seen))) {
                    lua_pop(L, 2); // value + key
                    return true;
                }
                lua_pop(L, 1); // value, keep key
            }
            return false;
        }

        void crossCopyTable(lua_State* src, int srcAbs, lua_State* dst,
                            std::unordered_map<const void*, int>& seen) {
            const void* ptr = lua_topointer(src, srcAbs);
            auto it = seen.find(ptr);
            if (it != seen.end()) { lua_rawgeti(dst, LUA_REGISTRYINDEX, it->second); return; }

            lua_newtable(dst);
            lua_pushvalue(dst, -1);
            const int ref = luaL_ref(dst, LUA_REGISTRYINDEX); // alias for cycle reuse
            seen[ptr] = ref;

            lua_pushnil(src);
            while (lua_next(src, srcAbs)) {
                // src stack: key at -2, value at -1
                if (lua_checkstack(dst, 4)) {
                    crossCopyValue(src, lua_gettop(src) - 1, dst, seen); // key
                    crossCopyValue(src, lua_gettop(src),     dst, seen); // value
                    lua_rawset(dst, -3);
                }
                lua_pop(src, 1); // pop value, keep key for next iteration
            }
        }

        void crossCopyValue(lua_State* src, int srcIdx, lua_State* dst,
                            std::unordered_map<const void*, int>& seen) {
            const int abs = srcIdx > 0 ? srcIdx : lua_gettop(src) + srcIdx + 1;
            switch (lua_type(src, abs)) {
                case LUA_TNIL:     lua_pushnil(dst); break;
                case LUA_TBOOLEAN: lua_pushboolean(dst, lua_toboolean(src, abs)); break;
                case LUA_TNUMBER:  lua_pushnumber(dst, lua_tonumber(src, abs)); break;
                case LUA_TSTRING: {
                    size_t len = 0;
                    const char* s = lua_tolstring(src, abs, &len);
                    lua_pushlstring(dst, s, len);
                    break;
                }
                case LUA_TTABLE: {
                    std::unordered_set<const void*> fseen;
                    if (tableHasFunc(src, abs, fseen)) { lua_pushnil(dst); break; } // live-object stub
                    crossCopyTable(src, abs, dst, seen);
                    break;
                }
                case LUA_TUSERDATA: {
                    // Value-type usertypes (Idstring/Vector3/Quaternion) are pure DATA and must
                    // survive the exec state swap: the original re-boxes such userdata into the new
                    // state (the original engine case 7). Skipping them nils e.g. outfit_assets' Idstring
                    // `name` fields, which later crashes dynamicresourcemanager on unload. Live
                    // objects (GameObject*, etc.) aren't recognized here and fall through to nil, matching
                    // the original's LABEL_20.
                    sol::stack_object o(src, abs);
                    if      (o.is<core::Idstring>())         sol::stack::push(dst, o.as<core::Idstring>());
                    else if (o.is<core::math::Vector3>())    sol::stack::push(dst, o.as<core::math::Vector3>());
                    else if (o.is<core::math::Quaternion>()) sol::stack::push(dst, o.as<core::math::Quaternion>());
                    // NetworkPeer:save stores the peer's connection as data.rpc; NetworkPeer:load
                    // reads it back in the new state. Without it a client's host peer had rpc=nil after
                    // loading a level, and the first send_to_host (an alert from a level sequence)
                    // aborted init.
                    else if (o.is<bindings::RpcConnection>()) sol::stack::push(dst, o.as<bindings::RpcConnection>());
                    // Global._global_light is created by the environment feeder in the menu state and
                    // read by LightningEffect after the setup swap; re-box the shared handle so the
                    // new state keeps the Light methods (color/set_color/link/alive).
                    else if (o.is<world::Light*>()) sol::stack::push(dst, o.as<std::shared_ptr<world::Light>>());
                    else                                     lua_pushnil(dst);
                    break;
                }
                default:           lua_pushnil(dst); break; // function/lightuserdata/thread
            }
        }

    }

    // Deep-copy the global `Global` table from `from` to `to`.
    void carryGlobal(lua_State* from, lua_State* to) {
        lua_getfield(from, LUA_GLOBALSINDEX, "Global");
        if (lua_istable(from, -1)) {
            std::unordered_map<const void*, int> seen;
            // Copy the Global root unconditionally (crossCopyTable, not crossCopyValue) so its
            // data members survive; per-value, function-bearing sub-tables are still skipped.
            crossCopyTable(from, lua_gettop(from), to, seen);
            lua_setfield(to, LUA_GLOBALSINDEX, "Global");
            for (auto& [p, ref] : seen) luaL_unref(to, LUA_REGISTRYINDEX, ref);
        }
        lua_pop(from, 1);
    }
}
