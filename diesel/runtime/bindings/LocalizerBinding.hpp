#pragma once
#include <cstdint>
#include <unordered_set>
#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerLocalizer(sol::state_view& lua, std::unordered_set<uint64_t>& parsedStrings);
    void clearLocalizerCallbacks();
}
