#ifndef PETROLENGINE_CACHE_HPP
#define PETROLENGINE_CACHE_HPP
#include <cstdint>

namespace core::package {
#pragma pack(push, 1)

    struct CacheHeader {
        char     magic[4];      // "PETC"
        uint32_t version;       // 1
        uint32_t bundle_count;
        uint32_t entry_count;
    };
    static_assert(sizeof(CacheHeader) == 16);

    struct CacheEntry {
        uint32_t file_id;
        uint32_t bundle_index;
    };
    static_assert(sizeof(CacheEntry) == 8);

#pragma pack(pop)
}

#endif
