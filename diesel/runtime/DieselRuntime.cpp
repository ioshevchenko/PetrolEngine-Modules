#include "DieselRuntime.hpp"

#include "Application.h"
#include "AsyncUnitLoader.hpp"
#include "DieselLua.hpp"
#include "DieselSlotManager.hpp"
#include "DieselTimers.hpp"
#include "DieselUnitRegistry.hpp"
#include "IDieselGameProfile.hpp"
#include "SystemInfo.hpp"
#include "bindings/InputBinding.hpp"
#include "bindings/SteamBinding.hpp"
#ifdef PETROL_ENABLE_STEAM
#include "Steam.hpp"
#include "SteamP2PTransport.hpp"
#endif
#include "diesel/network/LoadingKeepalive.hpp"
#include "diesel/network/RpcManager.hpp"
#include "bindings/WorldBinding.hpp"
#include "core/Diagnostics/FrameProfiler.hpp"
#include "core/Diagnostics/HangWatchdog.hpp"
#include "core/LaunchArguments.hpp"
#include "core/Math/Hash64.hpp"
#include "diesel/formats/DistributionConfig.hpp"
#include "diesel/formats/DistributionCredentials.hpp"
#include "diesel/formats/ContextLoader.hpp"
#include "diesel/formats/DieselEngineProviders.hpp"
#include "diesel/formats/DieselShaderResolver.hpp"
#include "diesel/formats/RenderTemplateDB.hpp"
#include "diesel/world/DieselUnitMetadata.hpp"
#include "diesel/formats/RpcSettingsScriptData.hpp"
#include "diesel/network/RpcRegistry.hpp"
#include "diesel/ui/Overlay.hpp"
#include "diesel/ui/Gui.hpp"
#include "diesel/ui/DieselWorldGui.hpp"
#include "engine/PauseGating.hpp"
#include "input/KeyboardController.hpp"
#include "input/MouseController.hpp"
#include "render/AnimationStateMachine.hpp"
#include "render/DiligentRenderer.hpp"
#include "world/GameObjectLifecycle.hpp"
#include "world/Scene.hpp"
#include "world/SessionLifecycle.hpp"
#include "diesel/network/UnitNetworkManager.h"
#include "core/Manager/PackageManager.hpp"
#include "core/Timer/TimerManager.hpp"
#include "scripting/ScriptEngine.hpp"

#include <SDL3/SDL_clipboard.h>

#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <vector>

namespace {
    // Diesel keeps its unit wire ids / slot ownership in UnitNetworkManager keyed by GameObject*.
    // Drop them on both logical deletion and destruction, matching the pre-seam call sites.
    void onDieselUnitLifecycle(void* /*context*/, GameObject* unit,
                               world::GameObjectLifecycleEvent /*event*/) {
        if (!unit) return;
        scripting::bindings::forgetBodyActivityCallbacks(unit);
        core::manager::UnitNetworkManager::instance().unregister(unit);
        diesel::DieselUnitRegistry::instance()->unregisterEditorId(unit);
    }

    void onDieselSessionReset(void* /*context*/) {
        core::manager::UnitNetworkManager::instance().clear();
    }

    uint64_t dieselAnimationExtension(animation::AnimationAssetKind kind) {
        using core::math::Hash64;
        switch (kind) {
            case animation::AnimationAssetKind::Definition:
                return Hash64::hashString("animation_def", 0);
            case animation::AnimationAssetKind::Subset:
                return Hash64::hashString("animation_subset", 0);
            case animation::AnimationAssetKind::StateMachine:
                return Hash64::hashString("animation_state_machine", 0);
            case animation::AnimationAssetKind::States:
                return Hash64::hashString("animation_states", 0);
            case animation::AnimationAssetKind::Clip:
                return Hash64::hashString("animation", 0);
        }
        return 0;
    }

    class PackageAnimationAssetSource final : public animation::AnimationAssetSource {
    public:
        explicit PackageAnimationAssetSource(core::manager::PackageManager& packages)
            : m_packages(packages) {}

