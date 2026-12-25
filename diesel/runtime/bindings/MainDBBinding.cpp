#include "MainDBBinding.hpp"

#include <iostream>
#include <string_view>
#include <vector>
#include "core/Idstring.hpp"
#include "core/Math/Hash64.hpp"
#include "core/Manager/PackageManager.hpp"
#include "core/Package/MountManager.hpp"

namespace scripting::bindings {

    // PD2 Lua calls DB:has/open with either Idstrings or plain strings.
    // Convert whichever we get to the raw hash used by bundle_db.
    static uint64_t toRawHash(const sol::object& obj) {
        if (obj.is<core::Idstring>()) {
            return obj.as<core::Idstring>().raw_hash();
        }
        if (obj.is<std::string>()) {
            return core::math::Hash64::hashString(obj.as<std::string>(), 0);
        }
        return 0;
    }

    // Lightweight file handle returned by DB:open().
    // Holds a copy of the raw bytes; :read() returns them as a Lua string.
    struct DBFile {
        std::vector<uint8_t> data;
    };

    static core::package::MountManager* mountManager() {
        auto* pm = core::manager::PackageManager::instance();
        return pm ? dynamic_cast<core::package::MountManager*>(&pm->packageSource()) : nullptr;
    }

    void registerDB(sol::state_view& lua) {

        lua.new_usertype<DBFile>("DBFile",
            sol::no_constructor,
            "read", [](DBFile& self, sol::this_state ts) -> sol::object {
                sol::state_view l(ts);
                return sol::make_object(l,
                    std::string(reinterpret_cast<const char*>(self.data.data()),
                                self.data.size()));
            }
        );

        sol::table db = lua.create_named_table("DB");

        db["has"] = [](sol::object /*self*/, sol::object ext, sol::object path) -> bool {
            auto* pm = core::manager::PackageManager::instance();
            if (!pm) return false;
            bool r = pm->exists_in_db(toRawHash(path), toRawHash(ext));
            static const uint64_t navExt = core::math::Hash64::hashString("nav_data", 0);
            if (toRawHash(ext) == navExt)
                std::printf("[navdbg] DB:has(nav_data, path=%016llx) -> %d\n",
                            (unsigned long long)toRawHash(path), (int)r);
            return r;
        };

        db["is_bundled"] = []() -> bool {
            return true;
        };

        db["open"] = [](sol::object /*self*/, sol::object ext, sol::object path,
                        sol::this_state ts) -> sol::object {
            sol::state_view l(ts);
            auto* pm = core::manager::PackageManager::instance();
            if (!pm) return sol::make_object(l, sol::nil);

            auto span = pm->read(toRawHash(path), toRawHash(ext));
            if (!span || span->empty()) return sol::make_object(l, sol::nil);

            DBFile file;
            file.data.assign(span->begin(), span->end());
            return sol::make_object(l, std::move(file));
        };

        db["load_node"] = [](sol::object, sol::object, sol::object, sol::this_state ts) -> sol::object {
            sol::state_view l(ts);
            return sol::make_object(l, l.create_table());
        };

        db["mods"] = [](sol::object /*self*/, sol::this_state ts) {
            sol::state_view l(ts);
            auto mods = l.create_table();
            if (const auto* mounts = mountManager()) {
                for (const auto& mod : mounts->listDirectoryOverlays()) {
                    auto data = l.create_table();
                    auto files = l.create_table();
                    for (std::size_t i = 0; i < mod.files.size(); ++i) files[i + 1] = mod.files[i];
                    data["files"] = files;
                    data["enabled"] = mod.enabled;
                    mods[mod.name] = data;
                }
            }
            return mods;
        };

        db["set_mod_enabled"] = [](sol::object /*self*/, std::string_view name, sol::object enabled) {
            if (auto* mounts = mountManager()) {
                const bool on = enabled.valid() && (enabled.get_type() != sol::type::boolean || enabled.as<bool>());
                mounts->setDirectoryOverlayEnabled(name, on);
            }
        };
        db["reload_override_mods"] = [](sol::object /*self*/) {
            if (auto* mounts = mountManager()) mounts->reloadDirectoryOverlays();
        };
        db["reload_extra_overrides"] = [](sol::object) {};

        db["open_with_properties"] = [](sol::object /*self*/, sol::object ext, sol::object path,
                                        sol::object, sol::this_state ts) -> sol::object {
            sol::state_view l(ts);
            auto* pm = core::manager::PackageManager::instance();
            if (!pm) return sol::make_object(l, sol::nil);

            auto span = pm->read(toRawHash(path), toRawHash(ext));
            if (!span || span->empty()) return sol::make_object(l, sol::nil);

            DBFile file;
            file.data.assign(span->begin(), span->end());
            return sol::make_object(l, std::move(file));
        };

        db["create_entry"] = [](sol::object, sol::object, sol::object) {};
        db["remove_entry"] = [](sol::object, sol::object) {};
    }
}
