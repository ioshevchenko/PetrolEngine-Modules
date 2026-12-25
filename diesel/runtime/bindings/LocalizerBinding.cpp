#include "LocalizerBinding.hpp"
#include "ScriptCallbackBinding.hpp"
#include "core/Idstring.hpp"
#include "core/Math/Hash64.hpp"
#include "core/Manager/PackageManager.hpp"
#include "diesel/formats/StringsParser.hpp"
#include <unordered_map>

namespace scripting::bindings {

    struct Localizer {
        std::unordered_map<uint64_t, std::string> _strings;  // raw hash → text
        // Registry-owned handle; the post-processor may return any Lua value and lookup falls
        // back to the raw text unless it is a string, matching the previous behavior.
        scripting::ScriptCallback<sol::object(const std::string &)> _post_processor;

        static Localizer& instance() {
            static Localizer inst;
            return inst;
        }

        void set_post_processor(sol::object fn, sol::this_state ts) {
            if (fn.is<sol::protected_function>()) {
                _post_processor = ownScriptCallback<sol::object(const std::string &)>(ts,
                    [f = fn.as<sol::protected_function>()](const std::string &raw) -> sol::object {
                        auto r = f(raw);
                        if (!r.valid()) return sol::nil;
                        return r.get<sol::object>();
                    });
            } else {
                _post_processor.reset();
            }
        }

        bool exists(const core::Idstring& id) const {
            return _strings.count(id.raw_hash()) > 0;
        }

        std::string lookup(const core::Idstring& id) {
            auto it = _strings.find(id.raw_hash());
            std::string raw = (it != _strings.end()) ? it->second : id.tostring();
            if (_post_processor.valid()) {
                sol::object r = _post_processor(raw);
                if (r.get_type() == sol::type::string)
                    return r.as<std::string>();
            }
            return raw;
        }

        void add(const core::Idstring& id, const std::string& text) {
            _strings[id.raw_hash()] = text;
        }

        // LocalizationManager loads the SELECTED language via this call. Loading it here (after
        // the bulk scan when registering the package hook) makes the chosen language win per key,
        // instead of an arbitrary language left over from loading every .strings file.
        void load_localization_file(sol::object path_obj) {
            uint64_t path_hash;
            if (path_obj.is<core::Idstring>())
                path_hash = path_obj.as<core::Idstring>().raw_hash();
            else if (path_obj.is<std::string>())
                path_hash = core::math::Hash64::hashString(path_obj.as<std::string>(), 0);
            else
                return;

            const uint64_t ext = core::math::Hash64::hashString("strings", 0);
            auto* pm = core::manager::PackageManager::instance();
            if (!pm) return;
            auto data = pm->read(path_hash, ext);
            if (data && !data->empty())
                for (auto& s : diesel::parseStrings(*data)) _strings[s.id_hash] = s.text;
        }
    };

    void clearLocalizerCallbacks() {
        Localizer::instance()._post_processor.reset();
    }

    void registerLocalizer(sol::state_view& lua, std::unordered_set<uint64_t>& parsedStrings) {
        lua.new_usertype<Localizer>(
            "Localizer",
            sol::no_constructor,
            "set_post_processor", [](Localizer &self, sol::object fn, sol::this_state ts) {
                self.set_post_processor(fn, ts);
            },
            "exists", &Localizer::exists,
            "lookup", &Localizer::lookup,
            "add", &Localizer::add,
            "load_localization_file", &Localizer::load_localization_file
        );

        auto& loc = Localizer::instance();

        if (auto* pm = core::manager::PackageManager::instance()) {
            pm->setPackageLoadedHook([pm, &loc, &parsedStrings] {
                const auto ext = core::math::Hash64::hashString("strings", 0);
                for (const auto& ref : pm->findByExtension(ext)) {
                    if (parsedStrings.contains(ref.path_hash)) continue;
                    // Bulk localization scans read directly from the package source.
                    auto data = pm->packageSource().read(ref.path_hash, ref.ext_hash);
                    if (!data || data->empty()) continue;
                    for (auto& entry : diesel::parseStrings(*data))
                        loc._strings[entry.id_hash] = std::move(entry.text);
                    parsedStrings.insert(ref.path_hash);
                }
            });
        }

        lua["Localizer"] = &loc;
    }
}
