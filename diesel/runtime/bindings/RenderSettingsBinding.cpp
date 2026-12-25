#include "RenderSettingsBinding.hpp"

namespace scripting::bindings {
    void registerRenderSettings(sol::state_view& lua) {
        sol::table rs = lua.create_named_table("RenderSettings");

        rs["resolution"] = lua.create_table_with(
            "x", 1920,
            "y", 1080
        );
        rs["aspect_ratio"] = 1920.0f / 1080.0f;
        rs["render_scale"] = 1.0f;
    }
}
