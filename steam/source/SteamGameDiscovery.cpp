#include "SteamGameDiscovery.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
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

namespace steam {
    namespace {
        namespace fs = std::filesystem;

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

        fs::path fromUtf8(std::string_view value) {
            return fs::path(std::u8string(value.begin(), value.end()));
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
                "snap/steam/common/.local/share/steam",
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

        class SteamGameDiscoveryProvider final : public core::package::GameDiscoveryProvider {
        public:
            [[nodiscard]] std::string_view configRootKey() const override { return "steamRoot"; }

            [[nodiscard]] std::vector<fs::path> discoverLibraryRoots(
                const fs::path& configuredRoot) const override {
                std::vector<fs::path> libraries;
                auto steamRoot = configuredRoot;
                if (steamRoot.empty()) steamRoot = defaultSteamRoot();
                if (steamRoot.empty()) return libraries;
                libraries.push_back(steamRoot);
                for (const auto& entry :
                     readSection(steamRoot / "steamapps" / "libraryfolders.vdf", "libraryfolders")) {
                    if (entry.key.empty() || entry.key.find_first_not_of("0123456789") != std::string::npos) continue;
                    const auto* path = find(entry.children, "path");
                    const auto& value = path ? path->value : entry.value;
                    if (value.empty() || value.find('\0') != std::string::npos) continue;
                    try {
                        libraries.push_back(fromUtf8(value));
                    } catch (const fs::filesystem_error&) {
                        // One malformed path does not hide the rest of the libraries.
                    }
                }
                return libraries;
            }

            [[nodiscard]] std::optional<fs::path> findAppDirectory(
                uint32_t appId, const std::vector<fs::path>& libraries) const override {
                if (!appId) return std::nullopt;
                const auto id = std::to_string(appId);
                for (const auto& library : libraries) {
                    const auto steamApps = library / "steamapps";
                    const auto app = readSection(steamApps / ("appmanifest_" + id + ".acf"), "AppState");
                    const auto* manifestId = find(app, "appid");
                    const auto* install = find(app, "installdir");
                    if (!manifestId || manifestId->value != id || !install || install->value.empty() ||
                        install->value.find_first_of("/\\:") != std::string::npos ||
                        install->value.find('\0') != std::string::npos ||
                        install->value == "." || install->value == "..") continue;
                    try {
                        const auto directory = steamApps / "common" / fromUtf8(install->value);
                        std::error_code ec;
                        if (fs::is_directory(directory, ec)) return directory;
                    } catch (const fs::filesystem_error&) {
                        // Try another library if this manifest contains an invalid path.
                    }
                }
                return std::nullopt;
            }
        };
    }

    std::shared_ptr<const core::package::GameDiscoveryProvider> makeSteamGameDiscoveryProvider() {
        return std::make_shared<SteamGameDiscoveryProvider>();
    }

    void registerSteamGameDiscoveryProvider() {
        core::package::GameDiscoveryProviderRegistry::instance().registerProvider(
            std::string(gameDiscoveryProviderId), makeSteamGameDiscoveryProvider());
    }

    bool unregisterSteamGameDiscoveryProvider() {
        return core::package::GameDiscoveryProviderRegistry::instance().unregisterProvider(
            gameDiscoveryProviderId);
    }
}
