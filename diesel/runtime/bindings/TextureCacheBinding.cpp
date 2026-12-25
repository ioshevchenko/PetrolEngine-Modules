#include "TextureCacheBinding.hpp"

#include "core/Idstring.hpp"
#include "render/Manager/TextureCache.hpp"

namespace scripting::bindings {
    namespace {
        // Resolve a Lua texture-name argument (Idstring or string) to its asset
        // path. Idstrings built from a path keep the original string (key()).
        std::string texturePath(const sol::object& o) {
            if (o.is<core::Idstring>()) return o.as<core::Idstring>().s();
            if (o.is<std::string>())    return o.as<std::string>();
            return {};
        }
    }

    // Thin sol shim over render::manager::TextureCache (the refcount/streaming
    // layer over TextureManager). Methods map 1:1 to Diesel's ( the original engine):
    // retrieve/unretrieve/request/check_textures_loaded/streaming toggles/abort.
    // The cache loads synchronously, so request fires its callback immediately.
    void registerTextureCache(sol::state_view& lua) {
        sol::table gtm = lua.create_named_table("GlobalTextureManager");
        gtm["set_texture"] = [](sol::object, sol::object) {};

        auto* cache = render::manager::TextureCache::instance();

        sol::table tc = lua.create_named_table("TextureCache");

        // retrieve(ids_texture, ids_type): ensure the texture is cached, take a
        // reference, and return the name as a stable handle (round-trips back
        // through unretrieve / set_texture / set_material_texture).
        tc["retrieve"] = [cache](sol::object, sol::object name, sol::variadic_args) -> sol::object {
            cache->retrieve(texturePath(name));
            return name;
        };

        // unretrieve(handle): drop the reference taken by retrieve/request.
        tc["unretrieve"] = [cache](sol::object, sol::object name) {
            cache->unretrieve(texturePath(name));
        };

        // request(ids_texture, ids_type, result_clbk, priority): load (sync) then
        // result_clbk(ids_texture). Without it MaskExt/ArmorSkinExt async assembly
        // never completes and the unit's mask/skin is left disabled.
        tc["request"] = [cache](sol::object, sol::object name, sol::object,
                                sol::object clbk, sol::variadic_args rest) {
            int prio = 0;
            if (rest.size() > 0 && rest[0].is<int>()) prio = rest[0].as<int>();
            cache->request(texturePath(name), prio);
            if (clbk.is<sol::protected_function>())
                clbk.as<sol::protected_function>()(name);
        };

        tc["set_streaming_enabled"] = [](sol::object, sol::variadic_args) {};
        tc["set_LOD_streaming_enabled"] = [](sol::object, sol::variadic_args) {};
        tc["check_textures_loaded"] = [cache](sol::variadic_args) -> bool {
            return cache->checkLoaded();
        };
        tc["abort_all_script_requests"] = [](sol::object) {};
    }
}
