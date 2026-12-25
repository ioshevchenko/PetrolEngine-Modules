#ifndef PETROLENGINE_MULTIBUNDLE_HPP
#define PETROLENGINE_MULTIBUNDLE_HPP

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "core/Package/IPackageSource.hpp"
#include "core/Package/MappedFile.h"

namespace core::package {

    // Парсит мульти-бандл (all_h.bundle → all_0..N.bundle).
    //
    // Отличия от обычного Bundle:
    //   1. Один хедер → много data-файлов
    //   2. Записи содержат явный length (не дельта)
    //   3. Data-файлы открываются лениво при первом read()
    //
    class MultiBundle {
    public:
        // base_path = папка assets, stem = "all"
        // → парсит base_path/all_h.bundle
        explicit MultiBundle(const std::filesystem::path& base_path,
                             const std::string& stem = "all");

        [[nodiscard]] bool has(uint32_t file_id) const;
        [[nodiscard]] std::optional<std::span<const uint8_t>> read(uint32_t file_id);
        [[nodiscard]] std::optional<AssetData> readOwned(uint32_t file_id);

    private:
        struct Entry {
            uint32_t file_id;
            uint32_t offset;
            uint32_t length;
            uint32_t bundle_index;   // номер data-файла (all_X.bundle)
        };

        void loadLegacyAllBundles();

        std::unique_ptr<MappedFile> m_header;
        std::vector<Entry> m_entries;  // отсортированы по file_id

        // Лениво открытые data-файлы: index → MappedFile
        std::unordered_map<uint32_t, std::shared_ptr<const MappedFile>> m_data_files;

        std::filesystem::path m_base_path;
        std::string m_stem;

        const std::shared_ptr<const MappedFile>& ensureDataFile(uint32_t bundle_index);
        [[nodiscard]] const Entry* findEntry(uint32_t file_id) const;
    };

}

#endif
