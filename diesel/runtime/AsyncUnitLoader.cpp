#include "AsyncUnitLoader.hpp"

#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include "diesel/runtime/DieselUnitRegistry.hpp"
#include "diesel/world/UnitNetworkSpec.hpp"

#include <cstdio>
#include <exception>

namespace diesel {
    namespace {
        const uint64_t unitExtension = core::math::Hash64::hashString("unit", 0);
    }

    AsyncUnitLoader::AsyncUnitLoader(core::manager::PackageManager& packages,
                                     core::MainThreadQueue& completions)
        : m_packages(packages), m_source(packages.packageSource()), m_completions(completions),
          m_worker([this](std::stop_token stop) { run(stop); }) {}

    bool AsyncUnitLoader::request(core::SessionId session, uint64_t path,
                                  std::function<void(bool)> callback) {
        if (session == 0) return true; // Closing the VM. Drop the request.
        if (!m_source.has(path, unitExtension)) return false;

        const auto ticket = ++m_nextTicket;
        m_callbacks.emplace(ticket, std::move(callback));
        try {
            std::lock_guard lock(m_mutex);
            m_requests.push_back({session, ticket, path});
        } catch (...) {
            m_callbacks.erase(ticket);
            throw;
        }
        m_workReady.notify_one();
        return true;
    }

    void AsyncUnitLoader::discardRequests() {
        {
            std::lock_guard lock(m_mutex);
            m_requests.clear();
        }
        m_callbacks.clear();
    }

    void AsyncUnitLoader::run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            Request request;
            {
                std::unique_lock lock(m_mutex);
                if (!m_workReady.wait(lock, stop, [this] { return !m_requests.empty(); })) return;
                request = m_requests.front();
                m_requests.pop_front();
            }

            bool readable = false;
            std::optional<UnitNetworkSpec> network;
            try {
                if (auto asset = m_source.read(request.path, unitExtension)) {
                    network = parseUnitNetworkFromUnitFile(asset->bytes());
                    readable = true;
                }
            } catch (const std::exception& e) {
                std::fprintf(stderr, "[DieselRuntime] temporary unit read failed: %s\n", e.what());
            }

            m_completions.post(request.session, [this, request, readable, network = std::move(network)] {
                auto callback = m_callbacks.extract(request.ticket);
                if (callback.empty()) return;

                // Scene::spawnUnit may already have registered newer metadata on the main thread.
                auto* registry = DieselUnitRegistry::instance();
                const auto* current = registry->unitData(request.path);
                if (network && (!current || current->networkSync.empty())) {
                    registry->setUnitNetworkSync(core::Idstring(request.path),
                                                 unitNetworkSyncMode(network), network->remoteUnit);
                }
                callback.mapped()(readable);
            });
        }
    }
}
