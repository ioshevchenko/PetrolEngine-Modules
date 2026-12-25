#include "SAHandler.hpp"
#include "steam_api.h"
#include <cstdio>

namespace network::steam {

    static constexpr int kGlobalStatsDays = 60; // RequestGlobalStats(60)

    static SAHandler s_instance;
    SAHandler& saHandler() { return s_instance; }

    bool SAHandler::init() {
        if (mInitialized) return true;
        ensureSteamCallbacks();
        const bool ready = mInjected ? (mBackend.loggedOn && mBackend.loggedOn())
            : (SteamUserStats() && SteamUser() && SteamUser()->BLoggedOn());
        if (!ready) return false;
        mInitialized = true;
        // Native order: RequestGlobalStats(60) with no call result, then
        // RequestUserStats(self); results are ignored here.
        if (mInjected) {
            if (mBackend.requestGlobal) mBackend.requestGlobal(kGlobalStatsDays);
            if (mBackend.requestCurrent) mBackend.requestCurrent();
        } else {
            SteamUserStats()->RequestGlobalStats(kGlobalStatsDays);
            SteamUserStats()->RequestUserStats(SteamUser()->GetSteamID());
        }
        return true;
    }

    // Register the manual UserStatsReceived_t callback once, only after SteamAPI_Init has run.
    void SAHandler::ensureSteamCallbacks() {
        if (mInjected) return;
        if (mFriendCallbacksRegistered) return;
        if (!SteamUserStats()) return; // Steam not up yet; retry on next entry point
        mCbUserStatsReceived.Register(this, &SAHandler::OnUserStatsReceived);
        mCbUserStatsStored.Register(this, &SAHandler::OnUserStatsStored);
        mCbAchievementStored.Register(this, &SAHandler::OnAchievementStored);
        mFriendCallbacksRegistered = true;
    }

    void SAHandler::storeData() { mStoreDirty = true; }

    void SAHandler::update() {
        if (!mStoreDirty) return;
        mStoreDirty = false;
        ensureSteamCallbacks();
        // Return value ignored, like native; completion only via UserStatsStored_t.
        if (mInjected) { if (mBackend.store) mBackend.store(); }
        else if (SteamUserStats()) SteamUserStats()->StoreStats();
    }

    void SAHandler::clearAllStats(bool achievementsToo) {
        if (SteamUserStats()) {
            SteamUserStats()->ResetAllStats(achievementsToo);
        }
        mStats.clear();
        mStatsFloat.clear();
        if (achievementsToo) {
            mStats.clear();
            mStatsFloat.clear();
            mAchievements.clear();
            mAchievementUnlockTimes.clear();
        }
    }

    void SAHandler::statsStoreCallback(std::function<void(const std::string&)> cb) {
        mStoreCb = std::move(cb);
    }

    void SAHandler::initializedCallback(std::function<void(const std::string&)> cb) {
        mInitCb = std::move(cb);
    }

    void SAHandler::achievementStoreCallback(std::function<void()> cb) {
        mAchievementStoreCb = std::move(cb);
    }

    void SAHandler::refreshGlobalStatsCb(std::function<void(bool)> cb) {
        mGlobalStatsCb = std::move(cb);
    }

    void SAHandler::concurrentUsersCallback(std::function<void(int)> cb) {
        mConcurrentUsersCb = std::move(cb);
    }

    // Stats
    bool SAHandler::hasStat(const std::string& key) {
        if (SteamUserStats()) {
            int32 val = 0;
            return SteamUserStats()->GetStat(key.c_str(), &val);
        }
        return mStats.count(key) > 0;
    }

    bool SAHandler::hasStatFloat(const std::string& key) {
        if (SteamUserStats()) {
            float val = 0;
            return SteamUserStats()->GetStat(key.c_str(), &val);
        }
        return mStatsFloat.count(key) > 0;
    }

    void SAHandler::setStat(const std::string& key, int32_t value) {
        if (SteamUserStats()) {
            SteamUserStats()->SetStat(key.c_str(), value);
        }
        mStats[key] = value;
    }

    void SAHandler::setStatFloat(const std::string& key, float value) {
        if (SteamUserStats()) {
            SteamUserStats()->SetStat(key.c_str(), value);
        }
        mStatsFloat[key] = value;
    }

