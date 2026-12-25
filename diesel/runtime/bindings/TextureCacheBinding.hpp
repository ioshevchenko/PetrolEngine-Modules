#pragma once
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerTextureCache(sol::state_view& lua);
}
