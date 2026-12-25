#include "LightFXBinding.hpp"

namespace scripting::bindings {
    void registerLightFX(sol::state_view& lua) {
        // In the original engine, LightFX is either a C++ object or nil.
        // Lua code checks getmetatable(LightFX) to detect availability.
        // Setting to false makes getmetatable() return nil — correct stub behavior.
        lua["LightFX"] = false;
    }
}
