#include "PackageManagerBinding.hpp"
#include "ScriptCallbackBinding.hpp"

#include "core/Idstring.hpp"
#include "core/Math/Hash64.hpp"
#include "core/Math/Vector3.hpp"
#include "core/Math/Quaternion.hpp"
#include "core/Manager/PackageManager.hpp"
#include "diesel/runtime/DieselUnitRegistry.hpp"
#include "diesel/formats/ScriptDataParser.hpp"
#include "diesel/world/UnitNetworkSpec.hpp"

#include <variant>

namespace scripting::bindings {

    // Рекурсивная конвертация C++ ScriptDataValue → sol::object
    static sol::object sdToLua(const std::shared_ptr<core::package::ScriptDataValue>& node,
                               sol::state_view lua) {
        if (!node) return sol::make_object(lua, sol::nil);

        using namespace core::package;

        return std::visit([&](auto&& val) -> sol::object {
            using T = std::decay_t<decltype(val)>;

            if constexpr (std::is_same_v<T, std::nullptr_t>) {
                return sol::make_object(lua, sol::nil);
            } else if constexpr (std::is_same_v<T, bool>) {
                return sol::make_object(lua, val);
            } else if constexpr (std::is_same_v<T, float>) {
                return sol::make_object(lua, val);
            } else if constexpr (std::is_same_v<T, std::string>) {
                return sol::make_object(lua, val);
            } else if constexpr (std::is_same_v<T, uint64_t>) {
                // Idstring-typed script_data value. Return it as an Idstring usertype, NOT a Lua
                // number: a 64-bit hash overflows lua_Integer (32-bit on win32) and SOL_SAFE_NUMERICS
                // throws "number out of range". Idstring(uint64) reconstructs from the stored hash.
                return sol::make_object(lua, core::Idstring(val));
            } else if constexpr (std::is_same_v<T, SDVector>) {
                return sol::make_object(lua, core::math::Vector3(val.x, val.y, val.z));
            } else if constexpr (std::is_same_v<T, SDQuaternion>) {
                return sol::make_object(lua, core::math::Quaternion(val.x, val.y, val.z, val.w));
            } else if constexpr (std::is_same_v<T, SDTable>) {
                sol::table t = lua.create_table();
                if (!val.meta.empty())
                    t["_meta"] = val.meta;
                for (auto& [key, child] : val.entries) {
                    // Числовые ключи ("1","2",...) → int для ipairs()
                    char* end = nullptr;
                    long num = std::strtol(key.c_str(), &end, 10);
                    if (end != key.c_str() && *end == '\0' && num >= 1) {
                        t[static_cast<int>(num)] = sdToLua(child, lua);
                    } else {
                        t[key] = sdToLua(child, lua);
                    }
                }
                return t;
            } else {
                return sol::make_object(lua, sol::nil);
            }
        }, node->v);
    }

    // PD2 Lua passes both Idstrings and plain strings to PackageManager methods.
    // PackageManager::load/unload/loaded/package_exists use the swapped hash
    // (the one used for bundle filenames on disk).
    static uint64_t toPackageHash(const sol::object& obj) {
        if (obj.is<core::Idstring>()) return obj.as<core::Idstring>().hash();
        if (obj.is<std::string>()) return core::Idstring(obj.as<std::string>()).hash();
        return 0;
    }

    // DB-style raw hash for has() which goes through bundle_db
    static uint64_t toRawHash(const sol::object& obj) {
        if (obj.is<core::Idstring>()) return obj.as<core::Idstring>().raw_hash();
        if (obj.is<std::string>()) return core::math::Hash64::hashString(obj.as<std::string>(), 0);
        return 0;
    }

    // Build the Lua-side unit_data object (DSLUnitData equivalent) the sequence
    // manager queries: :name(), :sequence_manager_filename(), :material_config().
    // Filenames are returned as Idstrings built from their path strings so the
    // hashes match DB:has / script_data and tostring()/key() stay meaningful.
    static sol::table makeUnitData(sol::state_view lua,
                                   const diesel::DieselUnitRegistry::UnitDataRecord& rec) {
        sol::table ud = lua.create_table();
        core::Idstring name = rec.name;
        std::string seq = rec.sequenceManagerFile;
        std::string mat = rec.materialConfig;
        ud["name"] = [name](sol::object) -> core::Idstring { return name; };
        ud["sequence_manager_filename"] = [seq](sol::object, sol::this_state ts) -> sol::object {
            if (seq.empty()) return sol::nil;
            return sol::make_object(sol::state_view(ts), core::Idstring(seq));
        };
        ud["material_config"] = [mat](sol::object, sol::this_state ts) -> sol::object {
            if (mat.empty()) return sol::nil;
            return sol::make_object(sol::state_view(ts), core::Idstring(mat));
        };
        // WorldDefinition:make_unit on a client: anything but "none"/"client" is network-spawned
        // by the host instead of locally.
        std::string sync = rec.networkSync.empty() ? std::string("none") : rec.networkSync;
        ud["network_sync"] = [sync](sol::object) -> std::string { return sync; };
        return ud;
    }

