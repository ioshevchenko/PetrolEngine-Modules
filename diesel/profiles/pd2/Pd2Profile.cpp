#include "Pd2Profile.hpp"
#include "Short2Trace.hpp"

#include "bindings/DiscordBinding.hpp"
#include "bindings/SocialHubFriendsBinding.hpp"
#include "bindings/LightFXBinding.hpp"
#include "bindings/ModWorkshopBinding.hpp"
#include "bindings/DistributionBinding.hpp"
#include "scripting/ScriptEngine.hpp"

#include <array>

namespace diesel {
    const core::GameProfile& Pd2Profile::profile() const {
        static const core::GameProfile data{
            .id = "payday2",
            .displayName = "PAYDAY 2",
            .runtimeId = "diesel",
            .steamAppId = 218620,
            .requiredMounts = {"pd2_base", "pd2_mod_overrides"},
            .optionalMounts = {"pdth"}
        };
        return data;
    }

    std::string_view Pd2Profile::defaultContextPath() const {
        return "context.xml";
    }

    std::string_view Pd2Profile::networkSettingsPath() const {
        return "settings/network";
    }

    std::span<const std::string_view> Pd2Profile::preloadPackages() const {
        static constexpr std::array<std::string_view, 1> packages{"lua-package"};
        return packages;
    }

    void Pd2Profile::registerExtraBindings(sol::state_view& lua, scripting::ScriptRefRegistry&) {
        scripting::bindings::registerDistribution(lua);
        scripting::bindings::registerDiscord(lua);
        scripting::bindings::registerSocialHubFriends(lua);
        scripting::bindings::registerModWorkshop(lua);
        scripting::bindings::registerLightFX(lua);
    }

    std::unique_ptr<IDieselGameProfile> makePd2Profile() {
        return std::make_unique<Pd2Profile>();
    }

    void Pd2Profile::onBootstrapped(scripting::ScriptEngine& scriptEngine) {
        // CoreEngineAccess's hidden engine methods (_exec/_quit/_editor_*) now resolve natively:
        // makeReflectable() gives sol usertypes a table __index, so Diesel's own reflection
        // (get_method_table) finds and hides them like on the real engine — no per-method routing
        // needed. Only the non-reflection Entitlement bypass remains.
        scriptEngine.runString(R"(
            if Entitlement and Entitlement.CheckAndVerifyUserEntitlement then
                Entitlement.CheckAndVerifyUserEntitlement = function() end
            end
        )");
        scriptEngine.runString(short2Trace);
    }
}