    void SAHandler::setStatAvgrate(const std::string& key, float count, double sessionLength) {
        if (SteamUserStats()) {
            SteamUserStats()->UpdateAvgRateStat(key.c_str(), count, sessionLength);
        }
    }

    void SAHandler::setStats(const std::vector<std::pair<std::string, int32_t>>& stats) {
        for (auto& [k, v] : stats) {
            setStat(k, v);
        }
    }

    int32_t SAHandler::getStat(const std::string& key) {
        if (SteamUserStats()) {
            int32 val = 0;
            if (SteamUserStats()->GetStat(key.c_str(), &val)) return val;
        }
        auto it = mStats.find(key);
        return it != mStats.end() ? it->second : 0;
    }

    float SAHandler::getStatFloat(const std::string& key) {
        if (SteamUserStats()) {
            float val = 0;
            if (SteamUserStats()->GetStat(key.c_str(), &val)) return val;
        }
        auto it = mStatsFloat.find(key);
        return it != mStatsFloat.end() ? it->second : 0.0f;
    }

    // Global stats
    int64_t SAHandler::getGlobalStat(const std::string& key) {
        if (SteamUserStats()) {
            int64 val = 0;
            if (SteamUserStats()->GetGlobalStat(key.c_str(), &val)) return val;
        }
        return 0;
    }

    double SAHandler::getGlobalStatFloat(const std::string& key) {
        if (SteamUserStats()) {
            double val = 0;
            if (SteamUserStats()->GetGlobalStat(key.c_str(), &val)) return val;
        }
        return 0.0;
    }

    // Native: a still-pending request is cancelled and the request re-issued (60 days).
    void SAHandler::refreshGlobalStats() {
        if (mGlobalPending) {
            if (mInjected) { if (mBackend.cancelGlobal) mBackend.cancelGlobal(); }
            else mGlobalStatsCall.Cancel();
        }
        mGlobalPending = true;
        mGlobalResult = k_EResultPending;
        auto call = mInjected ? mBackend.requestGlobal ? mBackend.requestGlobal(kGlobalStatsDays) : k_uAPICallInvalid
            : SteamUserStats() ? SteamUserStats()->RequestGlobalStats(kGlobalStatsDays) : k_uAPICallInvalid;
        if (call == k_uAPICallInvalid) {
            // Not in native evidence: report failure instead of leaving the request pending forever.
            receiveGlobal(mInjected ? mBackend.gameId : SteamUtils() ? SteamUtils()->GetAppID() : 0, k_EResultFail);
        } else if (!mInjected) mGlobalStatsCall.Set(call, this, &SAHandler::OnGlobalStatsReceived);
    }

    // Lifetime stats
    int32_t SAHandler::getLifetimeStat(const std::string& key) {
        return getStat(key);
    }

    // Achievements
    void SAHandler::setAchievement(const std::string& key) {
        if (SteamUserStats()) {
            SteamUserStats()->SetAchievement(key.c_str());
        }
        mAchievements[key] = true;
    }

    std::string SAHandler::achievementAttribute(const std::string& key, const std::string& attr) {
        if (SteamUserStats()) {
            const char* val = SteamUserStats()->GetAchievementDisplayAttribute(key.c_str(), attr.c_str());
            return val ? val : "";
        }
        return "";
    }

    void SAHandler::clearAchievement(const std::string& key) {
        if (SteamUserStats()) {
            SteamUserStats()->ClearAchievement(key.c_str());
        }
        mAchievements[key] = false;
    }

    bool SAHandler::hasAchievement(const std::string& key) {
        if (SteamUserStats()) {
            bool achieved = false;
            if (SteamUserStats()->GetAchievement(key.c_str(), &achieved)) return achieved;
        }
        auto it = mAchievements.find(key);
        return it != mAchievements.end() ? it->second : false;
    }

    uint32_t SAHandler::achievementUnlockTime(const std::string& key) {
        if (SteamUserStats()) {
            bool achieved = false;
            uint32 unlockTime = 0;
            if (SteamUserStats()->GetAchievementAndUnlockTime(key.c_str(), &achieved, &unlockTime)) {
                if (achieved) return unlockTime;
            }
        }
        auto it = mAchievementUnlockTimes.find(key);
        return it != mAchievementUnlockTimes.end() ? it->second : 0;
    }

