#include "PetrolBinding.hpp"

#include "ScriptCallbackBinding.hpp"

#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include "core/Math/Vector3.hpp"
#include "core/Package/GameMountRegistry.hpp"
#include "core/ScriptUiBridge.hpp"
#include "engine/ManagedSceneRuntime.hpp"
#include "scripting/ScriptRefRegistry.hpp"

#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <unordered_set>

namespace scripting::bindings {
    namespace {
        core::package::GameMountRegistry* activeMountRegistry() {
            auto* packages = core::manager::PackageManager::instance();
            return packages ? packages->gameMounts() : nullptr;
        }

        std::string stringArg(const sol::object& object) {
            if (object.get_type() == sol::type::string)
                return object.as<std::string>();
            return {};
        }

        bool readVector(const sol::object& object, core::math::Vector3& out) {
            if (object.is<core::math::Vector3>()) {
                out = object.as<core::math::Vector3>();
                return true;
            }
            if (object.get_type() != sol::type::table) return false;
            const sol::table table = object.as<sol::table>();
            const sol::object x = table[1];
            const sol::object y = table[2];
            const sol::object z = table[3];
            if (x.get_type() != sol::type::number || y.get_type() != sol::type::number ||
                z.get_type() != sol::type::number)
                return false;
            out = core::math::Vector3(x.as<float>(), y.as<float>(), z.as<float>());
            return true;
        }

        std::vector<uint64_t> g_petrolUiCallbacks;

        struct PetrolUiDocument {
            uint64_t docId = 0;
        };
    }

