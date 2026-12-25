#pragma once

#include "core/Package/GameDiscovery.hpp"

#include <memory>
#include <string_view>

namespace steam {
    inline constexpr std::string_view gameDiscoveryProviderId = "steam";

    [[nodiscard]] std::shared_ptr<const core::package::GameDiscoveryProvider> makeSteamGameDiscoveryProvider();
    void registerSteamGameDiscoveryProvider();
    bool unregisterSteamGameDiscoveryProvider();
}
