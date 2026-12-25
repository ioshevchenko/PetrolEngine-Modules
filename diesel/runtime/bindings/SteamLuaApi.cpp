#include "SteamLuaApi.hpp"
#include "Steam.hpp"
#include "core/Idstring.hpp"
#include <string>

namespace scripting::bindings::steamapi {

    // Lua passes account ids as SteamID64 strings. Local copy of SteamBinding.cpp's toSteamId
    // (kept file-local to avoid coupling makeUser to SteamBinding's translation unit).
    static uint64 toSteamId(const sol::object& o) {
        if (o.is<std::string>()) { try { return std::stoull(o.as<std::string>()); } catch (...) {} }
        if (o.is<double>())      return static_cast<uint64>(o.as<double>());
        return 0;
    }

    // Map Steam EPersonaState -> the strings the matchmaking/friends Lua expects. The index
    // order matches the original binary's friend-state table (referenced from the original engine):
    // 0=offline, 1=online, 2=busy, 3=away, 4=snooze. Higher states (looking_to_trade/play)
    // collapse to "online" — the original table only carried these five.
    static const char* personaStateName(int s) {
        static const char* const kNames[] = { "offline", "online", "busy", "away", "snooze" };
        if (s < 0) return "offline";
        if (s > 4) return "online";
        return kNames[s];
    }

    // Build the Lua handle for a Steam user/friend with the full method set the original friend
    // usertype exposes: id, name, state, rich_presence, playing_this, playing_id,
    // lobby, invite, open_overlay, tostring. Used by both Steam:user(id)/Steam:friends() and
    // Distribution:user_from_id/friends.
    sol::object makeUser(sol::state_view lua, uint64_t id) {
        sol::table u = lua.create_table();
        const CSteamID sid(static_cast<uint64>(id));
        const std::string idStr = std::to_string(id);
        u.set_function("id",       [idStr](sol::object) { return idStr; });
        u.set_function("tostring", [idStr](sol::object) { return idStr; });
        // account_id() -> the 32-bit AccountID half of the SteamID64 (CSteamID::GetAccountID()),
        // distinct from id() (the full 64-bit id as a string). socialhubmanager.lua's fetch_friends
        // calls this on every Steam:friends() entry.
        u.set_function("account_id", [sid](sol::object) -> uint32_t {
            return sid.GetAccountID();
        });
        u.set_function("name", [sid](sol::object) -> std::string {
            if (!SteamFriends()) return "";
            const char* n = SteamFriends()->GetFriendPersonaName(sid);
            return n ? n : "";
        });
        // distributionwrapper.lua calls user:username() (3.0 name); alias of name() above —
        // same GetFriendPersonaName lookup, kept as a separate method so Steam:'s name() is untouched.
        u.set_function("username", [sid](sol::object) -> std::string {
            if (!SteamFriends()) return "";
            const char* n = SteamFriends()->GetFriendPersonaName(sid);
            return n ? n : "";
        });
        u.set_function("state", [sid](sol::object) -> std::string {
            if (!SteamFriends()) return "offline";
            return personaStateName(SteamFriends()->GetFriendPersonaState(sid));
        });
        u.set_function("rich_presence", [sid](sol::object, const std::string& key) -> std::string {
            if (!SteamFriends()) return "";
            const char* v = SteamFriends()->GetFriendRichPresence(sid, key.c_str());
            return v ? v : "";
        });
        u.set_function("playing_this", [sid](sol::object) -> bool {
            if (!SteamFriends() || !SteamUtils()) return false;
            FriendGameInfo_t info{};
            if (!SteamFriends()->GetFriendGamePlayed(sid, &info)) return false;
            return info.m_gameID.AppID() == SteamUtils()->GetAppID();
        });
        // ingame() -> is this friend currently in THIS game (socialhubmanager.lua's fetch_friends
        // picks "ingame" over the generic online/away/busy state when true). Same check as
        // playing_this(), kept as a separate method since 3.0's friend usertype exposes both names.
        u.set_function("ingame", [sid](sol::object) -> bool {
            if (!SteamFriends() || !SteamUtils()) return false;
            FriendGameInfo_t info{};
            if (!SteamFriends()->GetFriendGamePlayed(sid, &info)) return false;
            return info.m_gameID.AppID() == SteamUtils()->GetAppID();
        });
        // type() -> account platform, compared against Idstring("STEAM")/Idstring("EPIC") by
        // socialhubmanager.lua. Every makeUser() is built from a Steamworks SteamID64.
        u.set_function("type", [](sol::object) -> core::Idstring {
            return core::Idstring(std::string("STEAM"));
        });
        u.set_function("playing_id", [sid](sol::object) -> std::string {
            if (!SteamFriends()) return "0";
            FriendGameInfo_t info{};
            if (!SteamFriends()->GetFriendGamePlayed(sid, &info)) return "0";
            return std::to_string(info.m_gameID.AppID());
        });
        // friend:lobby() -> read-only lobby handle (key_value/get_lobby_data) for the lobby the
        // friend is currently in for THIS game, or nil. NetworkMatchMakingSTEAM:_lobby_to_numbers
        // calls :key_value(...) on the result, which BrowserLobby provides.
        u.set_function("lobby", [sid, lua](sol::object) -> sol::object {
            if (!SteamFriends()) return sol::lua_nil;
            FriendGameInfo_t info{};
            if (!SteamFriends()->GetFriendGamePlayed(sid, &info)) return sol::lua_nil;
            if (!info.m_steamIDLobby.IsValid()) return sol::lua_nil;
            BrowserLobby bl; bl.id = info.m_steamIDLobby.ConvertToUint64();
            return sol::make_object(lua, bl);
        });
        // friend:invite(lobby_id) -> Steam "invite to lobby" (the original engine takes the lobby id).
        u.set_function("invite", [sid](sol::object, sol::object lobbyObj) {
            if (!SteamMatchmaking()) return;
            const uint64 lobby = toSteamId(lobbyObj);
            if (lobby) SteamMatchmaking()->InviteUserToLobby(CSteamID(lobby), sid);
        });
        u.set_function("open_overlay", [sid](sol::this_state ts, sol::object,
                                            sol::optional<std::string> type) {
            if (!SteamFriends()) return;
            const char* dialog = type ? type->c_str() : "steamid";
            logOverlayCaller(ts.lua_state(), "user:open_overlay", dialog);
            SteamFriends()->ActivateGameOverlayToUser(dialog, sid);
        });
        return u;
    }

}
