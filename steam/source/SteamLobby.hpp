#pragma once
#include <functional>
#include <string>
#include <unordered_map>

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable: 4996)
#endif
#include <steam_api.h>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

namespace network {

    using LobbyCallback = std::function<void(bool success, const std::string& lobbyId)>;

    // Matches the original engine's LobbyHandler:setup_callbacks(member, data, chat):
    //  - member status: a single "<userId>:<status>" string (e.g. "765...:left")
    //  - data update:   the lobby id whose metadata changed
    //  - chat message:  sender id + message payload
    using LobbyMemberStatusCallback = std::function<void(const std::string& status)>;
    using LobbyDataUpdateCallback   = std::function<void(uint64 lobbyId)>;
    using LobbyChatMessageCallback  = std::function<void(uint64 userId, const std::string& message)>;

    // Pre-join lobby data query: setup_callback(fn) registers a handler fired when the lobby's
    // metadata arrives (after request_data()), so the matchmaking Lua can inspect a lobby it
    // hasn't joined yet (Steam join-game flow).
    using LobbyDataReadyCallback    = std::function<void()>;

    class SteamLobby {
        CSteamID m_lobbyId;
        std::string m_typeName = "private";

        LobbyMemberStatusCallback m_memberStatusCb;
        LobbyDataUpdateCallback   m_dataUpdateCb;
        LobbyChatMessageCallback  m_chatMsgCb;
        LobbyDataReadyCallback    m_dataReadyCb;

        STEAM_CALLBACK(SteamLobby, OnLobbyDataUpdate, LobbyDataUpdate_t);
        STEAM_CALLBACK(SteamLobby, OnLobbyChatUpdate, LobbyChatUpdate_t);
        STEAM_CALLBACK(SteamLobby, OnLobbyChatMessage, LobbyChatMsg_t);

    public:
        SteamLobby() = default;
        explicit SteamLobby(CSteamID lobbyId);

        void setLobbyId(CSteamID id) { m_lobbyId = id; }
        CSteamID lobbyId() const { return m_lobbyId; }
        bool isValid() const { return m_lobbyId.IsValid() && m_lobbyId.IsLobby(); }

        std::string id() const;
        // Short 6-char join-code derived from the lobby id (see SteamLobby.cpp for the
        // algorithm). Used by the social-hub lobby-code UI.
        std::string lobbyHash() const;
        bool owned() const;
        std::string ownerId() const;

        std::string getLobbyData(const std::string& key) const;
        // Like getLobbyData but returns "value_pending" before metadata has arrived and
        // "value_missing" for an absent key once it has — the sentinels the matchmaking Lua expects.
        std::string keyValue(const std::string& key) const;
        bool setLobbyData(const std::string& key, const std::string& value);
        bool deleteLobbyData(const std::string& key);
        // get_lobby_data() with no key returns the full attribute table.
        std::unordered_map<std::string, std::string> allLobbyData() const;

        bool setMemberData(const std::string& key, const std::string& value);
        std::string getMemberData(uint64 memberId, const std::string& key) const;

        bool setLobbyType(int type);
        // set_lobby_type("public"|"friend"|"private"|"invisible") — engine takes a name.
        bool setLobbyTypeByName(const std::string& name);
        std::string lobbyTypeName() const { return m_typeName; }
        bool setJoinable(bool joinable);
        bool setMemberLimit(int limit);
        int memberLimit() const;

        std::unordered_map<std::string, std::string> lobbyMembers() const;

        // the original engine: SetLobbyType(public) + SetLobbyData("lobby_type"="public")
        void publish();
        // the original engine: only the lobby owner may publish host_id
        bool publish_server_details(const std::string& hostId);

        // Host SteamID for the join handshake. Reads it the way the original get_server_details
        // does — ISteamMatchmaking::GetLobbyGameServer (set by publish_server_details) — falling
        // back to the "host_id" data key, then the Steam lobby owner.
        [[nodiscard]] std::string serverHostId() const;

        bool sendMessage(const std::string& data);
        void leaveLobby();

        void setupCallbacks(LobbyMemberStatusCallback memberCb,
                            LobbyDataUpdateCallback dataCb,
                            LobbyChatMessageCallback chatCb);

        // Pre-join metadata query (Steam join-game / inspect a foreign lobby).
        void setupDataCallback(LobbyDataReadyCallback cb);
        void requestData();

        // Drop all Lua-backed callbacks before the Lua state is torn down.
        void clearCallbacks();
    };

    class SteamLobbyCreationHandler {
        CCallResult<SteamLobbyCreationHandler, LobbyCreated_t> m_callResult;
        LobbyCallback m_callback;
        SteamLobby* m_target = nullptr;

        void OnLobbyCreated(LobbyCreated_t* result, bool ioFailure);

    public:
        void createLobby(SteamLobby* target, int lobbyType, int maxMembers, LobbyCallback cb);
        // Drop the Lua-backed callback before the Lua state is torn down.
        void clearCallback() { m_callback = nullptr; }
    };

    class SteamLobbyJoinHandler {
        CCallResult<SteamLobbyJoinHandler, LobbyEnter_t> m_callResult;
        LobbyCallback m_callback;
        SteamLobby* m_target = nullptr;

        void OnLobbyJoined(LobbyEnter_t* result, bool ioFailure);

    public:
        void joinLobby(SteamLobby* target, const std::string& lobbyIdStr, LobbyCallback cb);
        // Drop the Lua-backed callback before the Lua state is torn down.
        void clearCallback() { m_callback = nullptr; }
    };

}
