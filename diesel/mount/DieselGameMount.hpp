#pragma once

#include "core/Package/IGameMount.hpp"

#include <string>

namespace core::package {
    class DieselGameMount final : public IGameMount {
    public:
        DieselGameMount(std::string id, std::string title, uint32_t appId, uint64_t languageHash = 0);

        [[nodiscard]] std::string_view id() const override { return m_id; }
        [[nodiscard]] std::string_view title() const override { return m_title; }
        [[nodiscard]] uint32_t steamAppId() const override { return m_appId; }
        void initialize(const GameDiscoveryContext& ctx) override;
        [[nodiscard]] bool isInstalled() const override { return !m_assetsDir.empty(); }
        [[nodiscard]] const std::filesystem::path& installDirectory() const override { return m_installDir; }
        [[nodiscard]] std::shared_ptr<IPackageSource> mount() override;
        void unmount() noexcept override;

    private:
        std::string m_id;
        std::string m_title;
        uint32_t m_appId;
        uint64_t m_languageHash;
        std::filesystem::path m_installDir;
        std::filesystem::path m_assetsDir;
        std::shared_ptr<IPackageSource> m_source;
    };
}
