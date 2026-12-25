#pragma once
#include <sol/sol.hpp>
#include <cstdint>
#include <string>

namespace scripting::bindings {
    void registerEventManager(sol::state_view& lua);
    void clearEventManagerCallbacks();

    // Native "net_save_received" event: listeners get (Idstring event, data). Per world-sync chunk
    // data = {index, total} (index >= 1); on the host, a peer's SaveGameReceived gives
    // {ip_address} only (index < 0).
    void triggerNetSaveReceived(lua_State* L, int index, int total, const std::string& ipAddress);

    // Native "net_save_loaded" event (tail): fired once a world-sync transfer completes,
    // whether or not applying it succeeded. data = {server = <rpc handle of the server>}.
    void triggerNetSaveLoaded(lua_State* L, uint64_t serverId);
}
