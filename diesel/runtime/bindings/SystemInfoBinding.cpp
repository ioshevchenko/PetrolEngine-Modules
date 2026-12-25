#include "SystemInfoBinding.hpp"
#include "diesel/runtime/SystemInfo.hpp"

namespace scripting::bindings {
    void registerSystemInfo(sol::state_view& lua) {
        lua.new_usertype<core::SystemInfo>(
            "SystemInfo",
            sol::no_constructor,
            "platform", &core::SystemInfo::platform,
            "distribution", &core::SystemInfo::distribution,
            "renderer", &core::SystemInfo::renderer,
            "matchmaking", &core::SystemInfo::matchmaking,
            "language", &core::SystemInfo::language,
            "desktop_resolution", &core::SystemInfo::desktopResolution,
            "matchmaking_protocol", &core::SystemInfo::matchmakingProtocol,
            "threaded_renderer", &core::SystemInfo::threadedRenderer,
            "is_vr", &core::SystemInfo::isVr,
            "type_name", sol::var("SystemInfo")
        );

        lua["SystemInfo"] = core::SystemInfo::instance();
    }
}
