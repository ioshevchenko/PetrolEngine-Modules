#include "BundleDatabase.hpp"

#include <algorithm>
#include "core/Math/Hash64.hpp"
#include "other/BinaryReader.hpp"

namespace core::package {
    struct FileEntryKey {
        uint64_t extension_hash;
        uint64_t path_hash;
    };

    static bool entry_less(const FileEntry &e, const FileEntryKey &k) {
        if (e.extension_hash != k.extension_hash)
            return e.extension_hash < k.extension_hash;
        return e.path_hash < k.path_hash;
    }

    BundleDatabase::BundleDatabase(const std::filesystem::path &blb_path)
        : m_file(blb_path) {
        auto bytes = m_file.bytes();
        auto header = package::read_at<DatabaseHeader>(bytes, 0);

        const auto *entries_ptr = reinterpret_cast<const FileEntry *>(
            bytes.data() + header.file_entries_offset
        );
        m_entries = std::span(entries_ptr, header.file_entries_count);

        const auto *lang_ptr = reinterpret_cast<const LanguageEntry *>(
            bytes.data() + header.languages_offset
        );
        m_languages = std::span(lang_ptr, header.languages_count);
    }

    std::optional<FileEntry> BundleDatabase::find(uint64_t path_hash, uint64_t ext_hash) const {
        FileEntryKey key{ext_hash, path_hash};
        auto it = std::lower_bound(m_entries.begin(), m_entries.end(), key, entry_less);
        if (it == m_entries.end()) return std::nullopt;
        if (it->extension_hash != ext_hash || it->path_hash != path_hash) return std::nullopt;
        return *it;
    }

    std::optional<FileEntry> BundleDatabase::find(std::string_view path, std::string_view ext) const {
        return find(math::Hash64::hashString(path.data(), 0), math::Hash64::hashString(ext.data(), 0));
    }

    std::vector<FileEntry> BundleDatabase::find_all(uint64_t ext_hash, uint32_t language) const {
        std::vector<FileEntry> result;
        for (auto& e : m_entries) {
            if (e.extension_hash == ext_hash && e.language == language)
                result.push_back(e);
        }
        return result;
    }

    uint32_t BundleDatabase::language_repr(uint64_t language_hash) const {
        for (size_t i = 0; i < m_languages.size(); ++i) {
            if (m_languages[i].language_hash == language_hash)
                return m_languages[i].language_representation;
        }
        return 0;
    }
}
