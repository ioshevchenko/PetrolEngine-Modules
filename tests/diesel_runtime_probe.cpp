#include "diesel/runtime/Application.h"
#include "core/LaunchArguments.hpp"
#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include "core/Package/DirectoryPackageSource.hpp"
#include "core/Package/GameMountRegistry.hpp"
#include "core/Package/IGameMount.hpp"
#include "core/Package/MountManager.hpp"
#include "diesel/formats/ScriptDataWriter.hpp"
#include "diesel/mount/BundleDatabaseFormat.hpp"
#include "diesel/mount/BundlePackageSource.hpp"
#include "diesel/runtime/DieselRuntime.hpp"
#include "diesel/runtime/DieselUnitRegistry.hpp"
#include "diesel/runtime/SystemInfo.hpp"
#include "diesel/runtime/bindings/PetrolBinding.hpp"
#include "diesel/profiles/pd2/Pd2Profile.hpp"
#include "input/InputSystem.hpp"
#include "diesel/network/RpcRegistry.hpp"
#include "scripting/ScriptEngine.hpp"
#include "scripting/ScriptRefRegistry.hpp"

#include <sol/sol.hpp>

#ifdef PETROL_ENABLE_RMLUI
#include "engine/RmlUiScriptBridge.hpp"
#include "rmlui/RmlUiHost.hpp"
#include <SDL3/SDL_mouse.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <format>
#include <random>
#include <semaphore>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
    using namespace std::chrono_literals;
    namespace fs = std::filesystem;
    using namespace core::package;

    const uint64_t stringExtension = core::math::Hash64::hashString("strings", 0);
    const uint64_t stringPath = core::math::Hash64::hashString("probe/localization", 0);
    const uint64_t stringId = core::math::Hash64::hashString("probe_text", 0);
    const uint64_t rpcExtension = core::math::Hash64::hashString("network_settings", 0);
    constexpr char rpcXml[] = R"(<network><message name="probe_rpc"/></network>)";
    constexpr char unitXml[] = R"(<unit><network sync="client"/></unit>)";
    const uint64_t unitExtension = core::math::Hash64::hashString("unit", 0);
    const uint64_t firstUnit = core::math::Hash64::hashString("probe/first", 0);
    const uint64_t secondUnit = core::math::Hash64::hashString("probe/second", 0);

    void require(bool condition, const char* message) {
        if (!condition) throw std::runtime_error(message);
    }

#ifdef PETROL_ENABLE_RMLUI
    core::RmlUiScriptBridge& probeScriptUiBridge() {
        static core::RmlUiScriptBridge bridge;
        return bridge;
    }

    void sendLeftClick(rmlui::RmlUiHost& host, float x, float y) {
        host.update();
        SDL_Event move{};
        move.type = SDL_EVENT_MOUSE_MOTION;
        move.motion.x = x;
        move.motion.y = y;
        host.handleSdlEvent(move);
        SDL_Event down{};
        down.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        down.button.button = SDL_BUTTON_LEFT;
        host.handleSdlEvent(down);
        SDL_Event up{};
        up.type = SDL_EVENT_MOUSE_BUTTON_UP;
        up.button.button = SDL_BUTTON_LEFT;
        host.handleSdlEvent(up);
        host.update();
    }