    void registerPackageManager(sol::state_view &lua, diesel::lua::TempUnitRequest requestTempUnit) {
        auto streamingEnabled = std::make_shared<bool>(false);
        lua.new_usertype<core::manager::PackageManager>(
            "PackageManager",
            sol::no_constructor,

            "load", [](core::manager::PackageManager &self, sol::object pkg) {
                try {
                    self.load(toPackageHash(pkg));
                } catch (const std::exception& e) {
                    std::printf("[PM] load FAILED: %s\n", e.what());
                }
            },
            // Like load(), but the engine skips entries rejected by a blacklist predicate.
            // We load the whole package (filtering is only a streaming optimization) and
            // ignore the predicate argument.
            "load_filtered", [](core::manager::PackageManager &self, sol::object pkg, sol::variadic_args) {
                try {
                    self.load(toPackageHash(pkg));
                } catch (const std::exception& e) {
                    std::printf("[PM] load_filtered FAILED: %s\n", e.what());
                }
            },
            "unload", [](core::manager::PackageManager &self, sol::object pkg) {
                self.unload(toPackageHash(pkg));
            },
            "loaded", [](core::manager::PackageManager &self, sol::object pkg) -> bool {
                return self.loaded(toPackageHash(pkg));
            },
            "has", [](core::manager::PackageManager &self, sol::object ext,
                      sol::object path) -> bool {
                return self.has(toRawHash(path), toRawHash(ext));
            },
            "package_exists", [](core::manager::PackageManager &self, sol::object pkg) -> bool {
                return self.package_exists(toPackageHash(pkg));
            },

            "script_data", [](core::manager::PackageManager &self, sol::object ext_obj,
                              sol::object path_obj, sol::this_state ts) -> sol::object {
                sol::state_view l(ts);

                uint64_t path_hash = toRawHash(path_obj);
                uint64_t ext_hash  = toRawHash(ext_obj);

                auto bytes = self.read(path_hash, ext_hash);
                if (!bytes || bytes->empty()) {
                    sol::table t = l.create_table();
                    t["data"] = l.create_table();
                    return t;
                }

                auto root = core::package::parseScriptData(*bytes);
                if (!root) {
                    sol::table t = l.create_table();
                    t["data"] = l.create_table();
                    return t;
                }

                return sdToLua(root, l);
            },
            "set_resource_loaded_clbk", [](core::manager::PackageManager &self, sol::object ext,
                                           sol::object cb, sol::this_state ts) {
                const uint64_t ext_hash = toRawHash(ext);
                auto* registry = diesel::DieselUnitRegistry::instance();
                if (!cb.valid() || cb == sol::nil) {
                    registry->clearResourceLoadedCallback(ext_hash);
                    return;
                }
                auto handle = ownScriptCallback<void(const core::Idstring &, const core::Idstring &)>(ts,
                    [fn = cb.as<sol::protected_function>()](const core::Idstring &type, const core::Idstring &name) {
                        auto r = fn(type, name);
                        if (!r.valid()) {
                            sol::error err = r;
                            std::printf("[PM] resource_loaded_clbk error: %s\n", err.what());
                        }
                    });
                registry->setResourceLoadedCallback(ext_hash,
                    [handle](const core::Idstring &type, const core::Idstring &name) { handle(type, name); });
            },
            "set_streaming_enabled", [streamingEnabled](core::manager::PackageManager &, bool enabled) {
                *streamingEnabled = enabled;
            },
            "all_loaded_unit_data", [](core::manager::PackageManager &self, sol::this_state ts) -> sol::table {
                sol::state_view l(ts);
                sol::table arr = l.create_table();
                int i = 1;
                auto* registry = diesel::DieselUnitRegistry::instance();
                for (auto &[k, rec] : registry->allUnitData())
                    arr[i++] = makeUnitData(l, rec);
                return arr;
            },
            "unit_data", [](core::manager::PackageManager &self, sol::object name,
                            sol::this_state ts) -> sol::object {
                const uint64_t hash = toRawHash(name);
                auto* registry = diesel::DieselUnitRegistry::instance();
                const auto *rec = registry->unitData(hash);
                // Not spawned yet, or spawned before its <network> was read: answer from the .unit
                // itself. A client's WorldDefinition:make_unit asks network_sync() BEFORE spawning
                // every level static, and a nil here aborted the client's level load.
                if (!rec || rec->networkSync.empty()) {
                    const auto unitFile = self.read(hash, core::math::Hash64::hashString("unit", 0));
                    if (!unitFile) {
                        if (!rec) return sol::nil;
                        return makeUnitData(sol::state_view(ts), *rec);
                    }
                    {
                        const auto spec = parseUnitNetworkFromUnitFile(*unitFile);
                        registry->setUnitNetworkSync(core::Idstring(hash), unitNetworkSyncMode(spec),
                                                     spec ? spec->remoteUnit : std::string{});
                    }
                    rec = registry->unitData(hash);
                }
                return makeUnitData(sol::state_view(ts), *rec);
            },

            "package", [streamingEnabled, requestTempUnit](core::manager::PackageManager &,
                                                           sol::object name, sol::this_state ts) {
                sol::state_view l(ts);
                sol::table pkg = l.create_table();
                // The package name is the string key DynamicResourceManager uses
                // (key = package_name .. name:key() .. type:key()); capture it so the
                // completion callback can echo it back unchanged.
                std::string pkgName = name.is<std::string>() ? name.as<std::string>() : std::string{};
                pkg["load_temp_resource"] = [pkgName, streamingEnabled, requestTempUnit](
                    sol::table, sol::object resource_type, sol::object resource_name,
                    sol::object complete_clbk, sol::this_state state, sol::variadic_args) {
                    if (complete_clbk.get_type() != sol::type::function) return;

                    sol::protected_function cb = complete_clbk.as<sol::protected_function>();
                    static const auto unit = core::math::Hash64::hashString("unit", 0);
                    if (*streamingEnabled && requestTempUnit && toRawHash(resource_type) == unit) {
                        auto handle = ownScriptCallback<void(bool)>(state, std::function<void(bool)>(
                            [cb, resource_type, resource_name, pkgName](bool ok) {
                                auto result = cb(ok, resource_type, resource_name, pkgName);
                                if (!result.valid()) {
                                    sol::error error = result;
                                    std::fprintf(stderr, "[PM] load_temp_resource callback: %s\n", error.what());
                                }
                            }));
                        if (requestTempUnit(toRawHash(resource_name), [handle](bool ok) { handle(ok); }))
                            return;
                    }
                    // Other types and resources outside the package source keep the
                    // existing immediate handshake.
                    cb(true, resource_type, resource_name, pkgName);
                };
                pkg["unload_resource"] = [](sol::table, sol::variadic_args) {};
                // Drop streamed temp resources for this package — nothing to free here.
                pkg["unload_all_temp"] = [](sol::table, sol::variadic_args) {};
                pkg["has"] = [](sol::table, sol::variadic_args) { return true; };
                pkg["loaded"] = [](sol::table, sol::variadic_args) { return true; };
                return pkg;
            },

            "all_packages_loaded", [](core::manager::PackageManager &) -> bool { return true; },

            "editor_package", [](core::manager::PackageManager &, sol::variadic_args) -> sol::object { return sol::nil; },
            "editor_load", [](core::manager::PackageManager &, sol::variadic_args) {},
            "editor_reload", [](core::manager::PackageManager &, sol::variadic_args) {},
            "editor_reload_node", [](core::manager::PackageManager &, sol::variadic_args) {},
            // Editor-time unit data. Used (via CoreEngineAccess._editor_unit_data) by sequence error
            // reporting: get_model_xml_file does _editor_unit_data(id):model():s(). Return a stub with
            // model() -> empty Idstring so that chain resolves instead of indexing nil.
            "editor_unit_data", [](core::manager::PackageManager &, sol::this_state ts, sol::variadic_args) -> sol::table {
                sol::table t = sol::state_view(ts).create_table();
                t.set_function("model", [](sol::variadic_args) { return core::Idstring(std::string()); });
                return t;
            },

            "type_name", sol::var("PackageManager")
        );

        auto* pm = core::manager::PackageManager::instance();
        lua["PackageManager"] = pm;
    }
}
