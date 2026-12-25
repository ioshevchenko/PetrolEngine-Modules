#ifndef PETROLENGINE_STEAM_HPP
#define PETROLENGINE_STEAM_HPP
#include <functional>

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

#include "core/Singleton.hpp"
#include "SteamLobby.hpp"
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace network {
    // Steam:request_listener(join_request, server_request) in the matchmaking Lua:
    //  - join_request(lobbyId, friendId): user clicked "Join Game" on a friend in
    //    the Steam friends list / overlay while the game is running.
    //  - server_request(ip, password): a dedicated-server join was requested.
    using JoinRequestCallback   = std::function<void(const std::string& lobbyId, const std::string& friendId)>;
    using ServerRequestCallback = std::function<void(const std::string& ip, const std::string& password)>;

    // Steam auth-session ticket verification (NetworkPeer:on_verify_ticket(success, reason)).
    using TicketVerifyCallback  = std::function<void(bool success, const std::string& reason)>;

    // Fired once a friend's avatar image has finished loading (Steam:friend_avatar async path).
    using AvatarReadyCallback   = std::function<void()>;

    class Steam : public core::Singleton<Steam> {
    public:
        struct AuthBackend {
            std::function<HAuthTicket(void*, int, uint32*, uint64)> create;
            std::function<EBeginAuthSessionResult(uint64, const std::string&)> begin;
            std::function<void(uint64)> end;
            std::function<void(HAuthTicket)> cancel;
        };
        enum class EmptyTicketPolicy { Reject, CapturedOptional };
    private:
        AuthBackend mAuthBackend;
        bool mInjectedAuth = false;
        bool mOwnsApi = false;
        bool m_initialized = false;
        std::function<void(bool)> m_overlayListener;

        JoinRequestCallback   m_joinRequestCb;
        ServerRequestCallback m_serverRequestCb;

        SteamLobby m_lobby;
        SteamLobbyCreationHandler m_createHandler;
        SteamLobbyJoinHandler m_joinHandler;

        // accountId(SteamID64) -> outstanding auth ticket handle / pending verify callback.
        std::unordered_map<uint64, HAuthTicket>        m_authTickets;
        std::unordered_map<uint64, TicketVerifyCallback> m_ticketVerifyCbs;
        std::unordered_set<uint64> m_authSessions;
        std::unordered_map<uint64, EResult> m_ticketStatus;
        std::function<void(uint64, bool)> m_ticketReadyCb;

        // friendId -> callbacks waiting on AvatarImageLoaded_t for that user.
        std::unordered_multimap<uint64, AvatarReadyCallback> m_avatarCbs;

        STEAM_CALLBACK(Steam, OnGameOverlayActivated, GameOverlayActivated_t);
        STEAM_CALLBACK(Steam, OnGameLobbyJoinRequested, GameLobbyJoinRequested_t);
        STEAM_CALLBACK(Steam, OnGameRichPresenceJoinRequested, GameRichPresenceJoinRequested_t);
        STEAM_CALLBACK(Steam, OnValidateAuthTicketResponse, ValidateAuthTicketResponse_t);
        // Fires after GetAuthSessionTicket finishes backend registration. If our dev process
        // can't make a backend-valid ticket, m_eResult != k_EResultOK here — the smoking gun for
        // a process/launch-context problem (vs a Steam-launched payday2.exe).
        STEAM_CALLBACK(Steam, OnGetAuthSessionTicketResponse, GetAuthSessionTicketResponse_t);
        STEAM_CALLBACK(Steam, OnAvatarImageLoaded, AvatarImageLoaded_t);

    public:
        Steam();
        explicit Steam(AuthBackend backend);
        void receiveAuthValidation(uint64 accountId, EAuthSessionResponse response);
        void receiveTicketRegistration(HAuthTicket handle, EResult result);
        void ticketReadyCallback(std::function<void(uint64, bool)> cb) { m_ticketReadyCb = std::move(cb); }
        EResult ticketStatus(uint64 accountId) const;
        bool hasAuthSession(uint64 accountId) const { return m_authSessions.contains(accountId); }

        void runCallbacks();

        bool isProductOwned(AppId_t appId);

        // Steam's configured game language ("russian", "english", ...) via ISteamApps.
        [[nodiscard]] std::string gameLanguage() const;

        [[nodiscard]] bool isInitialized() const;

        [[nodiscard]] CSteamID userId() const;

        EUserHasLicenseForAppResult isUserInSource(CSteamID steamID, AppId_t appID);

        void setOverlayListener(std::function<void(bool)> cb);
        void setJoinRequestListener(JoinRequestCallback joinCb, ServerRequestCallback serverCb);
        [[nodiscard]] bool isOverlayEnabled() const;
        bool activateOverlay(const std::string& dialog);
        void activateOverlayToWebPage(const std::string& url);
        void activateOverlayToStore(AppId_t appID, EOverlayToStoreFlag flag);

        void createLobby(LobbyCallback cb, int maxMembers = 4, int lobbyType = k_ELobbyTypeFriendsOnly);
        void joinLobby(const std::string& lobbyIdStr, LobbyCallback cb);
        SteamLobby* lobby() { return &m_lobby; }

        // Steam auth-session tickets (Steam:create_ticket/begin_ticket_session/end_ticket_session/
        // destroy_ticket). accountId = the remote peer that verifies the ticket (BeginAuthSession);
        // selfId = the local user's own SteamID64 (currently informational/logging only).
        std::string createTicket(uint64 accountId);
        bool beginTicketSession(uint64 accountId, const std::string& ticket, TicketVerifyCallback cb,
            EmptyTicketPolicy emptyPolicy = EmptyTicketPolicy::CapturedOptional);
        void endTicketSession(uint64 accountId);
        void destroyTicket(uint64 accountId);
        void changeTicketCallback(uint64 accountId, TicketVerifyCallback cb);
        // Steam avatar image handle for `friendId` at size (0=small,1=medium,2=large), or 0 if
        // not yet cached — in which case Steam loads it asynchronously and `onReady` (if set) runs
        // once AvatarImageLoaded_t fires for that user. Re-query the handle inside onReady.
        int avatarHandle(uint64 friendId, int size, AvatarReadyCallback onReady);

        void clearAuthCallbacks(); // drop sol-backed verify callbacks before Lua shutdown
        void clearAvatarCallbacks(); // drop pending avatar callbacks before Lua shutdown
        // Drop every Lua-backed callback (lobby create/join, listeners, overlay, auth) before
        // the Lua state is destroyed, so no ~protected_function unrefs a dead lua_State at shutdown.
        void detachScriptCallbacks();
        // End every open auth session and cancel every created ticket (on leave/disconnect), so
        // a re-join starts from clean Steam auth state instead of stale sessions/tickets.
        void endAllAuthSessions();

        ~Steam();
    };
}

#endif