#endif

    struct Fixture {
        fs::path dir = fs::temp_directory_path() /
            ("petrol_diesel_runtime_" + std::to_string(std::random_device{}()));

        Fixture(uint64_t package, uint64_t rpcPath) {
            require(fs::create_directory(dir), "test directory already exists");
            fs::create_directory(dir / "assets");
            auto db = open("bundle_db.blb");
            DatabaseHeader header{};
            header.languages_offset = sizeof(header);
            header.file_entries_offset = sizeof(header);
            header.file_entries_count = header.file_entries_count_dup = 4;
            write(db, header);
            std::array entries{
                FileEntry{unitExtension, firstUnit, 0, 0, 5, 0},
                FileEntry{unitExtension, secondUnit, 0, 0, 6, 0},
                FileEntry{stringExtension, stringPath, 0, 0, 7, 0},
                FileEntry{rpcExtension, rpcPath, 0, 0, 8, 0}
            };
            std::ranges::sort(entries, [](const FileEntry& a, const FileEntry& b) {
                if (a.extension_hash != b.extension_hash)
                    return a.extension_hash < b.extension_hash;
                return a.path_hash < b.path_hash;
            });
            write(db, entries);

            auto fallbackHeader = open("all_h.bundle");
            write(fallbackHeader, std::array<uint32_t, 5>{20, 0, 0, 16, 0});
            auto sync = std::make_shared<ScriptDataValue>();
            sync->v = std::string("client");
            auto network = std::make_shared<ScriptDataValue>();
            network->v = SDTable{"network", {{"sync", sync}}};
            ScriptDataValue unit;
            unit.v = SDTable{"unit", {{"1", network}}};
            const auto cookedUnit = serializeScriptData(unit, ScriptDataWidth::Bits64);

            constexpr uint32_t size = sizeof(unitXml) - 1;
            const auto stringsStart = size + static_cast<uint32_t>(cookedUnit.size());
            const auto stem = std::format("{:016x}", package);
            auto bundleHeader = open(stem + "_h.bundle");
            constexpr uint32_t stringOffset = 88;
            constexpr char bootText[] = "boot text";
            const uint32_t rpcOffset = stringsStart + stringOffset + sizeof(bootText);
            write(bundleHeader, std::array<uint32_t, 13>{
                52, 4, 4, 16, 0, 5, 0, 6, size, 7, stringsStart, 8, rpcOffset
            });
            auto bundle = open(stem + ".bundle");
            bundle.write(unitXml, size);
            bundle.write(reinterpret_cast<const char*>(cookedUnit.data()), cookedUnit.size());
            write(bundle, std::array<uint64_t, 7>{0, 1, 1, 56, 0, 0, 0});
            write(bundle, std::array<uint64_t, 4>{stringId, 0, stringOffset, 0});
            write(bundle, bootText);
            bundle.write(rpcXml, sizeof(rpcXml) - 1);
        }

        ~Fixture() {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }

        std::ofstream open(const std::string& name) const {
            std::ofstream out;
            out.exceptions(std::ios::badbit | std::ios::failbit);
            out.open(dir / name, std::ios::binary);
            return out;
        }

        template<class T>
        static void write(std::ostream& out, const T& value) {
            out.write(reinterpret_cast<const char*>(&value), sizeof(value));
        }
    };

    class ObservedBundle : public BundlePackageSource {
    public:
        ObservedBundle(const fs::path& dir, bool blockFirst)
            : BundlePackageSource(dir), m_blockFirst(blockFirst) {}

        std::optional<AssetData> read(uint64_t path, uint64_t extension) override {
            if (extension == unitExtension && path == firstUnit) {
                firstReadThread = std::this_thread::get_id();
                firstReadStarted.release();
                if (m_blockFirst && !finishFirstRead.try_acquire_for(8s))
                    return std::nullopt;
            }
            return BundlePackageSource::read(path, extension);
        }

        std::thread::id firstReadThread;
        std::binary_semaphore firstReadStarted{0};
        std::binary_semaphore finishFirstRead{0};

    private:
        bool m_blockFirst;
    };

    class MinimalProfile final : public diesel::IDieselGameProfile {
    public:
        const core::GameProfile& profile() const override {
            static const core::GameProfile data{
                .id = "probe",
                .displayName = "Runtime probe",
                .runtimeId = "diesel",
                .requiredMounts = {},
                .optionalMounts = {}
            };
            return data;
        }

        std::string_view defaultContextPath() const override { return "minimal.xml"; }
        std::string_view networkSettingsPath() const override { return "probe/network"; }
        std::span<const std::string_view> preloadPackages() const override {
            static constexpr std::array<std::string_view, 1> packages{"probe-preload"};
            return packages;
        }
    };

    constexpr char checkProfileBindings[] = R"(
        if expect_pd2 then
            assert(type(Discord.init) == "function")
            assert(type(SocialHubFriends) == "table" and type(ModWorkshop) == "table")
            assert(LightFX == false and type(Distribution.type) == "function")
            assert(type(DistributionMatchmaking) == "table")
        else
            assert(Discord == nil and SocialHubFriends == nil and ModWorkshop == nil)
            assert(LightFX == nil and Distribution == nil and DistributionMatchmaking == nil)
        end
        function init()
            Entitlement = {CheckAndVerifyUserEntitlement = function() return "original" end}
        end
        local function check_bootstrap()
            if expect_pd2 then
                assert(Entitlement.CheckAndVerifyUserEntitlement() == nil)
            else
                assert(Entitlement.CheckAndVerifyUserEntitlement() == "original")
            end
        end
    )";

    void runProbe(bool execDuringRead, bool usePd2Profile) {
        std::unique_ptr<diesel::IDieselGameProfile> profile;
        if (usePd2Profile) {
            profile = diesel::makePd2Profile();
            const auto& data = profile->profile();
            require(data.id == "payday2" && data.displayName == "PAYDAY 2" &&
                    data.runtimeId == "diesel" && data.steamAppId == 218620,
                    "PD2 profile metadata is incorrect");
            require(data.requiredMounts == std::vector<std::string>{"pd2_base", "pd2_mod_overrides"} &&
                    data.optionalMounts == std::vector<std::string>{"pdth"},
                    "PD2 profile mount metadata is incorrect");
            const auto preloads = profile->preloadPackages();
            require(profile->defaultContextPath() == "context.xml" &&
                    profile->networkSettingsPath() == "settings/network" &&
                    preloads.size() == 1 && preloads.front() == "lua-package",
                    "PD2 Diesel startup settings are incorrect");
        } else {
            profile = std::make_unique<MinimalProfile>();
        }

        using core::math::Hash64;
        const auto package = Hash64::swapBytes(Hash64::hashString(usePd2Profile ? "lua-package" : "probe-preload", 0));
        const auto rpcPath = Hash64::hashString(usePd2Profile ? "settings/network" : "probe/network", 0);
        const auto profileFlag = usePd2Profile ? "local expect_pd2 = true\n" : "local expect_pd2 = false\n";
#ifdef PETROL_ENABLE_RMLUI
        const char* uiFlag = "local expect_ui = true\n";
#else
        const char* uiFlag = "local expect_ui = false\n";
#endif
        const char* execFlag = execDuringRead ? "local expect_exec = true\n" : "local expect_exec = false\n";
        Fixture fixture(package, rpcPath);
        // Each probe runs in its own process. Keep save data in the fixture.
#ifdef _WIN32
        require(_putenv_s("LOCALAPPDATA", fixture.dir.string().c_str()) == 0, "could not set save directory");
#elif defined(__APPLE__)
        require(setenv("HOME", fixture.dir.c_str(), 1) == 0, "could not set save directory");
#else
        require(setenv("XDG_DATA_HOME", fixture.dir.c_str(), 1) == 0, "could not set save directory");
#endif
        fixture.open(usePd2Profile ? "probe.xml" : "minimal.xml") << R"(<context>
            <game_name long_name="Runtime probe" short_name="Probe" full_name="Probe"/>
            <script exec="first"/>
            <distribution distribution="epic"/>
        </context>)";
        {
            auto first = fixture.open("assets/first.lua");
            first << profileFlag << uiFlag << execFlag << checkProfileBindings << R"(
            assert(Localizer:lookup(Idstring("probe_text")) == "boot text")
            Localizer:add(Idstring("probe_text"), "selected text")
            first_vm_only = true
            Global.carried = true
            SaveGameManager:save({first_slot = 7, data = {{value = "runtime probe"}}}, function(_, result)
                assert(result[7].status == "OK")
            end)
            assert(SaveGameManager:has_data_in_slot(7))
            assert(type(Petrol) == "table" and type(Petrol.mounts) == "table")
            if expect_ui then
                assert(type(Petrol.ui) == "table")
                local doc = Petrol.ui.load_string([[
<rml><head><style>
body { width: 320px; height: 180px; }
#btn { display: block; position: absolute; left: 0px; top: 0px; width: 100px; height: 40px; }
#label { display: block; }
</style></head><body><div id="btn">Click</div><div id="label">initial</div></body></rml>
                ]])
                assert(doc ~= nil)
                assert(doc:set_text("label", "probe"))
                assert(doc:set_visible("label", false))
                assert(doc:set_visible("label", true))
                assert(doc:on_click("btn", function() end) ~= 0)
                if not expect_exec then doc:close() end
            else
                assert(Petrol.ui == nil)
            end
            Application:set_pause(true)
            local unit = Idstring("unit")
            local name = Idstring("probe/first")
            local pkg = PackageManager:package("probe")
            PackageManager:set_streaming_enabled(true)
            pkg:load_temp_resource(unit, name, function(ok, resource_type, resource_name, package_name)
                check_bootstrap()
                assert(ok and resource_type == unit and resource_name == name and package_name == "probe")
                assert(#PackageManager:all_loaded_unit_data() == 1)
                assert(PackageManager:unit_data(name):network_sync() == "client")
                PackageManager:load("acknowledge")
                Application:quit()
            end, true)
        )";
            if (execDuringRead) first << R"(Application:exec("second", "probe"))";
        }
        fixture.open("assets/second.lua") << profileFlag << uiFlag << execFlag << checkProfileBindings << R"(
            assert(Global.carried and not first_vm_only)
            assert(Localizer:lookup(Idstring("probe_text")) == "selected text")
            assert(type(Petrol) == "table" and type(Petrol.mounts) == "table")
            if expect_ui then
                assert(type(Petrol.ui) == "table")
                local doc = Petrol.ui.load_string([[
<rml><head><style>
body { width: 320px; height: 180px; }
#btn { display: block; position: absolute; left: 0px; top: 0px; width: 100px; height: 40px; }
#label { display: block; }
</style></head><body><div id="btn">Click</div><div id="label">initial</div></body></rml>
                ]])
                assert(doc ~= nil)
                assert(doc:set_text("label", "second"))
                assert(doc:set_visible("label", false))
                doc:close()
            else
                assert(Petrol.ui == nil)
            end
            local savedValue
            SaveGameManager:load({first_slot = 7}, function(_, result)
                assert(result[7].status == "OK")
                savedValue = result[7].data.value
            end)
            assert(savedValue == "runtime probe")
            local name = Idstring("probe/second")
            PackageManager:set_streaming_enabled(true)
            PackageManager:package("probe"):load_temp_resource(Idstring("unit"), name, function(ok)
                check_bootstrap()
                assert(ok and #PackageManager:all_loaded_unit_data() == 1)
                assert(PackageManager:unit_data(name):network_sync() == "client")
                PackageManager:load("acknowledge")
                Application:quit()
            end, true)
        )";

        const auto basePath = fixture.dir.generic_string() + "/";
        auto source = std::make_unique<ObservedBundle>(fixture.dir, execDuringRead);
        auto& observed = *source;
        core::manager::PackageManager packages(std::move(source));
        require(!packages.loaded(package), "PackageManager preloaded the runtime's Lua package");
        input::InputSystem input;
