#ifndef PETROLENGINE_EFFECTMANAGERBINDING_HPP
#define PETROLENGINE_EFFECTMANAGERBINDING_HPP

#include <sol/sol.hpp>

namespace scripting::bindings {
    void registerEffectManager(sol::state_view &lua);
}

#endif