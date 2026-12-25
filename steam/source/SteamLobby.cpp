#include "SteamLobby.hpp"
#include <stdexcept>
#include <cstdio>
#include <cstring>
#include <cstdint>

namespace network {

    SteamLobby::SteamLobby(CSteamID lobbyId) : m_lobbyId(lobbyId) {}

    std::string SteamLobby::id() const {
        return std::to_string(m_lobbyId.ConvertToUint64());
    }

    // The lobby's short join-code shown in the social hub. The decimal SteamID64 string from
    // id() is copied into a 32-byte buffer, then six 4-byte big-endian windows at strides of 5
    // (offsets 0,5,10,15,20,25) are each reduced mod 36 and mapped through a base-36 alphabet,
    // producing a 6-character code. The buffer tail is zero-filled so the code is deterministic
    // (a 20-digit-max SteamID64 leaves the last window's bytes at zero for short ids).
    std::string SteamLobby::lobbyHash() const {
        static const char alphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
        const std::string s = id();
        unsigned char buf[32] = {0};
        const size_t n = s.size() < sizeof(buf) ? s.size() : sizeof(buf);
        std::memcpy(buf, s.data(), n);
        std::string code;
        code.reserve(6);
        for (int k = 0; k < 6; ++k) {
            const unsigned char* w = buf + 5 * k;
            const uint32_t v = (uint32_t(w[0]) << 24) | (uint32_t(w[1]) << 16)
                             | (uint32_t(w[2]) << 8)  |  uint32_t(w[3]);
            code += alphabet[v % 36];
        }
        return code;
    }

    bool SteamLobby::owned() const {
        if (!SteamMatchmaking() || !SteamUser()) return false;
        return SteamMatchmaking()->GetLobbyOwner(m_lobbyId) == SteamUser()->GetSteamID();
    }

    std::string SteamLobby::ownerId() const {
        if (!SteamMatchmaking()) return "";
        return std::to_string(SteamMatchmaking()->GetLobbyOwner(m_lobbyId).ConvertToUint64());
    }

    std::string SteamLobby::getLobbyData(const std::string& key) const {
        if (!SteamMatchmaking()) return "";
        const char* val = SteamMatchmaking()->GetLobbyData(m_lobbyId, key.c_str());
        return val ? val : "";
    }

    std::string SteamLobby::keyValue(const std::string& key) const {
        if (!SteamMatchmaking()) return "value_pending";
        // Before RequestLobbyData completes for a lobby we're not in, no metadata is available.
        if (SteamMatchmaking()->GetLobbyDataCount(m_lobbyId) == 0) return "value_pending";
        const char* val = SteamMatchmaking()->GetLobbyData(m_lobbyId, key.c_str());
        if (!val || !*val) return "value_missing";
        return val;
    }

    bool SteamLobby::setLobbyData(const std::string& key, const std::string& value) {
        if (!SteamMatchmaking()) return false;
        std::printf("[lobby] SetLobbyData '%s' = '%s'\n", key.c_str(), value.c_str());
        return SteamMatchmaking()->SetLobbyData(m_lobbyId, key.c_str(), value.c_str());
    }

    bool SteamLobby::deleteLobbyData(const std::string& key) {
        if (!SteamMatchmaking()) return false;
        return SteamMatchmaking()->DeleteLobbyData(m_lobbyId, key.c_str());
    }

    bool SteamLobby::setMemberData(const std::string& key, const std::string& value) {
        if (!SteamMatchmaking()) return false;
        SteamMatchmaking()->SetLobbyMemberData(m_lobbyId, key.c_str(), value.c_str());
        return true;
    }

    std::string SteamLobby::getMemberData(uint64 memberId, const std::string& key) const {
        if (!SteamMatchmaking()) return "";
        CSteamID member(memberId);
        const char* val = SteamMatchmaking()->GetLobbyMemberData(m_lobbyId, member, key.c_str());
        return val ? val : "";
    }

