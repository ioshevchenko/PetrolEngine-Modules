#ifndef PETROLENGINE_SCRIPTENGINE_HPP
#define PETROLENGINE_SCRIPTENGINE_HPP

#include "scripting/ScriptProbe.hpp"

#include <functional>
#include <memory>
#include <string>

struct lua_State;
namespace sol { class state_view; }

namespace scripting {
    class ScriptRefRegistry;

    class ScriptEngine {
        struct Impl;
        std::unique_ptr<Impl> m_impl;

    public:
        ScriptEngine();
        ~ScriptEngine();

        // Invoked for each fresh VM, including after reset. Register any cleanup
        // required by the bindings in the registry for that VM.
        using StateSetup = std::function<void(sol::state_view&, ScriptRefRegistry&)>;
        // If provided, copies selected data into a temporary VM and then into the new VM.
        using StateTransfer = void (*)(lua_State* from, lua_State* to);

        // Installs a host diagnostics probe for each live VM; pass an empty installer to
        // disable it. The host owns the probe target (for example HangWatchdog).
        void setHangProbeInstaller(ScriptProbeInstaller installer) const;

        void init(StateSetup setup = {}) const;
        void reset(StateTransfer transfer = nullptr) const;
        sol::state_view state() const;

        void callCallback(const std::string& name) const;
        void callCallback(const std::string& name, double t, float dt) const;
        void runString(const std::string& code) const;
        void gcStep() const;
    };
}

#endif
