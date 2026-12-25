#pragma once
#include <functional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "steam_api.h"

namespace network::steam {

    class SAHandler {
    public:
        // Narrow service boundary for asynchronous operations, also usable by an offline backend.
        struct Backend {
            std::function<SteamAPICall_t()> requestCurrent;
            std::function<bool()> store;
            std::function<SteamAPICall_t(int days)> requestGlobal;
            std::function<void()> cancelGlobal;            // UnregisterCallResult of the previous request
            std::function<bool()> loggedOn;                // ISteamUser::BLoggedOn
            std::function<SteamAPICall_t()> requestPlayers;
            uint64 gameId = 0;
            uint64 userId = 0;
        };
    private:
        Backend mBackend;
        bool mInjected = false;
        bool mInitialized = false;   // native byte+80: init already ran
        bool mStoreDirty = false;    // native byte+81: store_data requested, flushed by update()
        bool mGlobalPending = false; // native byte+577
        EResult mStoreResult = k_EResultNone;
        EResult mGlobalResult = k_EResultNone;

        // Native callback shapes: initialized -> "success" (one-shot); stats_store ->
        // "success:stats" / "failed(<EResult>):stats"; global stats -> one bool.
        std::function<void(const std::string&)> mInitCb;
        std::function<void(const std::string&)> mStoreCb;
        std::function<void(bool)> mGlobalStatsCb;
        std::function<void()> mAchievementStoreCb;
        std::function<void(int)> mConcurrentUsersCb;

        std::unordered_map<std::string, int32_t> mStats;
        std::unordered_map<std::string, float> mStatsFloat;
        std::unordered_map<std::string, bool> mAchievements;
        std::unordered_map<std::string, uint32_t> mAchievementUnlockTimes;

        int mConcurrentUsers = 0;

        // Friends' achievements cache (achievementlistgui pre-loads, achievementdetailgui reads).
        // RequestUserStats(friendId) is async; we accumulate friends whose stats arrived and fire
        // mFriendsCacheCb once every pending request has resolved.
        std::function<void(bool)> mFriendsCacheCb;
        bool mFriendsCacheFailed = false;
        std::set<uint64>          mPendingFriendStats; // friends still awaiting UserStatsReceived_t
        std::set<uint64>          mCachedFriends;       // friends whose stats are loaded & queryable
        bool                      mFriendCallbacksRegistered = false;

        void ensureSteamCallbacks();

        // Manually-registered (after SteamAPI_Init) so the file-static instance does not register
        // a Steam callback at static-init time, before the API is up.
        STEAM_CALLBACK_MANUAL(SAHandler, OnUserStatsReceived, UserStatsReceived_t, mCbUserStatsReceived);
        STEAM_CALLBACK_MANUAL(SAHandler, OnUserStatsStored, UserStatsStored_t, mCbUserStatsStored);
        STEAM_CALLBACK_MANUAL(SAHandler, OnAchievementStored, UserAchievementStored_t, mCbAchievementStored);
        CCallResult<SAHandler, GlobalStatsReceived_t> mGlobalStatsCall;
        void OnGlobalStatsReceived(GlobalStatsReceived_t* result, bool ioFailure);

        // GetNumberOfCurrentPlayers result (concurrent users).
        CCallResult<SAHandler, NumberOfCurrentPlayers_t> mNumberOfPlayersCall;
        void OnNumberOfCurrentPlayers(NumberOfCurrentPlayers_t* result, bool ioFailure);

    public:
        SAHandler() = default;
        explicit SAHandler(Backend backend) : mBackend(std::move(backend)), mInjected(true) {}
        ~SAHandler() { releaseCallbacks(); }
        SAHandler(const SAHandler&) = delete;
        SAHandler& operator=(const SAHandler&) = delete;

        // Shared result ingress for Steam callbacks and other backends.
        void receiveStats(uint64 gameId, uint64 userId, EResult result);
        void receiveStore(uint64 gameId, EResult result);
        void receiveAchievement(uint64 gameId, uint32 current, uint32 maximum);
        void receiveGlobal(uint64 gameId, EResult result, bool ioFailure = false);
        void receivePlayers(int count, bool success);
        EResult storeResult() const { return mStoreResult; }
        EResult globalResult() const { return mGlobalResult; }

        // Binding methods (match registration table the original engine)
        // Synchronous: true once logged on with the stats interfaces present.
        bool init();
        bool initialized() const { return mInitialized; }
        // Only marks the dirty flag; update() flushes it.
        void storeData();
        // Per-frame SA update: one StoreStats when dirty, result ignored.
        void update();

        void clearAllStats(bool achievementsToo);

        // Callback setters
        void statsStoreCallback(std::function<void(const std::string&)> cb);
        void initializedCallback(std::function<void(const std::string&)> cb);
        void achievementStoreCallback(std::function<void()> cb);
        void refreshGlobalStatsCb(std::function<void(bool)> cb);
        void concurrentUsersCallback(std::function<void(int)> cb);

        // Stats
        bool hasStat(const std::string& key);
        bool hasStatFloat(const std::string& key);
        void setStat(const std::string& key, int32_t value);
        void setStatFloat(const std::string& key, float value);
        void setStatAvgrate(const std::string& key, float count, double sessionLength);
        void setStats(const std::vector<std::pair<std::string, int32_t>>& stats);
        int32_t getStat(const std::string& key);
        float getStatFloat(const std::string& key);

        // Global stats
        int64_t getGlobalStat(const std::string& key);
        double getGlobalStatFloat(const std::string& key);
        void refreshGlobalStats();

        // Lifetime stats
        int32_t getLifetimeStat(const std::string& key);

        // Achievements
        void setAchievement(const std::string& key);
        std::string achievementAttribute(const std::string& key, const std::string& attr);
        void clearAchievement(const std::string& key);
        bool hasAchievement(const std::string& key);
        uint32_t achievementUnlockTime(const std::string& key);
        float achievementAchievedPercent(const std::string& key);
        int achievementIcon(const std::string& key);
        void indicateAchievementProgress(const std::string& key, uint32_t cur, uint32_t max);

        // Friends achievements
        void friendsAchievementsCache(std::function<void(bool)> cb);
        void friendsAchievementsClear();
        // Invokes perFriend(friendSteamId64) for every cached friend that has unlocked `key`.
        void friendsWithAchievement(const std::string& key, std::function<void(uint64)> perFriend);

        // Concurrent users
        void getConcurrentUsers();

        void releaseCallbacks();
    };

    SAHandler& saHandler();
}
