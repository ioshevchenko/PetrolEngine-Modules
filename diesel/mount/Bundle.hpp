#ifndef PETROLENGINE_BUNDLE_HPP
#define PETROLENGINE_BUNDLE_HPP
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "core/Package/MappedFile.h"

namespace core::package {
    class Bundle {
        struct Entry {
            uint32_t file_id;
            uint32_t offset;
            uint32_t length;
        };

        std::unique_ptr<MappedFile> m_header_file;
        std::unique_ptr<MappedFile> m_data_file;
        std::vector<Entry> m_entries;
        bool m_is_all_x = false;
        std::string m_stem;

    public:
        explicit Bundle(const std::filesystem::path &bundle_name);

        Bundle(const Bundle &) = delete;

        Bundle &operator=(const Bundle &) = delete;

        // Прочитать данные файла с заданным file_id.
        // Возвращает view в mmap-регион data-файла.
        [[nodiscard]] std::optional<std::span<const uint8_t>> read(uint32_t file_id) const;

        [[nodiscard]] size_t file_count() const { return m_entries.size(); }
        [[nodiscard]] bool is_all_x() const { return m_is_all_x; }

        [[nodiscard]] const std::vector<Entry>& entries() const;

        [[nodiscard]] std::string name() const;

        [[nodiscard]] bool has(uint32_t file_id) const;
    };
}

#endif
