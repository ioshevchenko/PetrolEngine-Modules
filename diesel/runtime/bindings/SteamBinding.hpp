#pragma once
#include <sol/sol.hpp>

#include <functional>
#include <string>

namespace scripting::bindings {
    void registerSteam(sol::state_view& lua);
    void clearSteamStubCallbacks();
    // Fires queued Steam stub completion callbacks; call once per frame while Lua is live.
    void drainSteamDeferredCallbacks();
    // Base tree without the Steam backend: queue a stub completion callback for the next pump.
    void deferSteamCallback(std::function<void()> fn);
#ifndef PETROL_ENABLE_STEAM
    // Minimal Steam user handle used by Distribution wrappers when no Steam backend exists.
    sol::table makeSteamStubUser(sol::state_view lua, const std::string& id);
#endif
}
