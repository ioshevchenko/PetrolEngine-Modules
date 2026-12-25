#ifndef PETROLENGINE_BUNDLEDATABASE_HPP
#define PETROLENGINE_BUNDLEDATABASE_HPP
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

#include "BundleDatabaseFormat.hpp"
#include "core/Package/MappedFile.h"

namespace core::package {

    class BundleDatabase {
    public:
        explicit BundleDatabase(const std::filesystem::path& blb_path);

        BundleDatabase(const BundleDatabase&) = delete;
        BundleDatabase& operator=(const BundleDatabase&) = delete;

        // Поиск файла по хэшам path и ext
        [[nodiscard]] std::optional<FileEntry> find(uint64_t path_hash, uint64_t ext_hash) const;

        // Удобная обёртка со строками
        [[nodiscard]] std::optional<FileEntry> find(std::string_view path, std::string_view ext) const;

        // Все entries с заданным extension и language index
        [[nodiscard]] std::vector<FileEntry> find_all(uint64_t ext_hash, uint32_t language) const;

        // Language representation bitmask by hash (e.g. "english" → 1). Returns 0 if not found.
        [[nodiscard]] uint32_t language_repr(uint64_t language_hash) const;

        [[nodiscard]] size_t file_count() const { return m_entries.size(); }

    private:
        MappedFile m_file;
        std::span<const FileEntry> m_entries;
        std::span<const LanguageEntry> m_languages;
    };

}

#endif