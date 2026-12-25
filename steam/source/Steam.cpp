#include "Steam.hpp"
#include <cstdio>
#include <vector>
#include <limits>
#include "SAHandler.hpp"
#include "InventoryHandler.hpp"

namespace network {
    Steam::Steam() {
        // The petrol_steam module may have already initialised Steamworks for language/discovery.
        // SteamUser() is null before SteamAPI_Init(), so use it to detect an existing context and
        // avoid a second init/shutdown cycle. In that case the module keeps ownership of shutdown.
        if (SteamUser() != nullptr) {
            m_initialized = true;
            mOwnsApi = false;
        } else {
            m_initialized = SteamAPI_Init();
            mOwnsApi = m_initialized;
        }
        // Lifecycle logging, not a temporary probe: SteamAPI_Init/Shutdown re-registers the app with
        // the client and re-hooks the overlay, so a second cycle is always worth noticing. The
        // counter makes an unintended re-initialisation obvious instead of merely suspected.
        static int inits = 0;
        std::printf("[steam] SteamAPI_Init -> %s (init #%d%s)\n",
                    m_initialized ? "ok" : "FAILED", ++inits,
                    mOwnsApi ? "" : (m_initialized ? ", external" : ""));
    }

    Steam::Steam(AuthBackend backend) : mAuthBackend(std::move(backend)), mInjectedAuth(true) {}

    void Steam::runCallbacks() {
        if (m_initialized) SteamAPI_RunCallbacks();
    }

    std::string Steam::gameLanguage() const {
        if (!SteamApps()) return std::string();
        const char* lang = SteamApps()->GetCurrentGameLanguage();
        return lang ? std::string(lang) : std::string();
    }

    bool Steam::isProductOwned(AppId_t appId) {
        if (!SteamApps()) return false;
        return SteamApps()->BIsDlcInstalled(appId);
    }

    bool Steam::isInitialized() const {
        return m_initialized;
    }

    CSteamID Steam::userId() const {
        if (!SteamUser())
            return CSteamID();

        return SteamUser()->GetSteamID();
    }

    EUserHasLicenseForAppResult Steam::isUserInSource(CSteamID steamID, AppId_t appID) {
        if (!SteamUser())
            return k_EUserHasLicenseResultNoAuth;

        return SteamUser()->UserHasLicenseForApp(steamID, appID);
    }

    void Steam::setOverlayListener(std::function<void(bool)> cb) {
        m_overlayListener = std::move(cb);
    }

    bool Steam::isOverlayEnabled() const {
        if (!SteamUtils()) return false;
        return SteamUtils()->IsOverlayEnabled();
    }

    bool Steam::activateOverlay(const std::string& dialog) {
        if (!SteamFriends()) return false;
        // This is the fallback branch of the Lua overlay bindings: anything that is not "url" or
        // "store" lands here as a dialog NAME. An empty name is not a dialog — Steam reads it as
        // "just open the overlay", which is how the overlay ends up appearing unasked. And when our
        // process has no overlay hook (launched from an IDE rather than through Steam), the client
        // shows it in whichever game IS hooked, i.e. in a completely different game.
        if (dialog.empty()) {
            std::printf("[steam] overlay_activate with an empty dialog name — ignored\n");
            return false;
        }
        std::printf("[steam] ActivateGameOverlay(\"%s\")\n", dialog.c_str());
        SteamFriends()->ActivateGameOverlay(dialog.c_str());
        return true;
    }

    void Steam::activateOverlayToWebPage(const std::string& url) {
        if (!SteamFriends()) return;
        std::printf("[steam] ActivateGameOverlayToWebPage(\"%s\")\n", url.c_str());
        SteamFriends()->ActivateGameOverlayToWebPage(url.c_str());
    }

    void Steam::activateOverlayToStore(AppId_t appID, EOverlayToStoreFlag flag) {
        if (!SteamFriends()) return;
        std::printf("[steam] ActivateGameOverlayToStore(%u)\n", static_cast<unsigned>(appID));
        SteamFriends()->ActivateGameOverlayToStore(appID, flag);
    }

    void Steam::OnGameOverlayActivated(GameOverlayActivated_t* pCallback) {
        auto cb = m_overlayListener;
        if (pCallback && cb) {
            cb(pCallback->m_bActive);
        }
    }

    void Steam::setJoinRequestListener(JoinRequestCallback joinCb, ServerRequestCallback serverCb) {
        m_joinRequestCb = std::move(joinCb);
        m_serverRequestCb = std::move(serverCb);
    }

