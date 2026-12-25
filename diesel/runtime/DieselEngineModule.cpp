#include "DieselEngineModule.hpp"

#include "DieselRuntime.hpp"
#include "bindings/NavSystemAccess.hpp"
#include "input/Pd2InputLayout.hpp"
#include "diesel/formats/DieselEngineProviders.hpp"
#include "diesel/formats/DieselShaderResolver.hpp"
#include "diesel/mount/PackageSourceFactory.hpp"
#include "diesel/profiles/pd2/Pd2Mounts.hpp"
#include "diesel/profiles/pd2/Pd2Profile.hpp"
#include "diesel/ui/Overlay.hpp"

#include "core/Diagnostics/FrameProfiler.hpp"
#include "core/LaunchArguments.hpp"
#include "core/Package/GameMountRegistry.hpp"
#include "core/Package/MountManager.hpp"
#include "engine/EngineModule.hpp"
#include "engine/GameMode.hpp"
#include "render/DiligentRenderer.hpp"

#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace diesel {
    namespace {
        void discoverConfiguredMounts(core::package::GameMountRegistry& registry) {
            if (std::filesystem::exists("config/mounts.json")) {
                registry.loadConfig("config/mounts.json");
            } else if (std::filesystem::exists("mounts.json")) {
                registry.loadConfig();
            }
            registry.discoverAll();
        }

        struct ModeLaunchPaths {
            std::filesystem::path assetsDir;
            std::filesystem::path installDir;
        };

        ModeLaunchPaths selectDieselLaunchPaths(const core::GameModeManifest& mode,
                                                const core::LaunchArguments& args,
                                                const std::string& basePath) {
            namespace fs = std::filesystem;
            using namespace core::package;

            const auto report = [&mode](const char* source, const fs::path& dir) {
                const auto path = dir.u8string();
                std::cout << "[startup] Mode '" << mode.id << "' assets (" << source << "): "
                          << reinterpret_cast<const char*>(path.c_str()) << '\n';
            };

            const auto explicitAssets = args.getValue("assets");
            if (!explicitAssets.empty()) {
                fs::path dir(std::u8string(explicitAssets.begin(), explicitAssets.end()));
                report("explicit --assets", dir);
                return {std::move(dir), {}};
            }
            if (!mode.assetsDir.empty()) {
                report("mode.json", mode.assetsDir);
                return {mode.assetsDir, {}};
            }

            const fs::path base(std::u8string(basePath.begin(), basePath.end()));
            for (const auto& dir : {base, base / "assets"}) {
                if (hasDieselPackageIndex(dir)) {
                    report("local", dir);
                    return {dir, {}};
                }
            }

            if (mode.mounts.empty())
                throw std::runtime_error("Diesel game mode '" + mode.id + "' declares no mounts");

            MountManager manager;
            GameMountRegistry registry(manager);
            registry.registerMount(makePd2Mount());
            registry.registerMount(makePdthMount());
            registry.registerMount(makeRaidMount());
            discoverConfiguredMounts(registry);
            for (const auto& mountId : mode.mounts) {
                for (const auto& mount : registry.listMounts()) {
                    if (mount.id != mountId || !mount.installed) continue;
                    auto dir = mount.installDir / "assets";
                    if (hasDieselPackageIndex(dir)) {
                        report("game mount", dir);
                        return {std::move(dir), mount.installDir};
                    }
                    if (hasDieselPackageIndex(mount.installDir)) {
                        report("game mount", mount.installDir);
                        return {mount.installDir, {}};
                    }
                    throw std::runtime_error("Mount " + mountId + " has no package index in " + dir.string() +
                                             ". Expected crates.properties, bundle_db.blb or all.blb.");
                }
            }
            throw std::runtime_error("No local assets found for game mode '" + mode.id +
                                     "' and none of its mounts are installed.");
        }

        std::unique_ptr<IDieselGameProfile> makeProfile(const std::string& profileId,
                                                        const std::string& modeId) {
            if (profileId == "pd2") return makePd2Profile();
            throw std::runtime_error("Unsupported Diesel profile '" + profileId +
                                     "' in game mode '" + modeId + "'");
        }
    }

    void registerDieselModule(core::EngineModuleRegistry& modules) {
        modules.registerLaunchArguments([](core::LaunchArguments& args) {
            registerLaunchArguments(args);
        });

        modules.registerMountProvider([](core::package::GameMountRegistry& registry,
                                         uint64_t languageHash) {
            registry.registerMount(core::package::makePd2Mount(languageHash));
            registry.registerMount(core::package::makePdthMount(languageHash));
            registry.registerMount(core::package::makeRaidMount(languageHash));
        });

        modules.registerStartupHook([] {
            registerDieselEngineProviders();
            registerPd2InputLayout();
        });

        modules.registerRuntime("diesel", [](const core::RuntimeModuleContext& context) {
            auto paths = selectDieselLaunchPaths(context.mode, context.args, context.basePath);

            core::RuntimeModuleResolution resolution;
            resolution.assetsDir = std::move(paths.assetsDir);
            resolution.mountAssetsDir = resolution.assetsDir;
            resolution.hideCursor = true;
            resolution.makePackageSource = core::package::makePd2OverlayMounts;
            resolution.makeRuntime =
                [installDir = paths.installDir,
                 profileId = context.mode.profile,
                 modeId = context.mode.id](core::manager::PackageManager& packages,
                                           const std::string& basePath,
                                           core::GameRuntimeHost host) {
                    auto runtimeProfile = makeProfile(profileId, modeId);
                    return std::make_unique<DieselRuntime>(
                        packages, basePath, std::move(host), std::move(runtimeProfile), installDir);
                };
            return resolution;
        });

        modules.registerRuntimeOverlayRenderer([](render::DiligentRenderer& renderer) {
            PETROL_PROFILE_SCOPE("GUI::draw");
            ui::gui::Overlay::instance().draw(renderer);
        });
    }

    bool DieselEngineModule::initialize(core::EngineModuleRegistry* modules) {
        if (modules == nullptr) return false;
        // Register the shader descriptor resolver while the module is being initialized so
        // it is owned by module "diesel" and removed before the DLL is unloaded.
        registerDieselShaderResolver();
        registerDieselModule(*modules);
        return true;
    }

    void DieselEngineModule::shutdown() {
        // Release navigation state (including pending search callbacks that hold sol:: objects)
        // before the module is unloaded and before any Lua state teardown can outlive it.
        scripting::bindings::navSys().reset();
        input::resetActiveInputLayout();
        unregisterDieselEngineProviders();
    }
}

extern "C" PETROL_MODULE_EXPORT core::PetrolCppModuleDescriptor petrol_module_descriptor() {
    return {PETROL_BUILD_ID, "diesel",
            []() -> core::IEngineModule* { return new diesel::DieselEngineModule(); },
            [](core::IEngineModule* module) { delete module; }};
}