    void registerPetrol(sol::state_view& lua, scripting::ScriptRefRegistry& cleanups) {
        sol::object existing = lua["Petrol"];
        sol::table petrol = existing.valid() && existing.get_type() == sol::type::table
            ? existing.as<sol::table>()
            : lua.create_table();
        lua["Petrol"] = petrol;

        sol::table mounts = lua.create_table();
        mounts["list"] = [](sol::this_state ts) -> sol::table {
            sol::state_view view(ts);
            sol::table result = view.create_table();
            auto* registry = activeMountRegistry();
            if (!registry) return result;
            int index = 1;
            for (const auto& status : registry->listMounts()) {
                sol::table item = view.create_table();
                item["id"] = status.id;
                item["title"] = status.title;
                item["installed"] = status.installed;
                item["mounted"] = status.mounted;
                result[index++] = item;
            }
            return result;
        };
        mounts["is_installed"] = [](const std::string& id) {
            auto* registry = activeMountRegistry();
            return registry && registry->isInstalled(id);
        };
        mounts["is_mounted"] = [](const std::string& id) {
            auto* registry = activeMountRegistry();
            return registry && registry->sourceFor(id) != nullptr;
        };
        mounts["enable"] = [](const std::string& id, sol::optional<int> priority) {
            auto* registry = activeMountRegistry();
            if (!registry) return false;
            try {
                return registry->enableMount(id, priority.value_or(0));
            } catch (const std::exception& error) {
                std::fprintf(stderr, "[Petrol.mounts] enable('%s') failed: %s\n",
                             id.c_str(), error.what());
                return false;
            }
        };
        mounts["disable"] = [](const std::string& id) {
            auto* registry = activeMountRegistry();
            return registry && registry->disableMount(id);
        };
        mounts["has_asset"] = [](const std::string& mountId, const sol::object& path,
                                 const sol::object& extension) {
            auto* registry = activeMountRegistry();
            if (!registry) return false;
            const auto source = registry->sourceFor(mountId);
            if (!source) return false;
            const std::string pathString = stringArg(path);
            const std::string extString = stringArg(extension);
            if (pathString.empty() || extString.empty()) return false;
            return source->has(core::math::Hash64::hashString(pathString, 0),
                               core::math::Hash64::hashString(extString, 0));
        };
        petrol["mounts"] = mounts;

        auto sceneTokens = std::make_shared<std::unordered_set<uint64_t>>();
        sol::table scene = lua.create_table();
        scene["instantiate"] = [sceneTokens](const std::string& uri) -> uint64_t {
            auto& runtime = core::managedSceneRuntime();
            if (!runtime.hasSceneInstanceSink() || uri.empty() || uri.size() > INT32_MAX)
                return 0;
            const uint64_t token = runtime.instantiateManagedScene(
                uri.data(), static_cast<int32_t>(uri.size()));
            if (token != 0) sceneTokens->insert(token);
            return token;
        };
        scene["destroy"] = [sceneTokens](uint64_t token) -> bool {
            if (token == 0) return false;
            sceneTokens->erase(token);
            return core::managedSceneRuntime().destroyManagedScene(token);
        };
        scene["try_interact"] = [](sol::object originObject, sol::object directionObject,
                                   sol::optional<float> maxDistance) -> bool {
            core::math::Vector3 origin, direction;
            if (!readVector(originObject, origin) || !readVector(directionObject, direction))
                return false;
            const float distance = maxDistance.value_or(200.f);
            auto& runtime = core::managedSceneRuntime();
            if (!runtime.hasInteractSink()) return false;
            return runtime.interact(origin.x, origin.y, origin.z,
                                    direction.x, direction.y, direction.z, distance);
        };
        petrol["scene"] = scene;
        cleanups.add("petrol-scene", [sceneTokens] {
            auto& runtime = core::managedSceneRuntime();
            for (const uint64_t token : *sceneTokens)
                runtime.destroyManagedScene(token);
            sceneTokens->clear();
        });

        if (core::scriptUiBridge() == nullptr) {
            return;
        }

        lua.new_usertype<PetrolUiDocument>(
            "PetrolUiDocument",
            sol::no_constructor,
            "set_text", [](PetrolUiDocument& self, const std::string& elementId,
                           const std::string& text) {
                auto* bridge = core::scriptUiBridge();
                return bridge && self.docId != 0 && bridge->setElementText(self.docId, elementId, text);
            },
            "set_visible", [](PetrolUiDocument& self, const std::string& elementId, bool visible) {
                auto* bridge = core::scriptUiBridge();
                return bridge && self.docId != 0 &&
                    bridge->setElementVisible(self.docId, elementId, visible);
            },
            "on_click", [](PetrolUiDocument& self, const std::string& elementId,
                           sol::protected_function callback, sol::this_state ts) -> uint64_t {
                auto* bridge = core::scriptUiBridge();
                if (!bridge || self.docId == 0) return 0;
                auto handle = ownScriptCallback<void()>(ts, std::move(callback));
                if (!handle.valid()) return 0;
                const uint64_t id = bridge->addClickCallback(self.docId, elementId, [handle]() { handle(); });
                if (id != 0) g_petrolUiCallbacks.push_back(id);
                return id;
            },
            "close", [](PetrolUiDocument& self) {
                if (self.docId == 0) return;
                if (auto* bridge = core::scriptUiBridge()) bridge->closeDocument(self.docId);
                self.docId = 0;
            }
        );

        sol::table ui = lua.create_table();
        ui["load"] = [](sol::this_state ts, const std::string& path) -> sol::object {
            auto* bridge = core::scriptUiBridge();
            if (!bridge) return sol::nil;
            const uint64_t docId = bridge->loadDocument(path);
            if (docId == 0) return sol::nil;
            return sol::make_object(sol::state_view(ts), PetrolUiDocument{docId});
        };
        ui["load_string"] = [](sol::this_state ts, const std::string& rml) -> sol::object {
            auto* bridge = core::scriptUiBridge();
            if (!bridge) return sol::nil;
            const uint64_t docId = bridge->loadDocumentFromMemory(rml);
            if (docId == 0) return sol::nil;
            return sol::make_object(sol::state_view(ts), PetrolUiDocument{docId});
        };
        petrol["ui"] = ui;

        cleanups.add("petrol-ui", [] { clearPetrolCallbacks(); });
    }

    void clearPetrolCallbacks() {
        // Remove only callbacks registered by Lua Petrol.ui so C# overlays (e.g. Petrol.DebugOverlay)
        // keep their RmlUi click handlers across Application:exec / session resets.
        if (auto* bridge = core::scriptUiBridge()) {
            for (const uint64_t id : g_petrolUiCallbacks)
                bridge->removeCallback(id);
        }
        g_petrolUiCallbacks.clear();
    }
}