    // Fired when the user clicks "Join Game" on a friend (who is in a lobby) in the
    // Steam friends list or in-game overlay while we're already running.
    void Steam::OnGameLobbyJoinRequested(GameLobbyJoinRequested_t* pCallback) {
        auto cb = m_joinRequestCb;
        if (!pCallback || !cb) return;
        cb(std::to_string(pCallback->m_steamIDLobby.ConvertToUint64()),
                        std::to_string(pCallback->m_steamIDFriend.ConvertToUint64()));
    }

    // Fired when joining via a rich-presence "connect" string (e.g. "+connect_lobby <id>").
    // The matchmaking Lua's connect string carries the lobby id as the token after the flag.
    void Steam::OnGameRichPresenceJoinRequested(GameRichPresenceJoinRequested_t* pCallback) {
        auto cb = m_joinRequestCb;
        if (!pCallback || !cb) return;

        std::string connect = pCallback->m_rgchConnect;
        std::string lobbyId;
        const std::string flag = "+connect_lobby";
        size_t pos = connect.find(flag);
        if (pos != std::string::npos) {
            size_t start = connect.find_first_not_of(" ", pos + flag.size());
            if (start != std::string::npos) {
                size_t end = connect.find(' ', start);
                lobbyId = connect.substr(start, end == std::string::npos ? std::string::npos : end - start);
            }
        }
        if (lobbyId.empty()) return;

        cb(lobbyId, std::to_string(pCallback->m_steamIDFriend.ConvertToUint64()));
    }

    void Steam::createLobby(LobbyCallback cb, int maxMembers, int lobbyType) {
        m_createHandler.createLobby(&m_lobby, lobbyType, maxMembers, std::move(cb));
    }

    void Steam::joinLobby(const std::string& lobbyIdStr, LobbyCallback cb) {
        m_joinHandler.joinLobby(&m_lobby, lobbyIdStr, std::move(cb));
    }

    std::string Steam::createTicket(uint64 accountId) {
        if (!CSteamID(accountId).IsValid() || (!mInjectedAuth && !SteamUser())) return "";
        uint8 buf[4096];
        uint32 len = 0;
        // The SteamNetworkingIdentity is the peer that will VERIFY the ticket (`accountId`, also
        // the key the HAuthTicket is stored under for cancellation). The verifier identity is
        // constructed with a 4096-byte ticket buffer.
        SteamNetworkingIdentity identity;
        identity.Clear();
        identity.SetSteamID(CSteamID(accountId));
        HAuthTicket h = mInjectedAuth ? mAuthBackend.create ? mAuthBackend.create(buf, sizeof(buf), &len, accountId) : k_HAuthTicketInvalid
            : SteamUser()->GetAuthSessionTicket(buf, sizeof(buf), &len, &identity);
        if (h == k_HAuthTicketInvalid || len == 0 || len > sizeof(buf)) {
            if (h != k_HAuthTicketInvalid) {
                if (mInjectedAuth) { if (mAuthBackend.cancel) mAuthBackend.cancel(h); }
                else SteamUser()->CancelAuthTicket(h);
            }
            return {};
        }
        destroyTicket(accountId);
        m_authTickets[accountId] = h;
        m_ticketStatus[accountId] = k_EResultPending;
        std::printf("[auth] create_ticket for verifier=%llu len=%u\n", (unsigned long long)accountId, len);
        return std::string(reinterpret_cast<char*>(buf), len);
    }

