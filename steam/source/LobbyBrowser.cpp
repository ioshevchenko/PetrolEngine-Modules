#define _CRT_SECURE_NO_WARNINGS
#include "LobbyBrowser.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdarg>
#include <filesystem>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

static FILE* s_log = nullptr;
static std::filesystem::path resolveLogPath() {
    std::filesystem::path root;
#ifdef _WIN32
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length > 0 && length < MAX_PATH) root = std::filesystem::path(buffer).parent_path();
#else
    std::error_code error;
    root = std::filesystem::read_symlink("/proc/self/exe", error).parent_path();
#endif
    if (!root.empty()) {
        const auto logs = root / "logs";
        std::error_code error;
        std::filesystem::create_directories(logs, error);
        if (!error) return logs / "lobbybrowser.log";
    }
    return std::filesystem::path("lobbybrowser.log");
}
static void loblog(const char* fmt, ...) {
    if (!s_log) {
        const auto path = resolveLogPath();
        s_log = fopen(path.string().c_str(), "w");
    }
    if (!s_log) return;
    va_list args;
    va_start(args, fmt);
    vfprintf(s_log, fmt, args);
    va_end(args);
    fflush(s_log);
}

namespace network {

    int LobbyBrowser::toSteamComparison(int d) {
        switch (d) {
            case 0: return k_ELobbyComparisonEqual;
            case 1: return k_ELobbyComparisonNotEqual;
            case 2: return k_ELobbyComparisonLessThan;
            case 3: return k_ELobbyComparisonGreaterThan;
            case 4: return k_ELobbyComparisonEqualToOrLessThan;
            case 5: return k_ELobbyComparisonEqualToOrGreaterThan;
            default: return k_ELobbyComparisonEqual; // not covered by the native table
        }
    }

    void LobbyBrowser::setDistanceFilter(int d) {
        m_geoMode = (d == 0 || d == 1) ? 0 : (d == 3) ? 2 : 1;
    }

    void LobbyBrowser::setDistanceFilter(const std::string& s) {
        m_geoMode = (s == "close" || s == "country") ? 0 : (s == "worldwide") ? 2 : 1;
    }

    bool LobbyBrowser::hasMatchmaking() const {
        return m_injected ? (m_backend.available && m_backend.available()) : SteamMatchmaking() != nullptr;
    }

    void LobbyBrowser::addStringFilter(const std::string& key, const std::string& value, int comparison) {
        loblog("[LobbyBrowser] addStringFilter: \"%s\" = \"%s\" (cmp=%d)\n", key.c_str(), value.c_str(), comparison);
        m_filters[key] = {true, value, 0, comparison};
    }

    void LobbyBrowser::addNumberFilter(const std::string& key, int value, int comparison) {
        loblog("[LobbyBrowser] addNumberFilter: \"%s\" = %d (cmp=%d)\n", key.c_str(), value, comparison);
        m_filters[key] = {false, "", value, comparison};
    }

