#include "MultiBundle.hpp"
#include "other/BinaryReader.hpp"
#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace core::package {

    MultiBundle::MultiBundle(const std::filesystem::path& base_path,
                             const std::string& stem)
        : m_base_path(base_path)
        , m_stem(stem)
    {
        // 1. Открываем all_h.bundle
        auto header_path = base_path / (stem + "_h.bundle");
        if (!std::filesystem::is_regular_file(header_path)) {
            loadLegacyAllBundles();
            return;
        }
        m_header = std::make_unique<MappedFile>(header_path);

        auto h = m_header->bytes();

        // Заголовок мульти-бандла:
        //   [0]  u32  eof_offset    (не используем)
        //   [4]  u32  bundle_count  — кол-во под-бандлов
        //   [8]  u32  unknown
        //   [12] u32  toc_offset    — где начинается таблица под-бандлов
        //   [16] u32  unknown
        auto bundle_count = read_at<uint32_t>(h, 4);
        auto toc_offset   = read_at<uint32_t>(h, 12);

        // 2. Читаем таблицу под-бандлов
        // Начало: toc_offset + 4 (пропускаем tag)
        // Каждая запись под-бандла — 28 байт (x32):
        //   i32  index
        //   u32  unknown
        //   u32  entry_count
        //   u32  entry_count_dup
        //   u32  entries_offset
        //   u32  unknown
        //   u32  one
        size_t pos = toc_offset + 4;

        for (uint32_t i = 0; i < bundle_count; ++i) {
            auto index         = read_at<int32_t>(h, pos);
            // skip unknown
            auto entry_count   = read_at<uint32_t>(h, pos + 8);
            auto entry_dup     = read_at<uint32_t>(h, pos + 12);
            auto entries_off   = read_at<uint32_t>(h, pos + 16);
            // skip unknown
            auto one           = read_at<uint32_t>(h, pos + 24);
            pos += 28;

            if (one != 1 || entry_count != entry_dup)
                continue;  // невалидная запись — пропускаем

            // 3. Читаем записи файлов для этого под-бандла
            // По (entries_offset + 4), каждая 12 байт: id, address, length
            size_t epos = entries_off + 4;
            for (uint32_t j = 0; j < entry_count; ++j) {
                Entry e{};
                e.file_id      = read_at<uint32_t>(h, epos);
                e.offset       = read_at<uint32_t>(h, epos + 4);
                e.length       = read_at<uint32_t>(h, epos + 8);
                e.bundle_index = static_cast<uint32_t>(index);
                m_entries.push_back(e);
                epos += 12;
            }
        }

        // 4. Сортируем по file_id для бинарного поиска
        std::ranges::sort(m_entries,
            [](const Entry& a, const Entry& b) {
                return a.file_id < b.file_id;
            }
        );
    }

    void MultiBundle::loadLegacyAllBundles() {
        // PAYDAY: The Heist stores all_X bundles as individual headers with an explicit
        // section tag/offset layout instead of the single all_h.bundle table of contents:
        //   u32 section_size, u32 section_tag (0), u32 count, u32 count_dup,
        //   u32 entries_offset, u32 entries_tag, then {u32 id, u32 address, u32 length}.
        namespace fs = std::filesystem;
        std::error_code ec;
        std::vector<fs::path> headers;
        for (fs::directory_iterator it(m_base_path, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec) || ec) continue;
            const auto name = it->path().filename().string();
            constexpr std::string_view prefix = "all_";
            constexpr std::string_view suffix = "_h.bundle";
            if (!name.starts_with(prefix) || !name.ends_with(suffix)) continue;
            const std::string_view number(name.data() + prefix.size(),
                                          name.size() - prefix.size() - suffix.size());
            uint32_t index = 0;
            const auto [number_end, parse_error] =
                std::from_chars(number.data(), number.data() + number.size(), index);
            if (parse_error != std::errc{} || number_end != number.data() + number.size()) continue;
            headers.push_back(it->path());
        }
        std::ranges::sort(headers);

        for (const auto& header : headers) {
            const auto name = header.filename().string();
            const std::string_view number(name.data() + 4, name.size() - 4 - 9);
            uint32_t bundle_index = 0;
            const auto [number_end, parse_error] =
                std::from_chars(number.data(), number.data() + number.size(), bundle_index);
            if (parse_error != std::errc{} || number_end != number.data() + number.size()) continue;

            std::ifstream file(header, std::ios::binary);
            if (!file) continue;
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
            if (bytes.size() < 28) continue;
            const std::span<const uint8_t> span(bytes);
            const auto section_size = read_at<uint32_t>(span, 0);
            const auto section_tag = read_at<uint32_t>(span, 4);
            const auto count = read_at<uint32_t>(span, 8);
            const auto count_dup = read_at<uint32_t>(span, 12);
            if (section_tag != 0 || count == 0 || count != count_dup) continue;
            const uint64_t entries_offset = uint64_t{read_at<uint32_t>(span, 16)} + 4;
            if (entries_offset + uint64_t{count} * 12 != section_size) continue;
            if (entries_offset + uint64_t{count} * 12 > bytes.size()) continue;

            const auto data_path = m_base_path / ("all_" + std::to_string(bundle_index) + ".bundle");
            std::error_code size_ec;
            const auto data_size = fs::file_size(data_path, size_ec);
            if (size_ec) continue;

            for (uint32_t i = 0; i < count; ++i) {
                const size_t entry_offset = static_cast<size_t>(entries_offset) + size_t{i} * 12;
                const auto file_id = read_at<uint32_t>(span, entry_offset);
                const auto address = read_at<uint32_t>(span, entry_offset + 4);
                const auto length = read_at<uint32_t>(span, entry_offset + 8);
                if (uint64_t{address} + length > data_size) continue;
                m_entries.push_back(Entry{file_id, address, length, bundle_index});
            }
        }

        std::stable_sort(m_entries.begin(), m_entries.end(),
            [](const Entry& a, const Entry& b) {
                return a.file_id < b.file_id;
            }
        );
    }

    const MultiBundle::Entry* MultiBundle::findEntry(uint32_t file_id) const {
        auto it = std::lower_bound(m_entries.begin(), m_entries.end(), file_id,
            [](const Entry& e, uint32_t id) { return e.file_id < id; }
        );
        if (it != m_entries.end() && it->file_id == file_id)
            return &(*it);
        return nullptr;
    }

    bool MultiBundle::has(uint32_t file_id) const {
        return findEntry(file_id) != nullptr;
    }

    const std::shared_ptr<const MappedFile>& MultiBundle::ensureDataFile(uint32_t bundle_index) {
        auto it = m_data_files.find(bundle_index);
        if (it != m_data_files.end())
            return it->second;

        // Открываем all_X.bundle при первом обращении
        auto data_path = m_base_path
            / (m_stem + "_" + std::to_string(bundle_index) + ".bundle");

        return m_data_files.emplace(bundle_index, std::make_shared<const MappedFile>(data_path))
            .first->second;
    }

    std::optional<std::span<const uint8_t>> MultiBundle::read(uint32_t file_id) {
        if (auto data = readOwned(file_id))
            return data->bytes();
        return std::nullopt;
    }

    std::optional<AssetData> MultiBundle::readOwned(uint32_t file_id) {
        auto* entry = findEntry(file_id);
        if (!entry) return std::nullopt;

        const auto& data_file = ensureDataFile(entry->bundle_index);
        if (data_file->size() == 0)
            return std::nullopt;

        if (entry->offset + entry->length > data_file->size())
            return std::nullopt;

        return AssetData(std::span(
            data_file->bytes().data() + entry->offset,
            entry->length
        ), data_file);
    }

}
