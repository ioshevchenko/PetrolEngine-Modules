#ifndef PETROLENGINE_DISTRIBUTIONCREDENTIALS_HPP
#define PETROLENGINE_DISTRIBUTIONCREDENTIALS_HPP
#include <string>
#include "core/Singleton.hpp"
#include <utility>

namespace core {
    struct EpicCredentials {
        std::string productName, productId, clientId, clientSecret, sandboxId, deploymentId;
    };

    // The active distribution's Steam app id and Epic (EOS) credentials.
    class DistributionCredentials : public Singleton<DistributionCredentials> {
        std::string m_steamAppId;
        EpicCredentials m_epic;
    public:
        DistributionCredentials(std::string steamAppId, EpicCredentials epic)
            : m_steamAppId(std::move(steamAppId)), m_epic(std::move(epic)) {}

        static void init(std::string steamAppId, EpicCredentials epic);

        [[nodiscard]] const std::string& steamAppId() const { return m_steamAppId; }
        [[nodiscard]] const EpicCredentials& epic() const { return m_epic; }
    };
}
#endif
