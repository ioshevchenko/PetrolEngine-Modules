#include "DistributionCredentials.hpp"
#include <memory>

namespace core {
    void DistributionCredentials::init(std::string steamAppId, EpicCredentials epic) {
        static std::unique_ptr<DistributionCredentials> s; // owns the instance for the process
        s = std::make_unique<DistributionCredentials>(std::move(steamAppId), std::move(epic));
    }
}