    bool Steam::beginTicketSession(uint64 accountId, const std::string& ticket, TicketVerifyCallback cb, EmptyTicketPolicy emptyPolicy) {
        if (!CSteamID(accountId).IsValid() || ticket.size() > std::numeric_limits<int>::max() || (!mInjectedAuth && !SteamUser())) return false;
        // The 2026-09-25 game build's vanilla host answers request_join_steam with
        // request_join_auth(OK, "") — an EMPTY ticket on the wire (bytes `01 00 00`), and vanilla
        // clients still join, so an empty ticket means "no Steam ticket check for this peer" (the
        // 3.0 Lua already sends "" whenever _need_steam_ticket is false). Treat it as a
        // successful verification instead of handing Steam a zero-length ticket, which it rejects
        // (k_EBeginAuthSessionResultInvalidTicket → AUTH_HOST_FAILED). Newer-build behavior for
        // this case is not implemented yet.
        if (ticket.empty() && emptyPolicy == EmptyTicketPolicy::CapturedOptional) {
            std::printf("[auth] begin_ticket_session owner=%llu: empty ticket, no check required\n",
                        (unsigned long long)accountId);
            if (cb) cb(true, "");
            return true;
        }
        if (ticket.empty() || m_authSessions.contains(accountId)) return false;
        const uint64 myId = !mInjectedAuth && SteamUser() ? SteamUser()->GetSteamID().ConvertToUint64() : 0;
        EBeginAuthSessionResult r = mInjectedAuth ? mAuthBackend.begin ? mAuthBackend.begin(accountId, ticket) : k_EBeginAuthSessionResultInvalidTicket
            : SteamUser()->BeginAuthSession(ticket.data(), static_cast<int>(ticket.size()), CSteamID(accountId));
        std::printf("[auth] begin_ticket_session ticket_owner=%llu my_id=%llu ticket_len=%zu result=%d\n",
                    (unsigned long long)accountId, (unsigned long long)myId, ticket.size(), (int)r);

        // The documented real-world cause of reason 10 is a network route/identity mismatch.
        // Log how our P2P session to the host is actually routed — if it's going over an SDR
        // relay (or has no direct route) while the official client connects directly, Steam sees
        // a different network identity for our connection and rejects the identity-bound ticket.
        if (!mInjectedAuth && SteamNetworking()) {
            P2PSessionState_t st{};
            if (SteamNetworking()->GetP2PSessionState(CSteamID(accountId), &st)) {
                const uint32 ip = st.m_nRemoteIP;
                std::printf("[auth] P2P session to %llu: active=%d connecting=%d relay=%d "
                            "remoteIP=%u.%u.%u.%u:%u error=%d\n",
                            (unsigned long long)accountId, st.m_bConnectionActive, st.m_bConnecting,
                            st.m_bUsingRelay, (ip >> 24) & 0xFF, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF,
                            ip & 0xFF, st.m_nRemotePort, st.m_eP2PSessionError);
            } else {
                std::printf("[auth] P2P session to %llu: NONE (no session state!)\n",
                            (unsigned long long)accountId);
            }
        }
        if (r == k_EBeginAuthSessionResultOK) {
            m_authSessions.insert(accountId);
            m_ticketVerifyCbs[accountId] = std::move(cb);
        }
        return r == k_EBeginAuthSessionResultOK;
    }

    void Steam::endTicketSession(uint64 accountId) {
        if (m_authSessions.erase(accountId)) {
            if (mInjectedAuth) { if (mAuthBackend.end) mAuthBackend.end(accountId); }
            else if (SteamUser()) SteamUser()->EndAuthSession(CSteamID(accountId));
        }
        m_ticketVerifyCbs.erase(accountId);
    }

    void Steam::destroyTicket(uint64 accountId) {
        auto it = m_authTickets.find(accountId);
        if (it != m_authTickets.end()) {
            const auto handle = it->second;
            m_authTickets.erase(it);
            m_ticketStatus.erase(accountId);
            if (mInjectedAuth) { if (mAuthBackend.cancel) mAuthBackend.cancel(handle); }
            else if (SteamUser()) SteamUser()->CancelAuthTicket(handle);
        }
    }

    void Steam::changeTicketCallback(uint64 accountId, TicketVerifyCallback cb) {
        if (m_authSessions.contains(accountId)) m_ticketVerifyCbs[accountId] = std::move(cb);
    }

    void Steam::OnValidateAuthTicketResponse(ValidateAuthTicketResponse_t* cb) {
        if (cb) receiveAuthValidation(cb->m_SteamID.ConvertToUint64(), cb->m_eAuthSessionResponse);
    }

    void Steam::receiveAuthValidation(uint64 id, EAuthSessionResponse resp) {
        if (!m_authSessions.contains(id)) return;
        auto it = m_ticketVerifyCbs.find(id);
        if (it == m_ticketVerifyCbs.end() || !it->second) {
            std::printf("[auth] validate response peer=%llu resp=%d (no callback)\n",
                        (unsigned long long)id, (int)resp);
            return;
        }
        // Report a completed Steam validation; only OK authenticates the peer.
        static const char* const kReason[] = {
            "success", "not_connected", "no_license", "vac_banned", "already_loggedin",
            "vac_timeout", "ticket_canceled", "ticket_used", "ticket_invalid",
            "publisher_banned", "ticket_identity_failure",
        };
        const int r = static_cast<int>(resp);
        if (r < 0 || r > 10) {
            auto f = it->second;
            f(false, "unknown_auth_response");
            return;
        }
        const bool ok = (resp == k_EAuthSessionResponseOK);
        std::printf("[auth] validate response peer=%llu resp=%d -> %s (%s)\n",
                    (unsigned long long)id, r, ok ? "ok" : "fail", kReason[r]);
        auto f = it->second;
        f(ok, kReason[r]);
    }

