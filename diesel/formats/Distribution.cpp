#include "Distribution.hpp"
#include "diesel/runtime/SystemInfo.hpp"

namespace core {
    Distribution& Distribution::instance() { static Distribution d; return d; }
    Idstring Distribution::type() const { return SystemInfo::instance()->distribution(); }

    DistributionMatchmaking& DistributionMatchmaking::instance() {
        static DistributionMatchmaking d; return d;
    }
    Idstring DistributionMatchmaking::type() const {
        return SystemInfo::instance()->matchmakingDistribution();
    }
    std::string DistributionMatchmaking::network_protocol() const {
        return SystemInfo::instance()->matchmakingProtocol();
    }
}