    std::unordered_map<std::string, std::string> SteamLobby::allLobbyData() const {
        std::unordered_map<std::string, std::string> result;
        if (!SteamMatchmaking()) return result;

        int count = SteamMatchmaking()->GetLobbyDataCount(m_lobbyId);
        char key[k_nMaxLobbyKeyLength];
        char value[k_cubChatMetadataMax];
        for (int i = 0; i < count; ++i) {
            if (SteamMatchmaking()->GetLobbyDataByIndex(m_lobbyId, i, key, sizeof(key), value, sizeof(value)))
                result[key] = value;
        }
        return result;
    }

    bool SteamLobby::setLobbyType(int type) {
        if (!SteamMatchmaking()) return false;
        return SteamMatchmaking()->SetLobbyType(m_lobbyId, static_cast<ELobbyType>(type));
    }

    bool SteamLobby::setLobbyTypeByName(const std::string& name) {
        m_typeName = name;
        if (!SteamMatchmaking()) return false;

        ELobbyType type = k_ELobbyTypePrivate;
        if (name == "public")          type = k_ELobbyTypePublic;
        else if (name == "friend")     type = k_ELobbyTypeFriendsOnly;
        else if (name == "private")    type = k_ELobbyTypePrivate;
        else if (name == "invisible")  type = k_ELobbyTypeInvisible;

        return SteamMatchmaking()->SetLobbyType(m_lobbyId, type);
    }

    bool SteamLobby::setJoinable(bool joinable) {
        if (!SteamMatchmaking()) return false;
        return SteamMatchmaking()->SetLobbyJoinable(m_lobbyId, joinable);
    }

    bool SteamLobby::setMemberLimit(int limit) {
        if (!SteamMatchmaking()) return false;
        return SteamMatchmaking()->SetLobbyMemberLimit(m_lobbyId, limit);
    }

    int SteamLobby::memberLimit() const {
        if (!SteamMatchmaking()) return 0;
        return SteamMatchmaking()->GetLobbyMemberLimit(m_lobbyId);
    }

    std::unordered_map<std::string, std::string> SteamLobby::lobbyMembers() const {
        std::unordered_map<std::string, std::string> result;
        if (!SteamMatchmaking() || !SteamFriends()) return result;

        int count = SteamMatchmaking()->GetNumLobbyMembers(m_lobbyId);
        for (int i = 0; i < count; ++i) {
            CSteamID member = SteamMatchmaking()->GetLobbyMemberByIndex(m_lobbyId, i);
            const char* name = SteamFriends()->GetFriendPersonaName(member);
            result[std::to_string(member.ConvertToUint64())] = name ? name : "";
        }
        return result;
    }

    void SteamLobby::publish() {
        if (!SteamMatchmaking()) return;
        SteamMatchmaking()->SetLobbyType(m_lobbyId, k_ELobbyTypePublic);
        SteamMatchmaking()->SetLobbyData(m_lobbyId, "lobby_type", "public");
    }

    bool SteamLobby::publish_server_details(const std::string& hostId) {
        if (!SteamMatchmaking() || !SteamUser()) return false;
        // Original: only the lobby owner may publish.
        if (SteamMatchmaking()->GetLobbyOwner(m_lobbyId) != SteamUser()->GetSteamID())
            return false;
        // The original advertises the host via SetLobbyGameServer(lobbyId, 0, 0, hostSteamID)
        // (ISteamMatchmaking::SetLobbyGameServer), NOT a "host_id" lobby-data key. A vanilla client reads it
        // back with GetLobbyGameServer inside get_server_details; without this call its host_id is
        // nil and the join silently aborts before the network handshake (it never even opens a P2P
        // session). Keep the "host_id" data key too as a fallback for PetrolEngine<->PetrolEngine.
        uint64 host = SteamUser()->GetSteamID().ConvertToUint64();
        if (!hostId.empty()) { try { host = std::stoull(hostId); } catch (...) {} }
        SteamMatchmaking()->SetLobbyGameServer(m_lobbyId, 0, 0, CSteamID(host));
        std::printf("[lobby] SetLobbyGameServer host=%llu lobby=%llu\n",
                    static_cast<unsigned long long>(host),
                    static_cast<unsigned long long>(m_lobbyId.ConvertToUint64()));
        return setLobbyData("host_id", hostId);
    }

