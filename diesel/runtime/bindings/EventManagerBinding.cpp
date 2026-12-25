#include "EventManagerBinding.hpp"
#include "NetworkBinding.hpp"
#include "ScriptCallbackBinding.hpp"
#include "core/EventManager.hpp"
#include "core/Idstring.hpp"

#include <cstdio>
#include <unordered_map>

namespace scripting::bindings {

    static core::EventManager s_eventManager;

    // The Lua function behind each listener id, so native events that carry data can call it with
    // arguments (core::EventManager callbacks take none). Both entry points are registry-owned
    // handles; the listener map never stores a sol reference.
    struct LuaListener {
        uint64_t eventHash = 0;
        scripting::ScriptCallback<void()> onEvent;
        scripting::ScriptCallback<void(core::Idstring, sol::table)> onData;
    };
    static std::unordered_map<uint32_t, LuaListener> s_luaListeners;

    static uint64_t eventHashOf(const sol::object& eventId) {
        if (eventId.is<core::Idstring>()) return eventId.as<core::Idstring>().hash();
        if (eventId.is<std::string>())    return core::Idstring(eventId.as<std::string>()).hash();
        return 0;
    }

    void clearEventManagerCallbacks() {
        s_eventManager.reset();
        s_luaListeners.clear();
    }

    void triggerNetSaveReceived(lua_State* L, int index, int total, const std::string& ipAddress) {
        static const uint64_t kEvent = core::Idstring("net_save_received").hash();
        sol::state_view lua(L);
        sol::table data = lua.create_table();
        if (index >= 0) {
            data["index"] = index;
            data["total"] = total;
        }
        if (!ipAddress.empty()) data["ip_address"] = ipAddress;
        // Copy first: a listener may unregister itself (the session tears down on completion).
        std::vector<scripting::ScriptCallback<void(core::Idstring, sol::table)>> fns;
        for (const auto& [id, l] : s_luaListeners)
            if (l.eventHash == kEvent) fns.push_back(l.onData);
        for (const auto& f : fns)
            f(core::Idstring("net_save_received"), data);
    }

    void triggerNetSaveLoaded(lua_State* L, uint64_t serverId) {
        static const uint64_t kEvent = core::Idstring("net_save_loaded").hash();
        sol::state_view lua(L);
        sol::table data = lua.create_table();
        RpcConnection server; server.remoteId = serverId;
        data["server"] = server;
        std::vector<scripting::ScriptCallback<void(core::Idstring, sol::table)>> fns;
        for (const auto& [id, l] : s_luaListeners)
            if (l.eventHash == kEvent) fns.push_back(l.onData);
        for (const auto& f : fns)
            f(core::Idstring("net_save_loaded"), data);
    }

    void registerEventManager(sol::state_view& lua) {
        lua.new_usertype<core::EventManager>(
            "EventManager_",
            sol::no_constructor,
            "register_listener", [](core::EventManager& em, sol::object eventId, sol::object cb,
                                    sol::variadic_args, sol::this_state ts) -> uint32_t {
                const uint64_t hash = eventHashOf(eventId);
                if (cb.get_type() == sol::type::function) {
                    auto fn = cb.as<sol::protected_function>();
                    auto onEvent = ownScriptCallback<void()>(ts, [fn]() {
                        auto r = fn();
                        if (!r.valid()) {
                            sol::error e = r;
                            std::printf("[EventManager] listener error: %s\n", e.what());
                        }
                    });
                    auto onData = ownScriptCallback<void(core::Idstring, sol::table)>(ts,
                        [fn](core::Idstring name, sol::table data) {
                            auto r = fn(name, data);
                            if (!r.valid()) {
                                sol::error e = r;
                                std::printf("[EventManager] %s listener error: %s\n",
                                            name.tostring().c_str(), e.what());
                            }
                        });
                    const uint32_t id = em.registerListener(hash, [onEvent]() { onEvent(); });
                    s_luaListeners[id] = LuaListener{hash, onEvent, onData};
                    return id;
                }
                return 0;
            },
            "unregister_listener", [](core::EventManager& em, sol::object id) {
                if (id.is<uint32_t>()) {
                    em.unregisterListener(id.as<uint32_t>());
                    s_luaListeners.erase(id.as<uint32_t>());
                }
            },
            "trigger_event", [](core::EventManager& em, sol::object eventId, sol::variadic_args) {
                em.triggerEvent(eventHashOf(eventId));
            },
            "reset", [](core::EventManager& em) {
                em.reset();
                s_luaListeners.clear();
            }
        );

        lua["EventManager"] = &s_eventManager;
    }

}
