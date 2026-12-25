#pragma once
#include <sol/sol.hpp>
#include "diesel/formats/ScriptDataParser.hpp"

namespace scripting {
    core::package::ScriptDataValue solToScriptData(const sol::table& t);
    sol::table scriptDataToSol(const core::package::ScriptDataValue& v, sol::state_view lua);
}