    void Steam::OnGetAuthSessionTicketResponse(GetAuthSessionTicketResponse_t* cb) {
        if (!cb) return;
        // m_eResult == k_EResultOK (1) means Steam registered the ticket on the backend.
        std::printf("[auth] GetAuthSessionTicketResponse handle=%u result=%d (1==OK)\n",
                    cb->m_hAuthTicket, static_cast<int>(cb->m_eResult));
        receiveTicketRegistration(cb->m_hAuthTicket, cb->m_eResult);
    }

    EResult Steam::ticketStatus(uint64 accountId) const {
        const auto it = m_ticketStatus.find(accountId);
        return it == m_ticketStatus.end() ? k_EResultNone : it->second;
    }

    void Steam::receiveTicketRegistration(HAuthTicket handle, EResult result) {
        uint64 peer = 0;
        for (const auto& [id, ticket] : m_authTickets) if (ticket == handle) { peer = id; break; }
        if (!peer) return;
        if (result != k_EResultOK) destroyTicket(peer);
        m_ticketStatus[peer] = result;
        auto cb = m_ticketReadyCb;
        if (cb) cb(peer, result == k_EResultOK);
    }

    int Steam::avatarHandle(uint64 friendId, int size, AvatarReadyCallback onReady) {
        if (!SteamFriends()) return 0;
        const CSteamID id(friendId);
        int handle = 0;
        switch (size) {
            case 2:  handle = SteamFriends()->GetLargeFriendAvatar(id);  break;
            case 1:  handle = SteamFriends()->GetMediumFriendAvatar(id); break;
            default: handle = SteamFriends()->GetSmallFriendAvatar(id);  break;
        }
        // GetLargeFriendAvatar returns -1 while the image is still downloading; small/medium
        // return 0 when not cached. Either way the image isn't ready yet — register interest so
        // RequestUserInformation/AvatarImageLoaded_t completes the request.
        if (handle <= 0) {
            if (onReady) m_avatarCbs.emplace(friendId, std::move(onReady));
            SteamFriends()->RequestUserInformation(id, false); // false = also fetch avatar
            return 0;
        }
        return handle;
    }

    // Fired when a previously-unavailable avatar finishes loading. Run every callback queued for
    // that user, then drop them.
    void Steam::OnAvatarImageLoaded(AvatarImageLoaded_t* cb) {
        if (!cb) return;
        const uint64 id = cb->m_steamID.ConvertToUint64();
        auto range = m_avatarCbs.equal_range(id);
        std::vector<AvatarReadyCallback> ready;
        for (auto it = range.first; it != range.second; ++it)
            if (it->second) ready.push_back(it->second);
        m_avatarCbs.erase(id);
        for (auto& f : ready) f();
    }

    void Steam::clearAuthCallbacks() {
        m_ticketVerifyCbs.clear();
    }

    void Steam::clearAvatarCallbacks() {
        m_avatarCbs.clear();
    }

    void Steam::detachScriptCallbacks() {
        m_ticketReadyCb = nullptr;
        m_overlayListener = nullptr;
        m_joinRequestCb = nullptr;
        m_serverRequestCb = nullptr;
        m_lobby.clearCallbacks();
        m_createHandler.clearCallback();
        m_joinHandler.clearCallback();
        m_ticketVerifyCbs.clear();
        m_avatarCbs.clear();
    }

    void Steam::endAllAuthSessions() {
        auto tickets = std::move(m_authTickets);
        auto sessions = std::move(m_authSessions);
        m_authTickets.clear(); m_authSessions.clear(); m_ticketStatus.clear();
        m_ticketVerifyCbs.clear();
        for (auto& [id, h] : tickets) {
            if (mInjectedAuth) { if (mAuthBackend.cancel) mAuthBackend.cancel(h); }
            else if (SteamUser()) SteamUser()->CancelAuthTicket(h);
        }
        for (auto id : sessions) {
            if (mInjectedAuth) { if (mAuthBackend.end) mAuthBackend.end(id); }
            else if (SteamUser()) SteamUser()->EndAuthSession(CSteamID(id));
        }
    }

    Steam::~Steam() {
        detachScriptCallbacks();
        endAllAuthSessions();
        steam::saHandler().releaseCallbacks();
        steam::inventoryHandler().clear();
        m_lobby.leaveLobby();
        if (mOwnsApi) {
            std::printf("[steam] SteamAPI_Shutdown\n");
            SteamAPI_Shutdown();
        }
    }
}
