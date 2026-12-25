#ifndef PETROLENGINE_CONTEXTLOADER_HPP
#define PETROLENGINE_CONTEXTLOADER_HPP
#include <cstdint>
#include <filesystem>
#include <span>
#include "ContextConfig.hpp"

namespace core { namespace manager { class PackageManager; } }

namespace diesel {
    // Parse a <context> XML buffer. Missing elements -> empty fields. Never throws.
    ContextConfig parseContext(std::span<const uint8_t> xml);

    // Read + parse a local context.xml file. Missing/unreadable -> default ContextConfig (logged).
    ContextConfig loadContextFromFile(const std::filesystem::path& path);

    // Source select: Crate -> read game_config asset via pm; Bundle -> loadContextFromFile.
    // Crate read failure -> fall back to loadContextFromFile(localPath). Never throws.
    ContextConfig loadContext(core::manager::PackageManager& pm, const std::filesystem::path& localPath);
}
#endif
