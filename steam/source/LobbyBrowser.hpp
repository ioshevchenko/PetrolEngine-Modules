#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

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

    // Steam matchmaking lobby browser backing the CrimeNet game search (Lua LobbyBrowser).
    // Contract:
    //  - filters persist across refreshes until clearFilters();
    //  - Diesel comparison codes 0..5 map to Steam ELobbyComparison 0,3,-1,1,-2,2;
    //  - the geo mode (set_distance_filter) becomes a lobby-data `country`/`region` string filter;
    //    Steam's own DistanceFilter is never used;
    //  - friends-only does NOT search: it lists the lobbies friends are currently in and calls
    //    back synchronously;
    //  - a refresh is refused while one is in flight.
    class LobbyBrowser {
    public:
        using RefreshCallback = std::function<void()>;

        // Service seam (tests / offline). A default-constructed browser talks to Steam directly.
        struct Backend {
            std::function<bool()> available;                       // matchmaking present
            std::function<void(const std::string&, const std::string&, int)> stringFilter; // key,value,ELobbyComparison
            std::function<void(const std::string&, int, int)> numberFilter;                // key,value,ELobbyComparison
            std::function<void(int)> resultCountFilter;
            std::function<SteamAPICall_t()> requestList;           // RequestLobbyList
            std::function<std::vector<uint64>()> friendLobbies;    // lobby ids friends are in now
            std::function<std::string()> country;                  // lobby-data "country" value
            std::function<std::string()> region;                   // lobby-data "region" value ("" if unknown)
        };

        LobbyBrowser() = default;
        explicit LobbyBrowser(Backend backend) : m_backend(std::move(backend)), m_injected(true) {}

        void setRefreshCallback(RefreshCallback cb) { m_refreshCb = std::move(cb); }

        // set_distance_filter: number 0/1 -> 0, 3 -> 2, other -> 1.
        void setDistanceFilter(int d);
        // Strings: close/country -> 0, worldwide -> 2, default/far/region/anything else -> 1.
        void setDistanceFilter(const std::string& s);
        void setMaxReturnCount(int n) { m_maxCount = n; }
        // set_friends_only: stored flag, consumed by refresh.
        void setFriendsOnly(bool f) { m_friendsOnly = f; }
        // No-op: interest keys don't filter anything -- GetLobbyData already returns every key.
        void setInterestKeys(std::vector<std::string>) {}
        void clearInterestKeys() {}

        // `comparison` is the DIESEL code (0..5); mapped to Steam's at refresh time.
        // A filter with an existing key replaces it (ASSUMPTION: the native store is a keyed map).
        void addStringFilter(const std::string& key, const std::string& value, int comparison);
        void addNumberFilter(const std::string& key, int value, int comparison);
        void clearFilters() { m_filters.clear(); }

        // Diesel comparison code -> Steam ELobbyComparison.
        static int toSteamComparison(int dieselCode);

        // False when a request is in flight (or matchmaking is unavailable); true otherwise.
        bool refresh();
        bool refreshLan() { return refresh(); } // LAN browse not wired; behave like a normal refresh

        // Result ingress (Steam call result and tests): replaces the lobby list, ends the
        // in-flight state and fires the refresh callback.
        void receiveLobbyList(const std::vector<uint64>& ids, bool ioFailure);

        [[nodiscard]] const std::vector<uint64>& lobbies() const { return m_results; }
        [[nodiscard]] bool inFlight() const { return m_inFlight; }

    private:
        struct Filter { bool isString; std::string sval; int nval; int cmp; };

        void onLobbyMatchList(LobbyMatchList_t* result, bool ioFailure);
        bool hasMatchmaking() const;

        CCallResult<LobbyBrowser, LobbyMatchList_t> m_call;
        Backend m_backend;
        bool m_injected = false;
        RefreshCallback m_refreshCb;
        std::map<std::string, Filter> m_filters;
        int m_geoMode = -1;  // -1 = never set (ASSUMPTION: no geo filter), 0 country, 1 region, 2 worldwide
        int m_maxCount = -1; // native +144; -1 = no result-count filter
        bool m_friendsOnly = false;
        bool m_inFlight = false;
        std::vector<uint64> m_results;
    };

}