        std::optional<std::vector<uint8_t>> read(uint64_t pathHash,
                                                 animation::AnimationAssetKind kind) override {
            const uint64_t extension = dieselAnimationExtension(kind);
            const auto bytes = m_packages.read(pathHash, extension);
            if (!bytes) return std::nullopt;
            return std::vector<uint8_t>(bytes->begin(), bytes->end());
        }

    private:
        core::manager::PackageManager& m_packages;
    };
} // namespace

namespace diesel {
    void registerLaunchArguments(core::LaunchArguments& args) {
        args.registerFlag("", "steamMM", "Force the use of Steam matchmaking");
        args.registerFlag("", "epicMM", "Force the use of Epic matchmaking");
    }

    DieselRuntime::DieselRuntime(core::manager::PackageManager& packages, std::string basePath,
                                 core::GameRuntimeHost host, std::unique_ptr<IDieselGameProfile> profile,
                                 std::filesystem::path gameInstallDir)
        : m_packages(packages), m_basePath(std::move(basePath)), m_gameInstallDir(std::move(gameInstallDir)),
          m_host(std::move(host)), m_profile(std::move(profile)) {
        // Asset decoders are also installed by the Diesel module startup hook (covering C# and
        // other non-Diesel runtimes). Keep this call for probes/tests that construct DieselRuntime
        // directly; every registration is idempotent.
        registerDieselAssetDecoders();
#ifdef PETROL_ENABLE_STEAM
        // Own the legacy network::Steam singleton for the runtime lifetime: the Lua Steam /
        // Distribution bindings, save account and P2P transport all resolve it via instance().
        // Outside a Steam launch (or when the game folder's steam_appid.txt is not the working
        // directory) pass the profile's app id to the Steamworks SDK so dev runs still connect.
        if (const auto appId = m_profile->profile().steamAppId; appId != 0 &&
            !std::getenv("SteamAppId") && !std::getenv("SteamGameId")) {
            const auto value = std::to_string(appId);
#ifdef _WIN32
            _putenv_s("SteamAppId", value.c_str());
#else
            setenv("SteamAppId", value.c_str(), 1);
#endif
        }
        // If petrol_steam already initialised Steamworks, Steam() attaches without re-initialising.
        m_steam = std::make_unique<network::Steam>();
#endif
        world::gameObjectLifecycle().install(&onDieselUnitLifecycle, this);
        world::sessionLifecycle().install(&onDieselSessionReset, this);
        slotManager().install();
    }

    DieselRuntime::~DieselRuntime() {
        shutdown();
        world::gameObjectLifecycle().uninstall(this);
        world::sessionLifecycle().uninstall(this);
        DieselSlotManager::instance().shutdown();
    }

    core::GameRuntimeSettings DieselRuntime::configure(const core::LaunchArguments& args, int argc,
                                                       char* argv[], const std::string& language) {
        using core::math::Hash64;
        for (const auto package : m_profile->preloadPackages())
            m_packages.load(Hash64::swapBytes(Hash64::hashString(std::string(package), 0)));

        const auto contextName = args.getValue("o", std::string(m_profile->defaultContextPath()));
        const std::filesystem::path contextFile(std::u8string(contextName.begin(), contextName.end()));
        const std::filesystem::path base(std::u8string(m_basePath.begin(), m_basePath.end()));
        auto contextPath = base / contextFile;
        if (contextFile.is_relative() && !m_gameInstallDir.empty()) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(contextPath, ec)) {
                const auto installedContext = m_gameInstallDir / contextFile;
                if (std::filesystem::is_regular_file(installedContext, ec)) contextPath = installedContext;
            }
        }
        auto ctx = loadContext(m_packages, contextPath);
        auto upper = [](std::string value) {
            for (auto& ch : value)
                ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            return value;
        };
        core::SystemInfoConfig systemInfo;
        systemInfo.distribution = ctx.distribution.empty() ? "STEAM" : upper(ctx.distribution);
        systemInfo.matchmakingDistribution = upper(ctx.matchmakingDistribution);
        systemInfo.language = language;
        core::applyNetworkOverrides(systemInfo, args.hasFlag("steamMM"), args.hasFlag("epicMM"));
        core::DistributionCredentials::init(std::move(ctx.steamAppId), std::move(ctx.epic));

        std::string saveAccount = "0";