    bool LobbyBrowser::refresh() {
        // Refuse while a request is in flight.
        if (m_inFlight) return false;
        if (!hasMatchmaking()) { if (m_refreshCb) m_refreshCb(); return false; }

        // Friends-only never searches; list the lobbies friends are in and
        // answer synchronously. The result set is not cleared first (set insert).
        if (m_friendsOnly) {
            std::vector<uint64> friends;
            if (m_injected) { if (m_backend.friendLobbies) friends = m_backend.friendLobbies(); }
            else if (SteamFriends()) {
                const int n = SteamFriends()->GetFriendCount(k_EFriendFlagImmediate);
                for (int i = 0; i < n; ++i) {
                    FriendGameInfo_t info;
                    if (SteamFriends()->GetFriendGamePlayed(
                            SteamFriends()->GetFriendByIndex(i, k_EFriendFlagImmediate), &info)
                        && info.m_steamIDLobby.IsValid())
                        friends.push_back(info.m_steamIDLobby.ConvertToUint64());
                }
            }
            for (uint64 id : friends)
                if (std::find(m_results.begin(), m_results.end(), id) == m_results.end()) m_results.push_back(id);
            if (m_refreshCb) m_refreshCb();
            return true;
        }

        loblog("[LobbyBrowser] refresh: %zu filters, geo=%d, maxCount=%d\n", m_filters.size(), m_geoMode, m_maxCount);

        auto putString = [&](const std::string& k, const std::string& v, int cmp) {
            if (m_injected) { if (m_backend.stringFilter) m_backend.stringFilter(k, v, cmp); }
            else SteamMatchmaking()->AddRequestLobbyListStringFilter(k.c_str(), v.c_str(), static_cast<ELobbyComparison>(cmp));
        };
        // Filters are kept (not cleared) -- they persist until clearFilters().
        for (const auto& [key, f] : m_filters) {
            const int cmp = toSteamComparison(f.cmp);
            if (f.isString) putString(key, f.sval, cmp);
            else if (m_injected) { if (m_backend.numberFilter) m_backend.numberFilter(key, f.nval, cmp); }
            else SteamMatchmaking()->AddRequestLobbyListNumericalFilter(key.c_str(), f.nval, static_cast<ELobbyComparison>(cmp));
        }
        if (m_maxCount != -1) {
            if (m_injected) { if (m_backend.resultCountFilter) m_backend.resultCountFilter(m_maxCount); }
            else SteamMatchmaking()->AddRequestLobbyListResultCountFilter(m_maxCount);
        }
        // Geo filter via lobby data; Steam's DistanceFilter is never called (native consumer).
        // ASSUMPTION: mode 1 filters key "region" by the region string when non-empty, else key
        // "country" by the country; the region source is not implemented, so the
        // real backend has none and always falls back to country. Comparison is Equal.
        if (m_geoMode == 0 || m_geoMode == 1) {
            const std::string country = m_injected ? (m_backend.country ? m_backend.country() : std::string())
                : (SteamUtils() ? std::string(SteamUtils()->GetIPCountry()) : std::string());
            const std::string region = (m_geoMode == 1 && m_injected && m_backend.region)
                ? m_backend.region() : std::string();
            if (!region.empty()) putString("region", region, k_ELobbyComparisonEqual);
            else putString("country", country, k_ELobbyComparisonEqual);
        }

        SteamAPICall_t call = m_injected ? (m_backend.requestList ? m_backend.requestList() : k_uAPICallInvalid)
                                         : SteamMatchmaking()->RequestLobbyList();
        if (call == k_uAPICallInvalid) {
            // Not in native evidence (it sets byte+153 unconditionally): don't wedge the browser.
            if (m_refreshCb) m_refreshCb();
            return false;
        }
        m_inFlight = true;
        if (!m_injected) m_call.Set(call, this, &LobbyBrowser::onLobbyMatchList);
        return true;
    }

    void LobbyBrowser::onLobbyMatchList(LobbyMatchList_t* result, bool ioFailure) {
        std::vector<uint64> ids;
        if (!ioFailure && result && SteamMatchmaking()) {
            const uint32 n = result->m_nLobbiesMatching;
            ids.reserve(n);
            for (uint32 i = 0; i < n; ++i) ids.push_back(SteamMatchmaking()->GetLobbyByIndex(i).ConvertToUint64());
        }
        receiveLobbyList(ids, ioFailure);
    }

    void LobbyBrowser::receiveLobbyList(const std::vector<uint64>& ids, bool ioFailure) {
        loblog("[LobbyBrowser] result: %zu lobbies (ioFailure=%d)\n", ids.size(), ioFailure);
        m_results = ioFailure ? std::vector<uint64>{} : ids;
        // Cleared here on delivery.
        m_inFlight = false;
        if (m_refreshCb) m_refreshCb();
    }

}