    float SAHandler::achievementAchievedPercent(const std::string& key) {
        if (SteamUserStats()) {
            float pct = 0;
            if (SteamUserStats()->GetAchievementAchievedPercent(key.c_str(), &pct)) return pct;
        }
        return 0.0f;
    }

    int SAHandler::achievementIcon(const std::string& key) {
        if (SteamUserStats()) {
            return SteamUserStats()->GetAchievementIcon(key.c_str());
        }
        return 0;
    }

    void SAHandler::indicateAchievementProgress(const std::string& key, uint32_t cur, uint32_t max) {
        if (SteamUserStats()) {
            SteamUserStats()->IndicateAchievementProgress(key.c_str(), cur, max);
        }
    }

    // Friends achievements
    //
    // GetUserAchievement / GetUserStat only return data for a remote user once that user's stats
    // have been pulled with RequestUserStats. friendsAchievementsCache() kicks off one request per
    // immediate friend and reports completion through `cb(ok)` after every request has resolved.
    void SAHandler::friendsAchievementsCache(std::function<void(bool)> cb) {
        ensureSteamCallbacks();
        mPendingFriendStats.clear();
        mCachedFriends.clear();
        mFriendsCacheCb = std::move(cb);
        mFriendsCacheFailed = false;

        if (!SteamUserStats() || !SteamFriends() || !mFriendCallbacksRegistered) {
            if (mFriendsCacheCb) { auto f = mFriendsCacheCb; mFriendsCacheCb = nullptr; f(false); }
            return;
        }

        const int n = SteamFriends()->GetFriendCount(k_EFriendFlagImmediate);
        for (int i = 0; i < n; ++i) {
            CSteamID fid = SteamFriends()->GetFriendByIndex(i, k_EFriendFlagImmediate);
            if (!fid.IsValid()) continue;
            // RequestUserStats returns k_uAPICallInvalid if the request could not be sent.
            if (SteamUserStats()->RequestUserStats(fid) != k_uAPICallInvalid)
                mPendingFriendStats.insert(fid.ConvertToUint64());
            else mFriendsCacheFailed = true;
        }

        // No outstanding requests (no friends / all failed to enqueue) — report immediately.
        if (mPendingFriendStats.empty()) {
            if (mFriendsCacheCb) { auto f = mFriendsCacheCb; mFriendsCacheCb = nullptr; f(!mFriendsCacheFailed); }
        }
    }

    void SAHandler::friendsAchievementsClear() {
        mPendingFriendStats.clear();
        mCachedFriends.clear();
        mFriendsCacheCb = nullptr;
    }

    void SAHandler::friendsWithAchievement(const std::string& key, std::function<void(uint64)> perFriend) {
        if (!SteamUserStats() || !perFriend) return;
        const auto friends = mCachedFriends;
        for (uint64 fid : friends) {
            bool achieved = false;
            if (SteamUserStats()->GetUserAchievement(CSteamID(fid), key.c_str(), &achieved) && achieved)
                perFriend(fid);
        }
    }

    // Fired (per RequestUserStats) once a friend's stats arrive; also fires for our own stats.
    void SAHandler::OnUserStatsReceived(UserStatsReceived_t* cb) {
        if (!cb) return;
        receiveStats(cb->m_nGameID, cb->m_steamIDUser.ConvertToUint64(), cb->m_eResult);
    }

    // Native UserStatsReceived_t handler.
    void SAHandler::receiveStats(uint64 gameId, uint64 user, EResult result) {
        // Only our app's stats are relevant.
        const uint64 app = mInjected ? mBackend.gameId : SteamUtils() ? SteamUtils()->GetAppID() : 0;
        if (gameId != app) return;
        // One-shot "success" for ANY user on EResult 1 or 2 (2 = no stats yet); never "failed".
        if ((result == k_EResultOK || result == k_EResultFail) && mInitCb) {
            auto cb = std::move(mInitCb);
            mInitCb = nullptr;
            cb("success");
        }
        const uint64 self = mInjected ? mBackend.userId : SteamUser() ? SteamUser()->GetSteamID().ConvertToUint64() : 0;
        if (user == self) return;
        auto it = mPendingFriendStats.find(user);
        if (it == mPendingFriendStats.end()) return; // not part of an active cache request

        mPendingFriendStats.erase(it);
        if (result == k_EResultOK)
            mCachedFriends.insert(user);
        else mFriendsCacheFailed = true;

        if (mPendingFriendStats.empty() && mFriendsCacheCb) {
            auto f = mFriendsCacheCb;
            mFriendsCacheCb = nullptr;
            f(!mFriendsCacheFailed);
        }
    }

