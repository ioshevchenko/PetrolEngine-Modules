#pragma once
#include <sol/sol.hpp>
#include <cstdint>
#include <cstdio>
#include <string>

namespace scripting::bindings::steamapi {

    // The Steam overlay only ever opens because someone asked it to, and every request comes from
    // the shipped Lua — so a C++-side log can say WHAT was requested but never WHY. Printing the Lua
    // traceback at the binding names the script and line responsible. Shared by every overlay entry
    // point (Steam:, Distribution:, and the per-user object) so no path can request the overlay
    // without leaving a trace.
    inline void logOverlayCaller(lua_State* L, const char* what, const std::string& arg) {
        std::printf("[steam] overlay request: %s(\"%s\")\n", what, arg.c_str());
        if (!L) return;
        luaL_traceback(L, L, nullptr, 1);
        if (const char* tb = lua_tostring(L, -1)) std::printf("%s\n", tb);
        lua_pop(L, 1);
    }

    // Lightweight read-only handle to a lobby found by LobbyBrowser (CrimeNet game list).
    // Shared between SteamBinding.cpp (where the "BrowserLobby" usertype is registered and
    // LobbyBrowser::lobbies() builds these) and makeUser (whose friend:lobby() method returns one).
    struct BrowserLobby { uint64_t id = 0; };

    // Build the per-user Lua object (id/tostring/name/state/rich_presence/playing_this/
    // playing_id/lobby/invite/open_overlay) for a SteamID64. Identical to the object
    // SteamBinding used to build inline; shared by Steam: and Distribution:.
    sol::object makeUser(sol::state_view lua, uint64_t id);

}
