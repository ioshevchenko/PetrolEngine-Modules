#ifndef PETROLENGINE_SCRIPTCALLBACKBINDING_HPP
#define PETROLENGINE_SCRIPTCALLBACKBINDING_HPP

// Helpers for bindings that hand a Lua callback to a C++ subsystem which must not see
// sol2. The subsystem keeps a plain std::function capturing the returned handle; the
// registry owns the sol::protected_function. A stale handle is an inert no-op instead of
// an unref against a dead lua_State.

#include "scripting/ScriptCallback.hpp"
#include "scripting/ScriptCallbackLua.hpp"

#include <sol/sol.hpp>

#include <functional>
#include <utility>

namespace scripting::bindings {

    // Returns an invalid handle when the state has no registry installed (a bare sol::state
    // in a test/probe); the resulting std::function is then an inert no-op.
    template <typename Signature>
    scripting::ScriptCallback<Signature> ownScriptCallback(sol::this_state ts,
                                                           sol::protected_function fn) {
        auto *registry = scripting::callbackRegistry(ts.L);
        if (!registry) return {};
        return registry->own<Signature>(std::move(fn));
    }

    template <typename Signature>
    scripting::ScriptCallback<Signature> ownScriptCallback(sol::this_state ts, sol::object fn) {
        if (!fn.is<sol::protected_function>()) return {};
        return ownScriptCallback<Signature>(ts, fn.as<sol::protected_function>());
    }

    // Same contract, but the binding supplies the registry-owned callable itself. Use this when
    // the subsystem's C++ signature differs from the Lua argument list (a uint64 lobby id that Lua
    // expects as a string, a SteamID64 turned into a user object, error logging around the result,
    // ...): the adapter runs inside the registry entry, so the subsystem still captures only a
    // handle and never a sol reference.
    template <typename Signature>
    scripting::ScriptCallback<Signature> ownScriptCallback(sol::this_state ts,
                                                           std::function<Signature> adapter) {
        auto *registry = scripting::callbackRegistry(ts.L);
        if (!registry) return {};
        return registry->own<Signature>(std::move(adapter));
    }

} // namespace scripting::bindings

#endif // PETROLENGINE_SCRIPTCALLBACKBINDING_HPP
