#include "SystemInfo.hpp"

namespace core {
    SystemInfo::SystemInfo(const SystemInfoConfig& config)
        : m_platform(config.platform)
        , m_distribution(config.distribution)
        , m_matchmaking(config.matchmaking)
        , m_matchmaking_distribution(config.matchmakingDistribution.empty()
                                        ? config.distribution
                                        : config.matchmakingDistribution)
        , m_language(config.language)
        , m_desktop_resolution()
        // Intentionally false: our loading is partially offloaded to a separate thread,
        // so we want the non-threaded-renderer script path (Setup:_start_loading_screen
        // skips LoadingEnvironment and sets Global.is_loading directly). Reporting true
        // would route the menu through the LoadingEnvironment flow we don't drive.
        , m_threaded_renderer(false)
        , m_is_vr(config.isVr)
    {
        // "MM_STEAM" -> "STEAM", "MM_EPIC" -> "EPIC"
        if (config.matchmaking.starts_with("MM_")) {
            m_matchmaking_protocol = config.matchmaking.substr(3);
        } else {
            m_matchmaking_protocol = config.distribution;
        }
    }

    const Idstring& SystemInfo::platform() const {
        return m_platform;
    }

    const Idstring& SystemInfo::distribution() const {
        return m_distribution;
    }

    const Idstring& SystemInfo::renderer() const {
        return m_renderer;
    }

    const Idstring& SystemInfo::matchmaking() const {
        return m_matchmaking;
    }

    const Idstring& SystemInfo::matchmakingDistribution() const {
        return m_matchmaking_distribution;
    }

    const Idstring& SystemInfo::language() const {
        return m_language;
    }

    const math::Vector3& SystemInfo::desktopResolution() const {
        return m_desktop_resolution;
    }

    const std::string& SystemInfo::matchmakingProtocol() const {
        return m_matchmaking_protocol;
    }

    bool SystemInfo::threadedRenderer() const {
        return m_threaded_renderer;
    }

    bool SystemInfo::isVr() const {
        return m_is_vr;
    }
}