#ifdef PETROL_ENABLE_RMLUI
        core::setScriptUiBridge(&probeScriptUiBridge());
        rmlui::RmlUiHost probeUiHost;
        require(probeUiHost.initHeadless(320, 180), "could not initialize headless RmlUi host");
#endif

        enum class Phase { OutsideFrame, PlatformEvents, Input, Scene };
        auto phase = Phase::OutsideFrame;
        int resets = 0;
        int acknowledgements = 0;
        std::atomic<bool> workerCalledReadHook = false;
        bool callbackInPhase = false;
        bool scenePaused = false;
        const auto mainThread = std::this_thread::get_id();
        packages.setReadHook([&] {
            if (std::this_thread::get_id() != mainThread) {
                workerCalledReadHook = true;
                return;
            }
            if (phase == Phase::OutsideFrame) return; // Entry-point I/O.
            callbackInPhase = phase == Phase::PlatformEvents;
            ++acknowledgements;
        });

        diesel::DieselRuntime runtime(packages, basePath, {
            .pumpPlatformEvents = [&] { phase = Phase::PlatformEvents; },
            .beginInputFrame = [&](float) { phase = Phase::Input; },
            .updateScene = [&](float, bool paused) {
                phase = Phase::Scene;
                scenePaused = paused;
            },
            .resetSession = [&] { ++resets; },
            .detachSessionCallbacks = [] {}
        }, std::move(profile));
        core::LaunchArguments args;
        args.registerArg("o", "", "<file>", "", {});
        args.registerFlag("", "steamMM", "");
        args.registerFlag("d", "debug", "");
        char program[] = "probe";
        char configOption[] = "-o";
        char configFile[] = "probe.xml";
        char forceSteam[] = "--steamMM";
        char debug[] = "--debug";
        char* explicitArgs[] = {program, configOption, configFile, forceSteam, debug};
        char* defaults[] = {program, forceSteam};
        const int argc = usePd2Profile ? 5 : 2;
        auto* argv = usePd2Profile ? explicitArgs : defaults;
        args.parse(argc, argv);
        const auto settings = runtime.configure(args, argc, argv, "russian");
        require(settings.windowName == "Runtime probe" && settings.entrypoint == "first",
                "runtime did not apply the requested context");
        const auto* systemInfo = core::SystemInfo::instance();
        require(systemInfo && systemInfo->distribution() == core::Idstring("EPIC") &&
                systemInfo->matchmaking() == core::Idstring("MM_STEAM") &&
                systemInfo->language() == core::Idstring("russian"),
                "runtime did not apply the matchmaking override and language");
        const auto* app = core::Application::instance();
        require(app && app->argv() == std::vector<std::string>(argv, argv + argc) &&
                app->debug() == usePd2Profile, "runtime did not preserve the launch arguments");
        require(!runtime.quitRequested(), "runtime requested quit before Lua did");
        require(packages.loaded(package) && packages.has(firstUnit, unitExtension) &&
                packages.has(secondUnit, unitExtension), "runtime did not preload its Lua package");
        auto& rpc = network::rpc::RpcRegistry::instance();
        rpc.clear();
        runtime.loadStartupAssets(nullptr);
        require(rpc.idOf("probe_rpc") == 0,
                "runtime did not load the package's RPC catalog");
        runtime.start(settings.entrypoint);
        require(observed.firstReadStarted.try_acquire_for(5s), "worker never read the mounted bundle");
        require(observed.firstReadThread != mainThread, "bundle read ran on the main thread");
        require(!diesel::DieselUnitRegistry::instance()->unitData(firstUnit), "worker published metadata without a frame");

        if (execDuringRead) {
            require(app->hasPendingExec(), "Lua did not request Application:exec");
            runtime.tick(0.01f, 0.01, true);
            require(resets == 1 && phase == Phase::OutsideFrame, "exec must replace the VM before pumping events");
            require(packages.loaded(package), "exec closed the mounted bundle");
#ifdef PETROL_ENABLE_RMLUI
            require(probeUiHost.scriptCallbackCount() == 0,
                    "Application:exec left Lua callbacks attached to RmlUi");
#endif
            observed.finishFirstRead.release();
        }

        const auto deadline = std::chrono::steady_clock::now() + 5s;
        double now = 0.01;
        while (acknowledgements == 0 && std::chrono::steady_clock::now() < deadline) {
            now += 0.01;
            runtime.tick(0.01f, now, true);
            std::this_thread::sleep_for(1ms);
        }
        require(acknowledgements == 1 && callbackInPhase, "expected one callback before input and Lua update");
        require(!workerCalledReadHook, "worker invoked the main-thread package read hook");
        require(scenePaused, "paused frames must deliver completions");
        require(runtime.quitRequested(), "Lua quit did not reach the runtime interface");
        if (execDuringRead) {
            require(!diesel::DieselUnitRegistry::instance()->unitData(firstUnit), "stale completion published metadata in the new session");
            require(diesel::DieselUnitRegistry::instance()->unitData(secondUnit) != nullptr, "new session could not read the open bundle");
        }
    }
}

