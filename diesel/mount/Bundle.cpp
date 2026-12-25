#include "Bundle.hpp"

#include <algorithm>
#include <stdexcept>
#include "other/BinaryReader.hpp"

namespace core::package {
    Bundle::Bundle(const std::filesystem::path &bundle_name) {
        m_header_file = std::make_unique<MappedFile>(std::filesystem::path(bundle_name).concat("_h.bundle"));
        m_data_file = std::make_unique<MappedFile>(std::filesystem::path(bundle_name).concat(".bundle"));

        auto hbytes = m_header_file->bytes();

        auto footer_offset = read_at<uint32_t>(hbytes, 0);
        auto count = read_at<uint32_t>(hbytes, 4);
        auto count_dup = read_at<uint32_t>(hbytes, 8);
        auto entries_offset = read_at<uint32_t>(hbytes, 12);

        if (count != count_dup) {
            throw std::runtime_error{"count != count_dup"};
        }

        if (count == 0) return;

        size_t pos = entries_offset + 4;
        for (uint32_t i = 0; i < count; ++i) {
            auto id = read_at<uint32_t>(hbytes, pos);
            auto addr = read_at<uint32_t>(hbytes, pos + 4);

            m_entries.push_back({id, addr, 0});
            pos += 8;
        }

        for (size_t i = 0; i < m_entries.size() - 1; ++i) {
            m_entries[i].length = m_entries[i + 1].offset - m_entries[i].offset;
        }

        m_entries.back().length = m_data_file->size() - m_entries.back().offset;

        std::ranges::sort(m_entries,
                          [](const Entry &a, const Entry &b) {
                              return a.file_id < b.file_id;
                          }
        );

        m_stem = bundle_name.generic_string();
    }

    std::optional<std::span<const uint8_t> > Bundle::read(uint32_t file_id) const {
        auto it = std::lower_bound(m_entries.begin(), m_entries.end(), file_id,
                                   [](const Entry &e, uint32_t id) {
                                       return e.file_id < id;
                                   }
        );

        if (it == m_entries.end() || it->file_id != file_id)
            return std::nullopt;

        return std::span(
            m_data_file->bytes().data() + it->offset,
            it->length
        );
    }

    const std::vector<Bundle::Entry> &Bundle::entries() const {
        return m_entries;
    }

    std::string Bundle::name() const {
        return m_stem;
    }

    bool Bundle::has(uint32_t file_id) const {
        auto it = std::lower_bound(m_entries.begin(), m_entries.end(), file_id,
            [](const Entry& e, uint32_t id) {
                return e.file_id < id;
            }
        );
        return it != m_entries.end() && it->file_id == file_id;
    }
}
