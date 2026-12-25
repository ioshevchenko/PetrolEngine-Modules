// Dynamic Steam integration module (lightweight C++ module contract).
//
// Built against the shared PetrolEngine engine DLL (engine/ModuleCpp.hpp) and
// loaded by ModuleHost when PETROL_BUILD_ID matches. Registers the game-discovery
// provider ("steam", config root key "steamRoot") and platform language provider
// ("steam") through the neutral core::EngineModuleRegistry.

#include "engine/ModuleCpp.hpp"
#include "engine/EngineModule.hpp"
#include "core/Package/GameDiscovery.hpp"

#include "steam_api.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

    namespace fs = std::filesystem;

    std::string pathToUtf8(const fs::path& path) {
        const auto utf8 = path.u8string();
        return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    }

    fs::path fromUtf8(std::string_view value) {
        return fs::path(std::u8string(value.begin(), value.end()));
    }

    // -----------------------------------------------------------------------
    // VDF / Steam library discovery (same behavior as the former in-tree
    // dynamically-linked SteamGameDiscovery provider).
    // -----------------------------------------------------------------------

    struct VdfEntry {
        std::string key;
        std::string value;
        std::vector<VdfEntry> children;
    };

    class VdfReader {
    public:
        explicit VdfReader(std::string_view input) : m_input(input) {
            if (m_input.starts_with("\xef\xbb\xbf")) m_input.remove_prefix(3);
        }

        std::optional<std::vector<VdfEntry>> entries(unsigned depth = 0) {
            if (depth > 32) return std::nullopt;
            std::vector<VdfEntry> result;
            while (true) {
                skipSpace();
                if (m_input.empty()) {
                    if (depth) return std::nullopt;
                    return result;
                }
                if (depth && take('}')) return result;
                auto key = word();
                if (!key) return std::nullopt;
                skipSpace();
                if (take('{')) {
                    auto children = entries(depth + 1);
                    if (!children) return std::nullopt;
                    result.push_back({std::move(*key), {}, std::move(*children)});
                } else {
                    auto value = word();
                    if (!value) return std::nullopt;
                    result.push_back({std::move(*key), std::move(*value), {}});
                }
            }
        }

    private:
        bool take(char ch) {
            if (m_input.empty() || m_input.front() != ch) return false;
            m_input.remove_prefix(1);
            return true;
        }

        void skipSpace() {
            while (true) {
                const auto first = m_input.find_first_not_of(" \t\r\n");
                m_input.remove_prefix(std::min(first, m_input.size()));
                if (!m_input.starts_with("//")) return;
                m_input.remove_prefix(std::min(m_input.find('\n'), m_input.size()));
            }
        }

        std::optional<std::string> word() {
            if (!take('"')) {
                const auto count = std::min(m_input.find_first_of(" \t\r\n{}\""), m_input.size());
                if (!count) return std::nullopt;
                std::string value(m_input.substr(0, count));
                m_input.remove_prefix(count);
                return value;
            }

            std::string value;
            while (!m_input.empty()) {
                if (take('"')) return value;
                const char ch = m_input.front();
                m_input.remove_prefix(1);
                if (ch == '\\' && !m_input.empty() &&
                    (m_input.front() == '\\' || m_input.front() == '"')) {
                    value += m_input.front();
                    m_input.remove_prefix(1);
                } else {
                    value += ch;
                }
            }
            return std::nullopt;
        }

        std::string_view m_input;
    };

    void skipJsonSpace(std::string_view& text) {
        while (!text.empty() &&
               (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' ||
                text.front() == '\n')) {
            text.remove_prefix(1);
        }
    }

    bool parseJsonString(std::string_view& text, std::string_view& value) {
        skipJsonSpace(text);
        if (text.empty() || text.front() != '"') return false;
        text.remove_prefix(1);
        const char* start = text.data();
        bool escaped = false;
        while (!text.empty()) {
            const char ch = text.front();
            text.remove_prefix(1);
            if (escaped) {
                escaped = false;
                continue;
            }
            if (ch == '\\') {
                escaped = true;
                continue;
            }
            if (ch == '"') {
                value = std::string_view(start, static_cast<size_t>(text.data() - start - 1));
                return true;
            }
        }
        return false;
    }

    bool skipJsonValue(std::string_view& text) {
        skipJsonSpace(text);
        if (text.empty()) return false;
        const char first = text.front();
        if (first == '"') {
            std::string_view ignored;
            return parseJsonString(text, ignored);
        }
        if (first == '{' || first == '[') {
            const char open = first;
            const char close = first == '{' ? '}' : ']';
            int depth = 0;
            while (!text.empty()) {
                const char ch = text.front();
                if (ch == '"') {
                    std::string_view ignored;
                    if (!parseJsonString(text, ignored)) return false;
                    continue;
                }
                text.remove_prefix(1);
                if (ch == open) ++depth;
                else if (ch == close && --depth == 0) return true;
            }
            return false;
        }
        size_t count = 0;
        while (count < text.size()) {
            const char ch = text[count];
            if (std::isspace(static_cast<unsigned char>(ch)) || ch == ',' || ch == '}' ||
                ch == ']') {
                break;
            }
            ++count;
        }
        if (count == 0) return false;
        text.remove_prefix(count);
        return true;
    }

    std::optional<uint32_t> parseSteamAppId(std::string_view json) {
        skipJsonSpace(json);
        if (json.empty() || json.front() != '{') return std::nullopt;
        json.remove_prefix(1);
        while (true) {
            skipJsonSpace(json);
            if (json.empty()) return std::nullopt;
            if (json.front() == '}') return std::nullopt;
            std::string_view key;
            if (!parseJsonString(json, key)) return std::nullopt;
            skipJsonSpace(json);
            if (json.empty() || json.front() != ':') return std::nullopt;
            json.remove_prefix(1);
            skipJsonSpace(json);
            if (key == "app_id") {
                if (json.empty() || !std::isdigit(static_cast<unsigned char>(json.front())))
                    return std::nullopt;
                uint64_t value = 0;
                while (!json.empty() &&
                       std::isdigit(static_cast<unsigned char>(json.front()))) {
                    value = value * 10 + static_cast<uint64_t>(json.front() - '0');
                    if (value > UINT32_MAX) return std::nullopt;
                    json.remove_prefix(1);
                }
                return static_cast<uint32_t>(value);
            }
            if (!skipJsonValue(json)) return std::nullopt;
            skipJsonSpace(json);
            if (json.empty()) return std::nullopt;
            if (json.front() == ',') {
                json.remove_prefix(1);
                continue;
            }
            return std::nullopt;
        }
    }

    bool keyEquals(std::string_view a, std::string_view b) {
        const auto lower = [](char ch) { return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch; };
        return std::ranges::equal(a, b, [&](char x, char y) { return lower(x) == lower(y); });
    }

    const VdfEntry* find(const std::vector<VdfEntry>& entries, std::string_view key) {
        const auto match = std::ranges::find_if(entries, [&](const auto& entry) {
            return keyEquals(entry.key, key);
        });
        return match == entries.end() ? nullptr : &*match;
    }

    std::vector<VdfEntry> readSection(const fs::path& file, std::string_view section) {
        std::ifstream input(file, std::ios::binary);
        if (!input) return {};
        const std::string text{std::istreambuf_iterator<char>(input), {}};
        const auto entries = VdfReader(text).entries();
        if (entries) {
            if (const auto* root = find(*entries, section)) return root->children;
        }
        return {};
    }

    fs::path defaultSteamRoot() {
#ifdef _WIN32
        struct RegistryLocation {
            HKEY hive;
            const wchar_t* key;
            const wchar_t* value;
            DWORD flags;
        };
        const RegistryLocation locations[]{
            {HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ},
            {HKEY_LOCAL_MACHINE, L"Software\\Valve\\Steam", L"InstallPath", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY},
            {HKEY_LOCAL_MACHINE, L"Software\\Valve\\Steam", L"InstallPath", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY}
        };
        for (const auto& [hive, key, value, flags] : locations) {
            DWORD bytes = 0;
            if (RegGetValueW(hive, key, value, flags, nullptr, nullptr, &bytes) != ERROR_SUCCESS) continue;
            std::wstring path(bytes / sizeof(wchar_t), L'\0');
            if (!path.empty() &&
                RegGetValueW(hive, key, value, flags, nullptr, path.data(), &bytes) == ERROR_SUCCESS) {
                path.resize(std::char_traits<wchar_t>::length(path.c_str()));
                std::error_code ec;
                if (!path.empty() && fs::is_directory(fs::path(path) / "steamapps", ec)) return fs::path(path);
            }
        }
#elif defined(__linux__) || defined(__APPLE__)
        const char* home = std::getenv("HOME");
        if (!home || !*home) return {};
#ifdef __APPLE__
        const char* candidates[] = {"Library/Application Support/Steam"};
#else
        const char* candidates[] = {
            ".local/share/Steam",
            ".steam/steam",
            ".var/app/com.valvesoftware.Steam/.local/share/Steam",
            "snap/steam/common/.local/share/Steam",
        };
#endif
        const fs::path homePath(home);
        for (const auto* candidate : candidates) {
            const auto root = homePath / candidate;
            std::error_code ec;
            if (fs::is_directory(root / "steamapps", ec)) return root;
        }
#endif
        return {};
    }

    class SteamDiscoveryProvider final : public core::package::GameDiscoveryProvider {
    public:
        std::string_view configRootKey() const override { return "steamRoot"; }

        std::vector<fs::path> discoverLibraryRoots(const fs::path& configuredRoot) const override {
            std::vector<fs::path> roots;
            auto addRoot = [&roots](fs::path path) {
                if (path.empty()) return;
                path = path.lexically_normal();
                if (std::ranges::find(roots, path) == roots.end())
                    roots.push_back(std::move(path));
            };

            fs::path steamRoot = configuredRoot;
            if (steamRoot.empty()) steamRoot = defaultSteamRoot();
            if (steamRoot.empty()) return roots;
            addRoot(steamRoot);

            for (const auto& entry :
                 readSection(steamRoot / "steamapps" / "libraryfolders.vdf", "libraryfolders")) {
                if (entry.key.empty() || entry.key.find_first_not_of("0123456789") != std::string::npos) continue;
                const auto* path = find(entry.children, "path");
                const auto& value = path ? path->value : entry.value;
                if (value.empty() || value.find('\0') != std::string::npos) continue;
                try {
                    addRoot(fromUtf8(value));
                } catch (const fs::filesystem_error&) {
                    // One malformed path does not hide the rest of the libraries.
                }
            }
            return roots;
        }

        std::optional<fs::path> findAppDirectory(
                uint32_t appId, const std::vector<fs::path>& libraries) const override {
            if (!appId) return std::nullopt;
            const std::string id = std::to_string(appId);
            for (const auto& library : libraries) {
                if (library.empty()) continue;
                try {
                    const auto steamApps = library / "steamapps";
                    const auto app = readSection(steamApps / ("appmanifest_" + id + ".acf"), "AppState");
                    const auto* manifestId = find(app, "appid");
                    const auto* install = find(app, "installdir");
                    if (!manifestId || manifestId->value != id || !install || install->value.empty() ||
                        install->value.find_first_of("/\\:") != std::string::npos ||
                        install->value.find('\0') != std::string::npos ||
                        install->value == "." || install->value == "..") {
                        continue;
                    }

                    const auto directory = steamApps / "common" / fromUtf8(install->value);
                    std::error_code ec;
                    if (!fs::is_directory(directory, ec)) continue;
                    return directory;
                } catch (const fs::filesystem_error&) {
                    // Try another library if this manifest contains an invalid path.
                }
            }
            return std::nullopt;
        }
    };

    class SteamModule final : public core::IEngineModule {
    public:
        bool initialize(core::EngineModuleRegistry* modules) override {
            if (!modules) return false;
            if (!modules->registerGameDiscoveryProvider("steam",
                                                        std::make_shared<SteamDiscoveryProvider>())) {
                return false;
            }
            modules->registerPlatformLanguageProvider([this]() { return platformLanguage(); });
            modules->registerModeSelectedHook(
                    [this](const core::GameModeManifest& mode) { onModeSelected(mode); });
            return true;
        }

        void shutdown() override {
            if (m_steamApiOwned) {
                SteamAPI_Shutdown();
                m_steamApiOwned = false;
            }
            m_language.clear();
        }

        void pump(double now) override {
            (void)now;
            if (m_steamApiOwned) SteamAPI_RunCallbacks();
        }

    private:
        void onModeSelected(const core::GameModeManifest& mode) {
            if (m_steamApiOwned) return;
            const uint32_t appId = resolveAppId(mode);
            if (appId == 0) return;
            setEnvironmentIfEmpty("SteamAppId", std::to_string(appId));
            setEnvironmentIfEmpty("SteamGameId", std::to_string(appId));
            m_steamApiOwned = SteamAPI_Init();
        }

        static void setEnvironmentIfEmpty(const char* name, const std::string& value) {
            const char* existing = std::getenv(name);
            if (existing && *existing) return;
#ifdef _WIN32
            _putenv_s(name, value.c_str());
#else
            setenv(name, value.c_str(), 0);
#endif
        }

        static uint32_t resolveAppId(const core::GameModeManifest& mode) {
            if (const auto extension = mode.extensionJson("steam")) {
                if (const auto appId = parseSteamAppId(*extension)) return *appId;
            }
            return mode.steamAppId;
        }

        std::string platformLanguage() {
            if (!m_steamApiOwned) return {};
            if (ISteamApps* apps = SteamApps()) {
                const char* language = apps->GetCurrentGameLanguage();
                if (language && *language) {
                    m_language = language;
                    return m_language;
                }
            }
            return {};
        }

        bool m_steamApiOwned = false;
        std::string m_language;
    };

} // namespace

extern "C" PETROL_MODULE_EXPORT core::PetrolCppModuleDescriptor petrol_module_descriptor() {
    return {PETROL_BUILD_ID, "steam",
            []() -> core::IEngineModule* { return new SteamModule(); },
            [](core::IEngineModule* module) { delete module; }};
}
