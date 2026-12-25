#include "LightIntensityDBBinding.hpp"

#include "render/LightIntensityTable.hpp"

namespace scripting::bindings {
    void registerLightIntensityDB(sol::state_view &lua) {
        lua.new_usertype<render::LightIntensityTable>(
            "LightIntensityDB",
            sol::no_constructor,
            "lookup", &render::LightIntensityTable::lookup,
            "lookup_specular_multiplier", &render::LightIntensityTable::lookupSpecularMultiplier,
            "reverse_lookup", &render::LightIntensityTable::reverseLookup,
            // Массив Idstring'ов в порядке вставки.
            "list", [](const render::LightIntensityTable& db, sol::this_state L) {
                sol::state_view sv(L);
                sol::table t = sv.create_table();
                int i = 1;
                for (const auto& id : db.list()) t[i++] = id;
                return t;
            },
            "platform_intensity_scale", &render::LightIntensityTable::platformIntensityScale
        );

        lua["LightIntensityDB"] = render::LightIntensityTable::instance();
    }
}
