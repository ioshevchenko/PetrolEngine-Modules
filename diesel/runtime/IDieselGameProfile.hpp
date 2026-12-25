#pragma once

#include <span>
#include <string_view>

#include "engine/GameProfile.hpp"

namespace sol { class state_view; }
namespace scripting {
    class ScriptEngine;
    class ScriptRefRegistry;
}

namespace diesel {
    class IDieselGameProfile {
    public:
        virtual ~IDieselGameProfile() = default;

        virtual const core::GameProfile& profile() const = 0;
        virtual std::string_view defaultContextPath() const = 0;
        virtual std::string_view networkSettingsPath() const = 0;
        virtual std::span<const std::string_view> preloadPackages() const = 0;

        // Called for every fresh VM, including after Application:exec.
        virtual void registerExtraBindings(sol::state_view&, scripting::ScriptRefRegistry&) {}
        // Called after the entrypoint and its pre_init/init callbacks.
        virtual void onBootstrapped(scripting::ScriptEngine&) {}
    };
}