    std::string SteamLobby::serverHostId() const {
        if (SteamMatchmaking()) {
            uint32 ip = 0; uint16 port = 0; CSteamID gs;
            if (SteamMatchmaking()->GetLobbyGameServer(m_lobbyId, &ip, &port, &gs) && gs.IsValid())
                return std::to_string(gs.ConvertToUint64());
        }
        std::string host = getLobbyData("host_id");
        if (!host.empty()) return host;
        return ownerId();
    }

    bool SteamLobby::sendMessage(const std::string& data) {
        if (!SteamMatchmaking()) return false;
        return SteamMatchmaking()->SendLobbyChatMsg(m_lobbyId, data.data(), static_cast<int>(data.size()));
    }

    void SteamLobby::leaveLobby() {
        if (!SteamMatchmaking() || !m_lobbyId.IsValid()) return;
        // Mirrors the original: just SteamMatchmaking->LeaveLobby — the host
        // gets LobbyChatUpdate(member left) instantly, which is what makes a peer disappear at
        // once. There is no bundled network teardown here (that is orchestrated separately).
        std::printf("[lobby] LeaveLobby(%llu)\n",
                    static_cast<unsigned long long>(m_lobbyId.ConvertToUint64()));
        SteamMatchmaking()->LeaveLobby(m_lobbyId);
        m_lobbyId = CSteamID();
    }

    void SteamLobby::setupCallbacks(LobbyMemberStatusCallback memberCb,
                                    LobbyDataUpdateCallback dataCb,
                                    LobbyChatMessageCallback chatCb) {
        m_memberStatusCb = std::move(memberCb);
        m_dataUpdateCb = std::move(dataCb);
        m_chatMsgCb = std::move(chatCb);
    }

    void SteamLobby::setupDataCallback(LobbyDataReadyCallback cb) {
        m_dataReadyCb = std::move(cb);
    }

    void SteamLobby::requestData() {
        if (SteamMatchmaking()) SteamMatchmaking()->RequestLobbyData(m_lobbyId);
    }

    void SteamLobby::clearCallbacks() {
        m_memberStatusCb = nullptr;
        m_dataUpdateCb = nullptr;
        m_chatMsgCb = nullptr;
        m_dataReadyCb = nullptr;
    }

    void SteamLobby::OnLobbyDataUpdate(LobbyDataUpdate_t* pCallback) {
        if (pCallback->m_ulSteamIDLobby != m_lobbyId.ConvertToUint64()) return;
        // The Lua handler typically re-registers the data callback from inside itself
        // (setup_callback(empty)), which would reassign m_dataReadyCb while it is executing.
        // Copy it locally first so the std::function being invoked stays alive for the call.
        if (m_dataReadyCb) {
            auto cb = m_dataReadyCb;
            cb();
        }
        if (m_dataUpdateCb) {
            auto cb = m_dataUpdateCb;
            cb(pCallback->m_ulSteamIDLobby);
        }
    }

    void SteamLobby::OnLobbyChatUpdate(LobbyChatUpdate_t* pCallback) {
        if (pCallback->m_ulSteamIDLobby != m_lobbyId.ConvertToUint64()) return;
        if (!m_memberStatusCb) return;

        // The engine delivers member status as a single "<userId>:<status>" string;
        // the matchmaking Lua splits on ':' and reacts to left/kicked/banned/etc.
        const char* status = "joined";
        uint32 change = pCallback->m_rgfChatMemberStateChange;
        if (change & k_EChatMemberStateChangeLeft)              status = "left";
        else if (change & k_EChatMemberStateChangeDisconnected) status = "lost_steam_connection";
        else if (change & k_EChatMemberStateChangeKicked)       status = "kicked";
        else if (change & k_EChatMemberStateChangeBanned)       status = "banned";

        auto cb = m_memberStatusCb; // guard against re-registration during the call
        cb(std::to_string(pCallback->m_ulSteamIDUserChanged) + ":" + status);
    }