#ifdef PETROL_ENABLE_STEAM
        if (auto* steam = network::Steam::instance())
            saveAccount = std::to_string(steam->userId().ConvertToUint64());
#endif
#ifdef _WIN32
        const char* localAppData = std::getenv("LOCALAPPDATA");
        const auto saveBase = localAppData ? std::string(localAppData) : ".";
#elif defined(__APPLE__)
        const char* home = std::getenv("HOME");
        const auto saveBase = home ? std::string(home) + "/Library/Application Support" : ".";
#else
        const char* xdg = std::getenv("XDG_DATA_HOME");
        const char* home = std::getenv("HOME");
        const auto saveBase = xdg ? std::string(xdg) : (home ? std::string(home) + "/.local/share" : ".");
#endif
        const auto savePath = saveBase + "/" + ctx.gameNameShort + "/saves/" + saveAccount;
        std::cout << "[SGM] savePath: " << savePath << std::endl;
        m_saveGameManager.setSavePath(savePath);

        m_systemInfo = std::make_unique<core::SystemInfo>(systemInfo);
        m_app = std::make_unique<core::Application>(
            core::ApplicationConfig{.debug = args.hasFlag("d"), .basePath = m_basePath}, argc, argv);

        return {std::move(ctx.gameNameLong), std::move(ctx.scriptExec)};
    }

    void DieselRuntime::loadStartupAssets(render::DiligentRenderer* renderer) {
        if (renderer) {
            uint64_t engine_pkg = core::math::Hash64::swapBytes(core::math::Hash64::hashString("engine-package", 0));
            m_packages.load(engine_pkg);

            uint64_t ext_hash = core::math::Hash64::hashString("render_template_database", 0);
            auto entries = m_packages.findByExtension(ext_hash);
            std::printf("[DieselRuntime] Found %zu render_template_database entries\n", entries.size());
            auto resolver = dieselShaderResolverInstance();
            for (auto& e : entries) {
                auto bytes = m_packages.read(e.path_hash, e.ext_hash);
                if (!bytes || bytes->empty()) {
                    std::printf("[DieselRuntime] No render_template_database data for %016llx\n",
                                static_cast<unsigned long long>(e.path_hash));
                    continue;
                }
                std::string error;
                if (!resolver->loadTemplateDatabase(
                        std::span<const uint8_t>(bytes->data(), bytes->size()), &error)) {
                    std::printf("[DieselRuntime] render_template_database parse failed: %s\n",
                                error.c_str());
                }
            }
        }

        // Wire message IDs are indices in the game's catalog. Load only the profile's file
        // so IDs stay aligned with the original game.
        const auto networkPath = m_profile->networkSettingsPath();
        const uint64_t pathHash = core::math::Hash64::hashString(std::string(networkPath), 0);
        const uint64_t extHash = core::math::Hash64::hashString("network_settings", 0);
        if (auto bytes = m_packages.read(pathHash, extHash)) {
            const size_t count = network::rpc::RpcRegistry::instance().loadFromSettings(*bytes, decodeRpcSettingsScriptData);
            std::cout << "[rpc] loaded " << count << " network messages from " << networkPath << '\n';
        } else {
            std::cout << "[rpc] " << networkPath << " not found in bundles\n";
        }
    }

    void DieselRuntime::start(const std::string& entrypoint) {
        render::AnimationStateMachine::setAssetSource(
            std::make_shared<PackageAnimationAssetSource>(m_packages));
        render::AnimationStateMachine::setClipResolver({});
        auto* unitRegistry = DieselUnitRegistry::instance();
        unitRegistry->clear();
        auto* unitMetadata = DieselUnitMetadataRegistry::instance();
        unitMetadata->clear();
        if (auto* world = core::Scene::instance()) {
            world->setSceneGui(&diesel::worldGui());
            world->setAssetSpecsHook(
                [unitMetadata](const core::Idstring& name, std::span<const uint8_t> assetData) {
                    unitMetadata->parseAndStore(name, assetData);
                });
            world->setAssetMetadataHooks(
                [unitRegistry](const core::Idstring& name, const std::string& sequenceResource,
                               const std::string& materialResource) {
                    unitRegistry->registerUnitData(name, sequenceResource, materialResource);
                },
                [unitRegistry](const core::Idstring& type, const core::Idstring& name) {
                    unitRegistry->fireResourceLoaded(type, name);
                });
        }
        m_loader = std::make_unique<AsyncUnitLoader>(m_packages, m_completions);
        m_scriptEngine = std::make_unique<scripting::ScriptEngine>();
        m_scriptEngine->setHangProbeInstaller([](scripting::ScriptProbe probe) {
            core::diag::HangWatchdog::instance().setScriptProbe(std::move(probe));
        });
#ifdef PETROL_ENABLE_STEAM
        if (auto* steam = network::Steam::instance(); steam && steam->isInitialized())
            network::rpc::RpcManager::instance().setTransport(std::make_unique<network::rpc::SteamP2PTransport>());
#endif
        // Synchronous loading can span many frames' worth of time. Pump ACKs and retransmits
        // from asset reads while game RPCs remain deferred (reduced update path).
        m_previousReadHook = m_packages.exchangeReadHook(
            [this, keepalive = network::rpc::LoadingKeepalive(0.05), inPump = false]() mutable {
                if (m_previousReadHook) m_previousReadHook();
                if (inPump) return;
                auto& rpc = network::rpc::RpcManager::instance();
                const double now = std::chrono::duration<double>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                if (!keepalive.shouldPump(now, rpc.loadingState())) return;
                inPump = true;
                struct EndPump { bool& active; ~EndPump() { active = false; } } endPump{inPump};
                rpc.update();
            });

        core::TimerManager::instance();
        m_session = m_completions.openSession();
        m_scriptEngine->init([this](sol::state_view& state, scripting::ScriptRefRegistry& cleanups) {
            lua::configureLua(state, cleanups, *m_profile, m_saveGameManager, m_basePath, m_parsedStrings,
                              [this](uint64_t path, std::function<void(bool)> callback) {
                                  return m_loader->request(m_session, path, std::move(callback));
                              });
        });
        bootEntrypoint(entrypoint);
    }

    void DieselRuntime::bootEntrypoint(const std::string& entrypoint) {
        if (!entrypoint.empty())
            lua::loadScript(m_scriptEngine->state(), m_basePath + "assets/" + entrypoint + ".lua", m_basePath);
        m_scriptEngine->callCallback("pre_init");
        m_scriptEngine->callCallback("init");
        m_profile->onBootstrapped(*m_scriptEngine);
    }

    void DieselRuntime::closeSession() {
        m_completions.invalidateSession(m_session);
        m_session = 0;
        m_loader->discardRequests();
    }

    void DieselRuntime::resetForExec(const std::string& entrypoint) {
        closeSession();
        ui::gui::Overlay::instance().reset();
        diesel::worldGui().reset();
        m_host.resetSession();
#ifdef PETROL_ENABLE_STEAM
        if (auto* steam = network::Steam::instance()) steam->detachScriptCallbacks();
#endif

        // The in-flight worker only holds package data. It can finish safely
        // while the VM is replaced, and its old completion will be dropped.
        m_scriptEngine->reset(lua::carryGlobal);
        m_session = m_completions.openSession();
        bootEntrypoint(entrypoint);
    }

    void DieselRuntime::shutdown() {
        if (!m_scriptEngine) return;

        closeSession();
        m_scriptEngine->callCallback("destroy");
        ui::gui::Overlay::instance().reset();
        diesel::worldGui().reset();
        m_host.detachSessionCallbacks();
#ifdef PETROL_ENABLE_STEAM
        if (auto* steam = network::Steam::instance()) steam->detachScriptCallbacks();
#endif
        m_scriptEngine.reset();
        m_loader.reset(); // Join the worker before Engine releases the package source.
        render::AnimationStateMachine::setAssetSource(nullptr);
        render::AnimationStateMachine::setClipResolver({});
        m_packages.setReadHook(std::move(m_previousReadHook));

        if (auto* world = core::Scene::instance()) {
            world->clearAssetMetadataHooks();
            world->setSceneGui(nullptr);
        }
        DieselUnitRegistry::instance()->clear();
        DieselUnitMetadataRegistry::instance()->clear();

        auto& rpc = network::rpc::RpcManager::instance();
        rpc.unbind();
        rpc.setTransport(nullptr);
    }

    bool DieselRuntime::quitRequested() const {
        return m_app && m_app->quitRequested();
    }

    bool DieselRuntime::handleSdlEvent(const SDL_Event& event) {
        switch (event.type) {
            case SDL_EVENT_MOUSE_MOTION:
                ui::gui::Overlay::instance().feedMousePosition(event.motion.x, event.motion.y);
                return true;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                ui::gui::Overlay::instance().feedMousePressed(
                    input::MouseController::buttonHash(event.button.button));
                return true;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                ui::gui::Overlay::instance().feedMouseReleased(
                    input::MouseController::buttonHash(event.button.button));
                return true;
            case SDL_EVENT_MOUSE_WHEEL: {
                uint64_t hash = 0;
                if (event.wheel.y > 0)
                    hash = core::math::Hash64::hashString("mouse wheel up", 0);
                else if (event.wheel.y < 0)
                    hash = core::math::Hash64::hashString("mouse wheel down", 0);
                if (hash) {
                    // A wheel notch is a press-only event in Diesel's GUI model. It must not
                    // generate release/click callbacks, or menu code that handles mouse_click as
                    // a left-button action activates the item under the cursor while scrolling.
                    ui::gui::Overlay::instance().feedMousePressed(hash);
                }
                return true;
            }
            case SDL_EVENT_KEY_DOWN: {
                if (!event.key.repeat) {
                    if (event.key.mod & SDL_KMOD_CTRL) {
                        if (event.key.scancode == SDL_SCANCODE_V && SDL_HasClipboardText()) {
                            char *clip = SDL_GetClipboardText();
                            if (clip && *clip) {
                                ui::gui::Overlay::instance().feedEnterText(clip);
                            }
                            SDL_free(clip);
                            return true;
                        }
                    }
                    auto hash = input::KeyboardController::scancodeHash(event.key.scancode);
                    if (hash) ui::gui::Overlay::instance().feedKeyPressed(hash);
                }
                return true;
            }
            case SDL_EVENT_KEY_UP: {
                if (!event.key.repeat) {
                    auto hash = input::KeyboardController::scancodeHash(event.key.scancode);
                    if (hash) ui::gui::Overlay::instance().feedKeyReleased(hash);
                }
                return true;
            }
            case SDL_EVENT_TEXT_INPUT: {
                // Filter out ASCII control characters (0x01-0x1F, 0x7F) from keyboard shortcuts
                if (uint8_t c = static_cast<uint8_t>(event.text.text[0]); c && c < 0x20) {
                    return true;
                }
                ui::gui::Overlay::instance().feedEnterText(event.text.text);
                return true;
            }
            default:
                return false;
        }
    }

    void DieselRuntime::tick(float dt, double totalTime, bool focused) {
        if (m_app->hasPendingExec()) {
            const auto entrypoint = m_app->consumePendingExecPath();
            const auto context = m_app->consumePendingExecContext();
            std::cout << "[DieselRuntime] setup swap: fresh Lua state for entrypoint '"
                      << entrypoint << "' (ctx='" << context << "')" << std::endl;
            resetForExec(entrypoint);
            return;
        }

        {
            PETROL_PROFILE_SCOPE("Diesel::events");
            m_host.pumpPlatformEvents();
#ifdef PETROL_ENABLE_STEAM
            if (auto* steam = network::Steam::instance()) steam->runCallbacks();
#endif
            network::rpc::RpcManager::instance().update();
            scripting::bindings::drainSteamDeferredCallbacks();
            m_completions.pumpCompletions(m_session);
        }

        auto& timers = *core::TimerManager::instance();
        {
            PETROL_PROFILE_SCOPE("Diesel::input");
            // Adopt the requested pause before ticking timers, matching the original frame loop
            // (pause sync happens before the wall/main timer updates). Application pause freezes
            // the pausable/game chain and game_animation; main and wall clocks keep running.
            syncPauseState();
            diesel::timers::update(timers, dt, m_paused);
            m_host.beginInputFrame(dt);
        }

        if (focused != m_prevWindowFocused) {
            m_scriptEngine->callCallback("activate", totalTime, dt);
            m_prevWindowFocused = focused;
        }

        {
            PETROL_PROFILE_SCOPE("Diesel::luaUpdate");
            const auto gameTime = static_cast<float>(diesel::timers::game(timers).time());
            const auto gameDelta = diesel::timers::game(timers).delta_time();
            if (m_paused) {
                // Original paused_update gets the main timer (keeps ticking through pause);
                // paused_end_update below gets the frozen game timer.
                const auto& mainTimer = diesel::timers::mainTimer(timers);
                PETROL_PROFILE_SCOPE("Lua::updateCallbacks");
                m_scriptEngine->callCallback("paused_update", static_cast<float>(mainTimer.time()),
                                             mainTimer.delta_time());
            } else {
                const auto time = gameTime;
                const auto delta = gameDelta;
                scripting::bindings::beginMoverFrame(delta);
                {
                    PETROL_PROFILE_SCOPE("Lua::updateCallbacks");
                    m_scriptEngine->callCallback("update", time, delta);
                }
                {
                    PETROL_PROFILE_SCOPE("Lua::unitExtensions");
                    scripting::bindings::updateUnitExtensions(time, delta);
                }
                {
                    PETROL_PROFILE_SCOPE("Lua::stepMovers");
                    scripting::bindings::stepMovers(delta);
                }
                {
                    PETROL_PROFILE_SCOPE("Lua::physicsEffects");
                    scripting::bindings::tickPhysicsEffects(time, delta);
                }
            }
            {
                PETROL_PROFILE_SCOPE("Lua::inputTriggers");
                scripting::bindings::updateInputTriggers();
            }
        }
        {
            PETROL_PROFILE_SCOPE("Diesel::gui");
            // Menu/HUD animations keep playing while paused: use the raw render delta for
            // GUI workspaces, matching the original unpausable GUI timer.
            const float guiDt = core::guiDelta(dt, m_paused);
            ui::gui::Overlay::instance().update(guiDt);
            diesel::worldGui().update(guiDt);
        }
        {
            PETROL_PROFILE_SCOPE("Diesel::sceneUpdate");
            m_host.updateScene(dt, m_paused);
        }
        if (!m_paused) scripting::bindings::dispatchBodyActivityCallbacks();

        {
            PETROL_PROFILE_SCOPE("Diesel::luaEndFrame");
            const auto gameTime = static_cast<float>(diesel::timers::game(timers).time());
            const auto gameDelta = diesel::timers::game(timers).delta_time();
            if (m_paused) {
                m_scriptEngine->callCallback("paused_end_update", gameTime, gameDelta);
            } else {
                m_scriptEngine->callCallback("end_update", gameTime, gameDelta);
            }

            auto state = m_scriptEngine->state();
            scripting::bindings::updateViewports(state);
            m_scriptEngine->callCallback("render", totalTime, dt);
            // end_frame is dispatched with TimerManager:game() time/delta.
            m_scriptEngine->callCallback("end_frame", gameTime, gameDelta);
        }
    }

    void DieselRuntime::syncPauseState() {
        m_paused = m_app->pauseRequested();
        m_app->setPaused(m_paused);
    }
}
