#ifndef PETROLENGINE_BUNDLEFORMAT_HPP
#define PETROLENGINE_BUNDLEFORMAT_HPP
#include <cstdint>

namespace core::package {
#pragma pack(push, 1)

    struct BundleHeader {
        uint32_t section_size;
        uint32_t section_tag;
        uint32_t file_entries_count;
        uint32_t file_entries_count_dup;
        uint32_t file_entries_offset;
        uint32_t file_entries_tag;
    };
    static_assert(sizeof(BundleHeader) == 24);

    struct BundleEntryShort {
        uint32_t file_id;
        uint32_t address;
    };
    static_assert(sizeof(BundleEntryShort) == 8);

    struct BundleEntryLong {
        uint32_t file_id;
        uint32_t address;
        uint32_t length;
    };
    static_assert(sizeof(BundleEntryLong) == 12);

#pragma pack(pop)
}

#endif