    void SteamLobby::OnLobbyChatMessage(LobbyChatMsg_t* pCallback) {
        if (pCallback->m_ulSteamIDLobby != m_lobbyId.ConvertToUint64()) return;
        if (!m_chatMsgCb || !SteamMatchmaking()) return;

        CSteamID sender;
        EChatEntryType type;
        char buffer[4096];
        int len = SteamMatchmaking()->GetLobbyChatEntry(
            m_lobbyId, pCallback->m_iChatID, &sender, buffer, sizeof(buffer), &type);
        if (len <= 0) return;

        auto cb = m_chatMsgCb; // guard against re-registration during the call
        cb(sender.ConvertToUint64(), std::string(buffer, static_cast<size_t>(len)));
    }

    // --- SteamLobbyCreationHandler ---

    void SteamLobbyCreationHandler::createLobby(SteamLobby* target, int lobbyType, int maxMembers, LobbyCallback cb) {
        if (!SteamMatchmaking()) {
            if (cb) cb(false, "");
            return;
        }
        m_target = target;
        m_callback = std::move(cb);

        if (maxMembers <= 0) maxMembers = 4;
        auto type = static_cast<ELobbyType>(lobbyType);

        SteamAPICall_t call = SteamMatchmaking()->CreateLobby(type, maxMembers);
        m_callResult.Set(call, this, &SteamLobbyCreationHandler::OnLobbyCreated);
    }

    void SteamLobbyCreationHandler::OnLobbyCreated(LobbyCreated_t* result, bool ioFailure) {
        bool success = result && !ioFailure && result->m_eResult == k_EResultOK;
        std::string lobbyIdStr;

        if (success && m_target) {
            m_target->setLobbyId(CSteamID(result->m_ulSteamIDLobby));
            lobbyIdStr = std::to_string(result->m_ulSteamIDLobby);
        }

        auto callback = std::move(m_callback);
        m_target = nullptr;
        if (callback) callback(success, lobbyIdStr);
    }

    // --- SteamLobbyJoinHandler ---

    void SteamLobbyJoinHandler::joinLobby(SteamLobby* target, const std::string& lobbyIdStr, LobbyCallback cb) {
        if (!SteamMatchmaking()) {
            if (cb) cb(false, "");
            return;
        }
        m_target = target;
        m_callback = std::move(cb);

        uint64 lobbyId = 0;
        try {
            size_t end = 0;
            lobbyId = std::stoull(lobbyIdStr, &end);
            if (end != lobbyIdStr.size() || !CSteamID(lobbyId).IsValid()) throw std::invalid_argument("lobby id");
        } catch (...) {
            auto callback = std::move(m_callback);
            m_target = nullptr;
            if (callback) callback(false, "");
            return;
        }
        CSteamID steamLobbyId(lobbyId);

        SteamAPICall_t call = SteamMatchmaking()->JoinLobby(steamLobbyId);
        m_callResult.Set(call, this, &SteamLobbyJoinHandler::OnLobbyJoined);
    }

    void SteamLobbyJoinHandler::OnLobbyJoined(LobbyEnter_t* result, bool ioFailure) {
        bool success = result && !ioFailure && result->m_EChatRoomEnterResponse == k_EChatRoomEnterResponseSuccess;
        std::string lobbyIdStr;

        if (success && m_target) {
            m_target->setLobbyId(CSteamID(result->m_ulSteamIDLobby));
            lobbyIdStr = std::to_string(result->m_ulSteamIDLobby);
        }

        auto callback = std::move(m_callback);
        m_target = nullptr;
        if (callback) callback(success, lobbyIdStr);
    }

}