    // Concurrent users
    void SAHandler::getConcurrentUsers() {
        mNumberOfPlayersCall.Cancel();
        SteamAPICall_t call = mInjected ? mBackend.requestPlayers ? mBackend.requestPlayers() : k_uAPICallInvalid
            : SteamUserStats() ? SteamUserStats()->GetNumberOfCurrentPlayers() : k_uAPICallInvalid;
        if (call == k_uAPICallInvalid) receivePlayers(0, false);
        else if (!mInjected)
            mNumberOfPlayersCall.Set(call, this, &SAHandler::OnNumberOfCurrentPlayers);
    }

    void SAHandler::OnNumberOfCurrentPlayers(NumberOfCurrentPlayers_t* result, bool ioFailure) {
        receivePlayers(result ? result->m_cPlayers : 0, result && !ioFailure && result->m_bSuccess);
    }

    void SAHandler::receivePlayers(int count, bool success) {
        mConcurrentUsers = success ? count : 0;
        auto cb = mConcurrentUsersCb;
        if (cb) cb(success ? count : -1);
    }

    void SAHandler::OnUserStatsStored(UserStatsStored_t* result) {
        if (result) receiveStore(result->m_nGameID, result->m_eResult);
    }

    // Native UserStatsStored_t handler: only the game id is compared.
    void SAHandler::receiveStore(uint64 gameId, EResult result) {
        const uint64 app = mInjected ? mBackend.gameId : SteamUtils() ? SteamUtils()->GetAppID() : 0;
        if (gameId != app) return;
        mStoreResult = result;
        const auto cb = mStoreCb;
        if (!cb) return;
        cb(result == k_EResultOK ? std::string("success:stats")
                                 : "failed(" + std::to_string(static_cast<int>(result)) + "):stats");
    }

    void SAHandler::OnAchievementStored(UserAchievementStored_t* result) {
        if (result) receiveAchievement(result->m_nGameID, result->m_nCurProgress, result->m_nMaxProgress);
    }

    void SAHandler::receiveAchievement(uint64 gameId, uint32 current, uint32 maximum) {
        const uint64 app = mInjected ? mBackend.gameId : SteamUtils() ? SteamUtils()->GetAppID() : 0;
        if (gameId != app || current || maximum) return;
        auto cb = mAchievementStoreCb;
        if (cb) cb();
    }

    void SAHandler::OnGlobalStatsReceived(GlobalStatsReceived_t* result, bool ioFailure) {
        receiveGlobal(result ? result->m_nGameID : SteamUtils() ? SteamUtils()->GetAppID() : 0,
                      result ? result->m_eResult : k_EResultFail, ioFailure);
    }

    // Native call-result handler: one bool, fired on failure too.
    void SAHandler::receiveGlobal(uint64 gameId, EResult result, bool ioFailure) {
        const uint64 app = mInjected ? mBackend.gameId : SteamUtils() ? SteamUtils()->GetAppID() : 0;
        if (gameId != app || !mGlobalPending) return;
        mGlobalPending = false;
        mGlobalResult = ioFailure ? k_EResultFail : result;
        const auto cb = mGlobalStatsCb;
        if (cb) cb(result == k_EResultOK && !ioFailure);
    }

    void SAHandler::releaseCallbacks() {
        mNumberOfPlayersCall.Cancel();
        mGlobalStatsCall.Cancel();
        mCbUserStatsReceived.Unregister();
        mCbUserStatsStored.Unregister();
        mCbAchievementStored.Unregister();
        mFriendCallbacksRegistered = false;
        mInitialized = mStoreDirty = mGlobalPending = false;
        friendsAchievementsClear();
        mInitCb = nullptr;
        mStoreCb = nullptr;
        mGlobalStatsCb = nullptr;
        mAchievementStoreCb = nullptr;
        mConcurrentUsersCb = nullptr;
    }
}
