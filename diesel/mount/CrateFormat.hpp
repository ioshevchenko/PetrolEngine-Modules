#ifndef PETROLENGINE_CRATEFORMAT_HPP
#define PETROLENGINE_CRATEFORMAT_HPP
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace core::package {
#pragma pack(push, 1)
    struct CrateAssetEntry {
        uint64_t type_id;      // +0  idstring(ext)
        uint64_t name_id;      // +8  idstring(path)  <- key
        uint64_t offset;       // +16 FILE offset of the compressed blob
        uint64_t decomp_size;  // +24 inflated size
        uint64_t comp_size;    // +32 stored (zlib) size
        uint64_t flags;        // +40
    };
    static_assert(sizeof(CrateAssetEntry) == 48);
#pragma pack(pop)

    // A .crate's 16-byte header. Note `priority`: the engine layers crates by this field,
    // NOT by filename — a higher value overrides entries provided by a lower one. Shipped
    // assets use 0, patch_0_0 = 1, patch_1_0 = 2. The magic is a 4CC packer tag the engine
    // never validates, so we check it ourselves (it is the only cheap sanity gate).
    struct CrateHeader {
        uint16_t version;      // +4  (1 in every shipped crate)
        uint16_t priority;     // +6  layering precedence
        uint64_t entry_count;  // +8
    };

    // Parse just the 16-byte header. nullopt on bad magic / short buffer. Cheap enough to
    // call on every candidate file before deciding mount order.
    std::optional<CrateHeader> parseCrateHeader(std::span<const uint8_t> crate_bytes);

    // Parse a .crate's header + AssetEntry table. nullopt on bad magic / short buffer.
    std::optional<std::vector<CrateAssetEntry>> parseCrateTable(std::span<const uint8_t> crate_bytes);
    // Parse crates.properties -> the entry keys.
    std::vector<uint64_t> parseCratesProperties(std::span<const uint8_t> bytes);
    // Parse crates.properties -> (language_hash, language_flag) pairs.
    std::vector<std::pair<uint64_t, uint32_t>> parseCratesLanguages(std::span<const uint8_t> bytes);
}
#endif
