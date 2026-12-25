#ifndef PETROLENGINE_SYSTEMINFO_H
#define PETROLENGINE_SYSTEMINFO_H

#include "core/Idstring.hpp"
#include "core/Singleton.hpp"
#include "Configs.hpp"
#include "core/Math/Vector3.hpp"

namespace core {
    class SystemInfo : public Singleton<SystemInfo> {
        Idstring m_platform;
        Idstring m_distribution;
        Idstring m_renderer;
        Idstring m_matchmaking;
        Idstring m_matchmaking_distribution;
        Idstring m_language;
        math::Vector3 m_desktop_resolution;
        std::string m_matchmaking_protocol;
        bool m_threaded_renderer;
        bool m_is_vr = false;

    public:
        explicit SystemInfo(const SystemInfoConfig& config);

        [[nodiscard]] const Idstring& platform() const;
        [[nodiscard]] const Idstring& distribution() const;
        [[nodiscard]] const Idstring& renderer() const;
        [[nodiscard]] const Idstring& matchmaking() const;
        [[nodiscard]] const Idstring& matchmakingDistribution() const;
        [[nodiscard]] const Idstring& language() const;
        [[nodiscard]] const math::Vector3& desktopResolution() const;
        [[nodiscard]] const std::string& matchmakingProtocol() const;
        [[nodiscard]] bool threadedRenderer() const;
        [[nodiscard]] bool isVr() const;
    };
}

#endif
