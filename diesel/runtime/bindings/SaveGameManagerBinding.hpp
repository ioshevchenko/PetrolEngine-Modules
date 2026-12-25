#pragma once
#include <sol/sol.hpp>

namespace diesel { class SaveGameManager; }

namespace scripting::bindings {
    void registerSaveGameManager(sol::state_view& lua, diesel::SaveGameManager& manager);
}
