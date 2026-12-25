#include "Application.h"

#include <cstdint>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <locale>

namespace core {
    Application::Application(const ApplicationConfig& config, int argc, char* argv[])
        : m_debug(config.debug)
        , m_editor(config.editor)
        , m_ews_enabled(config.ewsEnabled)
        , m_production_build(config.productionBuild)
        , m_base_path(config.basePath)
    {
        for (int i = 0; i < argc; ++i)
            m_argv.emplace_back(argv[i]);
    }

    const std::vector<std::string>& Application::argv() const {
        return m_argv;
    }

    bool Application::debug() const {
        return m_debug;
    }

    bool Application::ewsEnabled() const {
        return m_ews_enabled;
    }

    bool Application::editor() const {
        return m_editor;
    }

    bool Application::productionBuild() const {
        return m_production_build;
    }

    void Application::stackDump() {
    }

    void Application::drawLine(math::Vector3 sPos, math::Vector3 ePos, float r, float g, float b) {
    }

    void Application::error(std::string_view msg) {
        printf("[ERROR] %.*s\n", (int)msg.size(), msg.data());
        fflush(stdout);
    }

    std::string Application::digestEncode(double value) {
        // Локаль-независимое форматирование: digestDecode разбирает строку через
        // classic-locale ('.'), поэтому encode обязан тоже использовать '.'.
        // Иначе при ru-локали (LC_NUMERIC=',') round-trip ломает дробные значения.
        std::ostringstream oss;
        oss.imbue(std::locale::classic());
        oss << std::fixed << std::setprecision(6) << value;
        std::string numStr = oss.str();

        std::string result(numStr.size() * 2, '\0');
        uint32_t key = 0x2DB;

        for (size_t i = 0; i < numStr.size(); i++) {
            result[i * 2]     = static_cast<char>(0xFE - numStr[i]);
            result[i * 2 + 1] = static_cast<char>(key % 0xFE);
            key += 0x2DC;
        }

        return result;
    }

    double Application::digestDecode(const std::string& encoded) {
        std::string decoded(encoded.size() / 2, '\0');

        for (size_t i = 0; i < decoded.size(); i++) {
            decoded[i] = static_cast<char>(0xFE - static_cast<uint8_t>(encoded[i * 2]));
        }

        std::istringstream ss(decoded);
        ss.imbue(std::locale::classic());
        double value = 0;
        ss >> value;
        return value;
    }

    std::string Application::basePath() {
        return m_base_path;
    }

    void Application::exec(const std::string &path, const std::string &context) {
        m_pendingExecPath = path;
        m_pendingExecContext = context.empty() ? path : context;
        std::cout << "[Application] exec queued: " << path << " context: " << m_pendingExecContext << std::endl;
    }

    void Application::quit() {
        m_quitRequested = true;
        std::cout << "[Application] quit requested" << std::endl;
    }

    std::string Application::consumePendingExecPath() {
        std::string p = std::move(m_pendingExecPath);
        m_pendingExecPath.clear();
        return p;
    }

    std::string Application::consumePendingExecContext() {
        std::string c = std::move(m_pendingExecContext);
        m_pendingExecContext.clear();
        return c;
    }
}
