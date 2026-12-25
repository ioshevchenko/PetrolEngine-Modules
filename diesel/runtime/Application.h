#ifndef PETROLENGINE_APPLICATION_H
#define PETROLENGINE_APPLICATION_H

#include <string>
#include <vector>
#include "Configs.hpp"
#include "core/Singleton.hpp"
#include "core/Math/Vector3.hpp"

namespace core {
    namespace math {
        struct Vector3;
    }

    class Application: public Singleton<Application> {
        std::vector<std::string> m_argv;
        bool m_debug;
        bool m_editor;
        bool m_ews_enabled;
        bool m_production_build;
        std::string m_base_path;

        std::string m_pendingExecPath;
        std::string m_pendingExecContext;
        bool m_quitRequested = false;
        bool m_paused = false;
        bool m_pauseRequested = false;

    public:
        Application(const ApplicationConfig& config, int argc, char* argv[]);

        [[nodiscard]] const std::vector<std::string>& argv() const;
        [[nodiscard]] bool debug() const;
        [[nodiscard]] bool ewsEnabled() const;
        [[nodiscard]] bool editor() const;
        [[nodiscard]] bool productionBuild() const;
        void stackDump();
        void drawLine(math::Vector3 sPos, math::Vector3 ePos, float r, float g, float b);
        void error(std::string_view msg);

        // Pure transforms over their argument — static so they can be exercised without standing
        // up an Application. Both must stay locale-independent; see the definitions.
        static std::string digestEncode(double value);

        static double digestDecode(const std::string &encoded);

        std::string basePath();

        void exec(const std::string &path, const std::string &context = "");
        void quit();
        [[nodiscard]] bool quitRequested() const { return m_quitRequested; }
        // The runtime adopts the requested pause at its frame boundary.
        void requestPause(bool paused) { m_pauseRequested = paused; }
        [[nodiscard]] bool pauseRequested() const { return m_pauseRequested; }
        [[nodiscard]] bool paused() const { return m_paused; }
        void setPaused(bool p) { m_paused = p; }
        [[nodiscard]] bool hasPendingExec() const { return !m_pendingExecPath.empty(); }
        std::string consumePendingExecPath();
        std::string consumePendingExecContext();
    };
}

#endif
