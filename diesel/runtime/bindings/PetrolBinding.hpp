#pragma once

#include <sol/sol.hpp>

namespace scripting {
    class ScriptRefRegistry;
}

namespace scripting::bindings {
    // Registers the Petrol global table (Petrol.mounts, and Petrol.ui when a script UI bridge is installed).
    void registerPetrol(sol::state_view& lua, scripting::ScriptRefRegistry& cleanups);
    // Releases engine-side state that may hold Lua callbacks; called before the VM is torn down.
    void clearPetrolCallbacks();
}
