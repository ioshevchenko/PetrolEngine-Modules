#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>

struct lua_State;
namespace sol { class state_view; }
namespace scripting { class ScriptRefRegistry; }

namespace diesel {
    class IDieselGameProfile;
    class SaveGameManager;
}

namespace diesel::lua {
    using TempUnitRequest = std::function<bool(uint64_t, std::function<void(bool)>)>;

    void configureLua(sol::state_view& view, scripting::ScriptRefRegistry& cleanups, IDieselGameProfile& profile,
                      SaveGameManager& saveGameManager, const std::string& basePath,
                      std::unordered_set<uint64_t>& parsedStrings, const TempUnitRequest& requestTempUnit);
    void loadScript(sol::state_view lua, const std::string& path, const std::string& basePath);
    void carryGlobal(lua_State* from, lua_State* to);
}
