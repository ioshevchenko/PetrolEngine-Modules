#include "CrateFormat.hpp"
#include <cstring>

namespace core::package {
    // 4CC tags at +0 of each container, as little-endian u32. The engine itself never
    // validates them (its reader seeks straight past the first 4 bytes), so this check is
    // ours alone — but it is the only cheap way to reject a truncated or wrong file before
    // trusting the counts that follow.
    static constexpr uint32_t kCrateMagic = 0x494F4159;  // ".crate"
    static constexpr uint32_t kPropsMagic = 0x49525559;  // "crates.properties"

    static uint32_t rd32(std::span<const uint8_t> b, size_t off) {
        uint32_t x = 0; std::memcpy(&x, b.data() + off, 4); return x;
    }

    static uint64_t rd64(std::span<const uint8_t> b, size_t off) {
        uint64_t x = 0; std::memcpy(&x, b.data() + off, 8); return x;
    }

    static uint16_t rd16(std::span<const uint8_t> b, size_t off) {
        uint16_t x = 0; std::memcpy(&x, b.data() + off, 2); return x;
    }

    std::optional<CrateHeader> parseCrateHeader(std::span<const uint8_t> b) {
        if (b.size() < 16) return std::nullopt;
        if (rd32(b, 0) != kCrateMagic) return std::nullopt;
        return CrateHeader{rd16(b, 4), rd16(b, 6), rd64(b, 8)};
    }

    std::optional<std::vector<CrateAssetEntry>> parseCrateTable(std::span<const uint8_t> b) {
        auto hdr = parseCrateHeader(b);
        if (!hdr) return std::nullopt;
        uint64_t count = hdr->entry_count;
        size_t need = 16 + count * sizeof(CrateAssetEntry);
        if (count > (b.size() / sizeof(CrateAssetEntry)) || b.size() < need) return std::nullopt;
        std::vector<CrateAssetEntry> out(count);
        std::memcpy(out.data(), b.data() + 16, count * sizeof(CrateAssetEntry));
        return out;
    }

    std::vector<uint64_t> parseCratesProperties(std::span<const uint8_t> b) {
        std::vector<uint64_t> keys;
        if (b.size() < 12) return keys;
        if (rd32(b, 0) != kPropsMagic) return keys;
        uint64_t count = rd64(b, 4);
        if (b.size() < 12 || count > (b.size() - 12) / 16) return keys;
        keys.reserve(count);
        for (uint64_t i = 0; i < count; ++i) keys.push_back(rd64(b, 12 + i * 16));
        return keys;
    }

    // crates.properties: 12-byte header (magic u32 @0, count u64 @4), then 16-byte records
    // { language_hash u64, language_flag u32, pad u32 }. The flag is the bit an asset's
    // CrateAssetEntry.flags carries for that language (verified against real assets).
    std::vector<std::pair<uint64_t, uint32_t>> parseCratesLanguages(std::span<const uint8_t> b) {
        std::vector<std::pair<uint64_t, uint32_t>> out;
        if (b.size() < 12) return out;
        if (rd32(b, 0) != kPropsMagic) return out;
        uint64_t count = rd64(b, 4);
        if (count > (b.size() - 12) / 16) return out;
        out.reserve(count);
        for (uint64_t i = 0; i < count; ++i) {
            uint64_t h = rd64(b, 12 + i * 16);
            uint32_t f = 0; std::memcpy(&f, b.data() + 12 + i * 16 + 8, 4);
            out.emplace_back(h, f);
        }
        return out;
    }
}
