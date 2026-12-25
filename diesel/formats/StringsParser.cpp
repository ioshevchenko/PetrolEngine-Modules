#include "StringsParser.hpp"
#include "other/BinaryReader.hpp"

namespace diesel {

    using core::package::read_at;

    // .strings binary format (PD2 Win32):
    //
    // Header (32 bytes):
    //   [0]  uint32  (unused)
    //   [4]  uint32  string_count
    //   [8]  uint32  string_count (duplicate)
    //   [12] 20 bytes unknown/reserved
    //
    // Entries (28 bytes each):
    //   [+0]  uint64  (unused)
    //   [+8]  uint64  id_hash  (raw Hash64)
    //   [+16] uint32  (unused)
    //   [+20] uint32  string_offset  (absolute offset to NUL-terminated string)
    //
    // String data:
    //   NUL-terminated UTF-8 strings at the offsets above.

    // Reads NUL-terminated UTF-8 at an absolute offset and applies the $NL; -> newline substitution.
    static std::string readLocString(std::span<const uint8_t> data, size_t off) {
        std::string text;
        for (size_t j = off; j < data.size(); ++j) {
            if (data[j] == 0) break;
            text += static_cast<char>(data[j]);
        }
        for (std::string::size_type pos = 0;
             (pos = text.find("$NL;", pos)) != std::string::npos; )
            text.replace(pos, 4, "\n");
        return text;
    }

    std::vector<LocalizedString> parseStrings(std::span<const uint8_t> data) {
        if (data.size() < 32) return {};

        // Diesel 3.0 (64-bit / GC64) widened .strings like the other arch-dependent assets.
        // Verified byte-exact against a real 3.0 loc file:
        //   Header 56 bytes: [0]u64 unused, [8]u64 count, [16]u64 count_dup, [24]u64=56 ...
        //   Entry  32 bytes: [+0]u64 id_hash, [+8]u64 unused, [+16]u64 string_offset, [+24]u64 flag.
        // 2.x had a 32-byte header (count@4 u32) and 24-byte entries (id@+8, offset@+20 u32).
        // Detect by header width: in 3.0 the u32 at offset 4 is the high dword of the u64 unused
        // field (== 0); in 2.x it is count (nonzero).
        if (read_at<uint32_t>(data, 4) == 0 && read_at<uint64_t>(data, 8) > 0) {
            constexpr size_t HEADER_SIZE = 56;
            constexpr size_t ENTRY_SIZE  = 32;
            const uint64_t count = read_at<uint64_t>(data, 8);
            if (count > 5'000'000 || HEADER_SIZE + count * ENTRY_SIZE > data.size())
                return {};

            std::vector<LocalizedString> result;
            result.reserve(count);
            for (uint64_t i = 0; i < count; ++i) {
                const size_t entry_pos     = HEADER_SIZE + i * ENTRY_SIZE;
                const uint64_t id_hash     = read_at<uint64_t>(data, entry_pos);
                const uint64_t string_off  = read_at<uint64_t>(data, entry_pos + 16);
                if (string_off >= data.size()) continue;
                result.push_back({id_hash, readLocString(data, string_off)});
            }
            return result;
        }

        constexpr size_t HEADER_SIZE = 32;
        constexpr size_t ENTRY_SIZE  = 24;  // 8 + 8 + 4 + 4

        auto count = read_at<uint32_t>(data, 4);
        if (data.size() < HEADER_SIZE + count * ENTRY_SIZE)
            return {};

        std::vector<LocalizedString> result;
        result.reserve(count);

        for (uint32_t i = 0; i < count; ++i) {
            size_t entry_pos = HEADER_SIZE + i * ENTRY_SIZE;

            // skip 8 bytes, read hash, skip 4, read offset
            auto id_hash       = read_at<uint64_t>(data, entry_pos + 8);
            auto string_offset = read_at<uint32_t>(data, entry_pos + 20);

            result.push_back({id_hash, readLocString(data, string_offset)});
        }

        return result;
    }

}
