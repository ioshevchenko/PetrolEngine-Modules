#ifndef PETROLENGINE_DISTRIBUTION_HPP
#define PETROLENGINE_DISTRIBUTION_HPP
#include <string>
#include "core/Idstring.hpp"

namespace core {
    // Thin platform-distribution accessor. Backend selection lives in the config
    // (SystemInfo); this exposes the selected platform's type as an Idstring. Real
    // backend method surface (friends/inventory/...) is a later increment.
    class Distribution {
    public:
        static Distribution& instance();
        [[nodiscard]] Idstring type() const;      // Idstring(SystemInfo distribution)
    };

    class DistributionMatchmaking {
    public:
        static DistributionMatchmaking& instance();
        [[nodiscard]] Idstring type() const;              // Idstring(matchmaking distribution)
        [[nodiscard]] std::string network_protocol() const; // == SystemInfo::matchmakingProtocol()
    };
}
#endif
