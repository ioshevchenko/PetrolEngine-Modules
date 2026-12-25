#ifndef PETROLENGINE_BUNDLEDATABASEFORMAT_HPP
#define PETROLENGINE_BUNDLEDATABASEFORMAT_HPP

#include <cstdint>

namespace core::package {

#pragma pack(push, 1)

    struct DatabaseHeader {
        uint32_t languages_tag;
        uint32_t languages_count;
        uint32_t languages_count_dup;
        uint32_t languages_offset;
        uint32_t unknown_0;
        uint32_t unknown_1;
        uint32_t unknown_2;
        uint32_t file_entries_count;
        uint32_t file_entries_count_dup;
        uint32_t file_entries_offset;
        uint32_t unknown_3;
        uint32_t unknown_4;
        uint32_t unknown_5;
        uint32_t unknown_6;
    };
    static_assert(sizeof(DatabaseHeader) == 56);

    struct LanguageEntry {
        uint64_t language_hash;
        uint32_t language_representation;
        uint32_t unknown;
    };
    static_assert(sizeof(LanguageEntry) == 16);

    struct FileEntry {
        uint64_t extension_hash;
        uint64_t path_hash;
        uint32_t language;
        uint32_t unknown_0;
        uint32_t file_id;
        uint32_t unknown_1;
    };
    static_assert(sizeof(FileEntry) == 32);

#pragma pack(pop)

}

#endif