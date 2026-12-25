#pragma once

#include <memory>

#include "diesel/runtime/IDieselGameProfile.hpp"

namespace diesel {
    class Pd2Profile final : public IDieselGameProfile {
    public:
        const core::GameProfile& profile() const override;
        std::string_view defaultContextPath() const override;
        std::string_view networkSettingsPath() const override;
        std::span<const std::string_view> preloadPackages() const override;

        void registerExtraBindings(sol::state_view& lua, scripting::ScriptRefRegistry& registry) override;
        void onBootstrapped(scripting::ScriptEngine& scriptEngine) override;
    };

    std::unique_ptr<IDieselGameProfile> makePd2Profile();
}
