#pragma once

#include "core/MainThreadQueue.hpp"

#include <condition_variable>
#include <thread>
#include <unordered_map>

namespace core::manager { class PackageManager; }
namespace core::package { class IPackageSource; }

namespace diesel {
    // The main thread owns the callbacks. The worker sees only request IDs, the
    // mounted source, and decoded CPU data.
    class AsyncUnitLoader {
    public:
        AsyncUnitLoader(core::manager::PackageManager& packages, core::MainThreadQueue& completions);

        bool request(core::SessionId session, uint64_t path, std::function<void(bool)> callback);
        void discardRequests();

    private:
        struct Request {
            core::SessionId session;
            uint64_t ticket;
            uint64_t path;
        };

        void run(std::stop_token stop);

        core::manager::PackageManager& m_packages;
        core::package::IPackageSource& m_source;
        core::MainThreadQueue& m_completions;
        uint64_t m_nextTicket = 0;
        std::unordered_map<uint64_t, std::function<void(bool)>> m_callbacks;
        std::mutex m_mutex;
        std::condition_variable_any m_workReady;
        std::deque<Request> m_requests;
        std::jthread m_worker;
    };
}