int runDieselRuntimeProbe(bool execDuringRead) {
    try {
        runProbe(execDuringRead, false);
        runProbe(execDuringRead, true);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Diesel runtime probe: %s\n", e.what());
        return 1;
    }
}

namespace {
    class ProbeGameMount final : public core::package::IGameMount {
    public:
        explicit ProbeGameMount(fs::path directory) : m_directory(std::move(directory)) {}

        std::string_view id() const override { return "probe"; }
        std::string_view title() const override { return "Probe Mount"; }
        uint32_t steamAppId() const override { return 0; }
        void initialize(const core::package::GameDiscoveryContext&) override {}
        bool isInstalled() const override {
            std::error_code error;
            return fs::is_directory(m_directory, error);
        }
        const fs::path& installDirectory() const override { return m_directory; }
        std::shared_ptr<core::package::IPackageSource> mount() override {
            return std::make_shared<DirectoryPackageSource>(m_directory);
        }
        void unmount() noexcept override {}

    private:
        fs::path m_directory;
    };

    constexpr char probeRml[] = R"RML(
<rml>
    <head>
        <style>
            body { width: 320px; height: 180px; }
            #btn { display: block; position: absolute; left: 0px; top: 0px; width: 100px; height: 40px; }
            #label { display: block; width: 120px; height: 32px; }
        </style>
    </head>
    <body>
        <div id="btn">Click</div>
        <div id="label">initial</div>
    </body>
</rml>
)RML";
}

