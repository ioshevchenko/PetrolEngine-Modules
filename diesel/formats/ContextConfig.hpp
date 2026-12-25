#ifndef PETROLENGINE_CONTEXTCONFIG_HPP
#define PETROLENGINE_CONTEXTCONFIG_HPP
#include <string>
#include "DistributionCredentials.hpp"

namespace diesel {
    struct ContextConfig {
        std::string gameNameShort, gameNameLong, gameNameFull;
        std::string scriptExec, coreName;
        bool threadedRenderer = false;
        std::string distribution;            // verbatim ("steam"/"epic"); empty on 2.x
        std::string matchmakingDistribution; // verbatim; empty on 2.x
        std::string steamAppId;              // <steam id="...">; empty on 2.x
        core::EpicCredentials epic;                // <epic .../>; empty on 2.x
    };
}
#endif
