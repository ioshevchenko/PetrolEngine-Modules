#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <unordered_set>

#include "SaveGameManager.hpp"
#include "core/MainThreadQueue.hpp"
#include "engine/IGameRuntime.hpp"

namespace scripting { class ScriptEngine; }
namespace core { class Application; class SystemInfo; }
namespace network { class Steam; }

namespace diesel {
    class AsyncUnitLoader;
    class IDieselGameProfile;

    class DieselRuntime final : public core::IGameRuntime {
    public:
        DieselRuntime(core::manager::PackageManager& packages, std::string basePath,
                      core::GameRuntimeHost host, std::unique_ptr<IDieselGameProfile> profile,
                      std::filesystem::path gameInstallDir = {});
        ~DieselRuntime() override;

        core::GameRuntimeSettings configure(const core::LaunchArguments& args, int argc, char* argv[],
                                            const std::string& language) override;
        void loadStartupAssets(render::DiligentRenderer* renderer) override;
        void start(const std::string& entrypoint) override;
        bool handleSdlEvent(const SDL_Event& event) override;
        void tick(float dt, double totalTime, bool focused) override;
        [[nodiscard]] bool quitRequested() const override;
        void shutdown() override;

    private:
        void bootEntrypoint(const std::string& entrypoint);
        void resetForExec(const std::string& entrypoint);
        void closeSession();
        void syncPauseState();

        core::manager::PackageManager& m_packages;
        std::string m_basePath;
        std::filesystem::path m_gameInstallDir;
        core::GameRuntimeHost m_host;
        std::unique_ptr<IDieselGameProfile> m_profile;
        std::unordered_set<uint64_t> m_parsedStrings;
        core::MainThreadQueue m_completions;
        core::SessionId m_session = 0;
        SaveGameManager m_saveGameManager;
        std::unique_ptr<network::Steam> m_steam;
        std::unique_ptr<core::SystemInfo> m_systemInfo;
        std::unique_ptr<core::Application> m_app;
        std::unique_ptr<scripting::ScriptEngine> m_scriptEngine;
        std::unique_ptr<AsyncUnitLoader> m_loader;
        std::function<void()> m_previousReadHook;
        bool m_paused = false;
        bool m_prevWindowFocused = true;
    };

    void registerLaunchArguments(core::LaunchArguments& args);
}