int runPetrolBindingsProbe() {
    fs::path directory = fs::temp_directory_path() /
        ("petrol_bindings_" + std::to_string(std::random_device{}()));
    try {
        require(fs::create_directory(directory), "could not create probe directory");
        fs::create_directories(directory / "probe");
        {
            std::ofstream(directory / "probe" / "asset.txt") << "probe asset";
            std::ofstream(directory / "panel.rml") << probeRml;
        }

        auto mountSource = std::make_unique<core::package::MountManager>(
            core::package::PackageFormat::Directory);
        core::manager::PackageManager packages(std::move(mountSource));
        auto* registry = packages.gameMounts();
        require(registry != nullptr, "PackageManager did not expose a game mount registry");
        require(registry->registerMount(std::make_unique<ProbeGameMount>(directory)),
                "could not register the probe game mount");
        registry->discoverAll();

#ifdef PETROL_ENABLE_RMLUI
        core::setScriptUiBridge(&probeScriptUiBridge());
#endif
        scripting::ScriptEngine script;
        script.init([](sol::state_view& view, scripting::ScriptRefRegistry& cleanups) {
            scripting::bindings::registerPetrol(view, cleanups);
        });
        const auto runLua = [&](std::string_view code) {
            auto result = script.state().safe_script(code, sol::script_pass_on_error);
            if (!result.valid()) {
                sol::error error = result;
                throw std::runtime_error(std::string("Lua probe failed: ") + error.what());
            }
        };

        runLua(R"(
            assert(type(Petrol) == "table")
            assert(type(Petrol.mounts) == "table")
            local list = Petrol.mounts.list()
            assert(#list == 1)
            local mount = list[1]
            assert(mount.id == "probe" and mount.title == "Probe Mount")
            assert(mount.installed == true and mount.mounted == false)
            assert(Petrol.mounts.is_installed("probe"))
            assert(not Petrol.mounts.is_mounted("probe"))
            assert(not Petrol.mounts.has_asset("probe", "probe/asset", "txt"))
            assert(Petrol.mounts.enable("probe", 5))
            assert(Petrol.mounts.is_mounted("probe"))
            assert(Petrol.mounts.list()[1].mounted == true)
            assert(Petrol.mounts.has_asset("probe", "probe/asset", "txt"))
            assert(not Petrol.mounts.has_asset("probe", "probe/missing", "txt"))
            assert(Petrol.mounts.disable("probe"))
            assert(not Petrol.mounts.is_mounted("probe"))
            assert(not Petrol.mounts.has_asset("probe", "probe/asset", "txt"))
            assert(not Petrol.mounts.is_installed("missing"))
            assert(not Petrol.mounts.enable("missing"))
            assert(not Petrol.mounts.disable("missing"))
        )");

#ifdef PETROL_ENABLE_RMLUI
        rmlui::RmlUiHost host;
        require(host.initHeadless(320, 180), "could not initialize headless RmlUi host");
        host.setInputMode(rmlui::UiInputMode::Interactive);
        const auto rmlPath = (directory / "panel.rml").generic_string();
        const auto inlineScript = std::string("assert(type(Petrol.ui) == \"table\")\n") +
            "local doc = Petrol.ui.load([[" + rmlPath + "]])\n"
            R"(
                assert(doc ~= nil)
                assert(doc:set_text("label", "loaded"))
                assert(doc:set_visible("label", false))
                assert(doc:set_visible("label", true))
                assert(not doc:set_text("missing", "ignored"))
                doc:close()
            )";
        runLua(inlineScript);

        runLua(std::string("local doc = Petrol.ui.load_string([[") + probeRml + R"(
                ]])
                assert(doc ~= nil)
                assert(doc:set_text("label", "safe <text> & more"))
                assert(doc:set_visible("label", false))
                assert(doc:set_visible("label", true))
                ui_clicks = 0
                ui_callback = doc:on_click("btn", function() ui_clicks = ui_clicks + 1 end)
                assert(ui_callback ~= 0)
                ui_doc = doc
            )");
        require(host.scriptCallbackCount() == 1, "Lua UI callback was not registered");
        host.update();
        sendLeftClick(host, 10.f, 10.f);
        const int clickCount = script.state()["ui_clicks"];
        require(clickCount == 1, "Lua UI click callback did not fire");
        runLua("ui_doc:close(); ui_doc = nil");
        require(host.scriptCallbackCount() == 0, "closeDocument did not clear Lua UI callbacks");
        sendLeftClick(host, 10.f, 10.f);
        const int clickCountAfterClose = script.state()["ui_clicks"];
        require(clickCountAfterClose == 1, "closed Lua UI document still fired clicks");

        runLua(std::string("local doc = Petrol.ui.load_string([[") + probeRml + R"(
                ]])
                assert(doc ~= nil)
                ui_reset_clicks = 0
                assert(doc:on_click("btn", function() ui_reset_clicks = ui_reset_clicks + 1 end) ~= 0)
                ui_reset_doc = doc
            )");
        require(host.scriptCallbackCount() == 1, "Lua UI callback was not registered before reset");
        script.reset();
        require(host.scriptCallbackCount() == 0, "ScriptEngine reset left Lua callbacks attached to RmlUi");
        sendLeftClick(host, 10.f, 10.f);

        runLua(std::string("assert(type(Petrol.ui) == \"table\")\n") +
            "local doc = Petrol.ui.load_string([[" + probeRml + R"(
                ]])
                assert(doc ~= nil)
                assert(doc:set_text("label", "new vm"))
                ui_new_clicks = 0
                assert(doc:on_click("btn", function() ui_new_clicks = ui_new_clicks + 1 end) ~= 0)
                ui_new_doc = doc
            )");
        host.update();
        sendLeftClick(host, 10.f, 10.f);
        const int newClickCount = script.state()["ui_new_clicks"];
        require(newClickCount == 1, "Lua UI callback did not work after reset");
        runLua("ui_new_doc:close(); ui_new_doc = nil");
        require(host.scriptCallbackCount() == 0, "closing the new VM UI document leaked callbacks");
        host.shutdown();
        require(rmlui::RmlUiHost::active() == nullptr, "shutdown did not clear the active RmlUi host");
#else
        runLua("assert(Petrol.ui == nil)");
#endif
        std::error_code error;
        fs::remove_all(directory, error);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Petrol bindings probe: %s\n", e.what());
        std::error_code error;
        fs::remove_all(directory, error);
        return 1;
    }
}
