#include "ScriptDataParser.hpp"
#include "other/BinaryReader.hpp"

namespace core::package {

    struct SectionOffsets {
        uint32_t floats;
        uint32_t strings;
        uint32_t vectors;
        uint32_t quaternions;
        uint32_t idstrings;
        uint32_t tables;
    };

    enum ItemType : uint8_t {
        TYPE_NIL = 0, TYPE_FALSE = 1, TYPE_TRUE = 2,
        TYPE_FLOAT = 3, TYPE_STRING = 4, TYPE_VECTOR = 5,
        TYPE_QUATERNION = 6, TYPE_IDSTRING = 7, TYPE_TABLE = 8,
    };

    // Layout differences between Diesel 2.x (32-bit, win32) and Diesel 3.0 (64-bit, x64/GC64).
    // The item ref (u32 = type<<24 | index24), the type enum, and the table entry pair (8 bytes:
    // key u32 + value u32) are IDENTICAL in both. Only the on-disk widths of the header section
    // descriptors, the root item position, the string/idstring entries, and the table descriptor
    // widen in 3.0. See the engine notes.
    struct SDLayout {
        bool wide;                 // 3.0 (64-bit) vs 2.x (32-bit)
        size_t stringEntry;        // 8 (2.x) / 16 (3.0)
        size_t stringOffsetField;  // +4 (2.x) / +8 (3.0)
        size_t idstringEntry;      // 8 (2.x) / 16 (3.0)
        size_t tableStride;        // 20 (2.x) / 40 (3.0)
    };

    static float sdReadFloat(std::span<const uint8_t> data,
                             const SectionOffsets& sec, uint32_t index) {
        return read_at<float>(data, sec.floats + index * 4);
    }

    static std::string sdReadString(std::span<const uint8_t> data,
                                    const SectionOffsets& sec, const SDLayout& lay,
                                    uint32_t index) {
        size_t entry_pos = sec.strings + index * lay.stringEntry;
        auto str_offset = read_at<uint32_t>(data, entry_pos + lay.stringOffsetField);

        std::string result;
        for (size_t i = str_offset; i < data.size(); ++i) {
            if (data[i] == 0) break;
            result += static_cast<char>(data[i]);
        }
        return result;
    }

    // Forward declaration
    static std::shared_ptr<ScriptDataValue> sdParseItem(
        std::span<const uint8_t> data, const SectionOffsets& sec, const SDLayout& lay, size_t offset);

    static std::shared_ptr<ScriptDataValue> sdReadTable(
        std::span<const uint8_t> data, const SectionOffsets& sec, const SDLayout& lay, uint32_t index)
    {
        size_t pos = sec.tables + index * lay.tableStride;

        // meta_idx is a 32-bit SIGNED int at +0 in BOTH layouts; -1 means "no _meta". Only
        // count/items widen to u64 in 3.0. Reading meta_idx as int64 was the bug: a no-meta table's
        // 0xFFFFFFFF sentinel became +4294967295 -> hasMeta -> sdReadString(huge) -> OOB throw.
        int32_t  meta_idx;
        int64_t  item_count;
        int64_t  items_offset;
        if (lay.wide) {
            // 3.0 table descriptor (40 bytes): {meta_idx i32 @0, ? @4, count u64 @8,
            // capacity u64 @16, items_offset u64 @24, trailing u64 @32}.
            meta_idx     = read_at<int32_t>(data, pos);
            item_count   = read_at<int64_t>(data, pos + 8);
            items_offset = read_at<int64_t>(data, pos + 24);
        } else {
            // 2.x table descriptor (20 bytes): {meta_idx i32 @0, count i32 @4, ? @8,
            // items_offset i32 @12, ? @16}.
            meta_idx     = read_at<int32_t>(data, pos);
            item_count   = read_at<int32_t>(data, pos + 4);
            items_offset = read_at<int32_t>(data, pos + 12);
        }

        // Bound the entry list to the buffer. A wrong 32/64-bit layout guess yields a garbage
        // count/offset here; throwing lets parseScriptData fall back to the other layout instead
        // of looping over millions of bogus entries. For a correctly-detected file the entries
        // always lie inside the buffer, so this never fires.
        if (item_count < 0 || items_offset < 0 ||
            static_cast<size_t>(items_offset) + static_cast<size_t>(item_count) * 8 > data.size()) {
            throw std::out_of_range("sdReadTable: entry list out of bounds");
        }

        SDTable table;

        const bool hasMeta = (meta_idx >= 0);
        if (hasMeta)
            table.meta = sdReadString(data, sec, lay, static_cast<uint32_t>(meta_idx));

        for (int64_t i = 0; i < item_count; ++i) {
            // Table entry pair is 8 bytes in both layouts: key item (u32) + value item (u32).
            size_t pair_pos = static_cast<size_t>(items_offset) + static_cast<size_t>(i) * 8;

            auto key_node   = sdParseItem(data, sec, lay, pair_pos);
            auto value_node = sdParseItem(data, sec, lay, pair_pos + 4);

            // Ключ → строка (как в C# reference: key.ToString())
            std::string key_str;
            auto& kv = key_node->v;
            if (std::holds_alternative<float>(kv)) {
                float f = std::get<float>(kv);
                // Целый ключ → "1", "2", ... (для совместимости с ipairs)
                if (f == static_cast<int>(f) && f >= 1)
                    key_str = std::to_string(static_cast<int>(f));
                else
                    key_str = std::to_string(f);
            } else if (std::holds_alternative<std::string>(kv)) {
                key_str = std::get<std::string>(kv);
            } else if (std::holds_alternative<uint64_t>(kv)) {
                key_str = std::to_string(std::get<uint64_t>(kv));
            } else {
                key_str = std::to_string(i + 1);
            }

            table.entries.emplace_back(std::move(key_str), std::move(value_node));
        }

        auto result = std::make_shared<ScriptDataValue>();
        result->v = std::move(table);
        return result;
    }

    static std::shared_ptr<ScriptDataValue> sdParseItem(
        std::span<const uint8_t> data, const SectionOffsets& sec, const SDLayout& lay, size_t offset)
    {
        auto raw = read_at<uint32_t>(data, offset);
        uint32_t index = raw & 0x00FFFFFF;
        uint8_t  type  = static_cast<uint8_t>((raw >> 24) & 0xFF);

        auto val = std::make_shared<ScriptDataValue>();

        switch (type) {
            case TYPE_NIL:
                val->v = nullptr;
                break;
            case TYPE_FALSE:
                val->v = false;
                break;
            case TYPE_TRUE:
                val->v = true;
                break;
            case TYPE_FLOAT:
                val->v = sdReadFloat(data, sec, index);
                break;
            case TYPE_STRING:
                val->v = sdReadString(data, sec, lay, index);
                break;
            case TYPE_VECTOR: {
                size_t vpos = sec.vectors + index * 12;
                SDVector v{
                    read_at<float>(data, vpos),
                    read_at<float>(data, vpos + 4),
                    read_at<float>(data, vpos + 8)
                };
                val->v = v;
                break;
            }
            case TYPE_QUATERNION: {
                size_t qpos = sec.quaternions + index * 16;
                SDQuaternion q{
                    read_at<float>(data, qpos),
                    read_at<float>(data, qpos + 4),
                    read_at<float>(data, qpos + 8),
                    read_at<float>(data, qpos + 12)
                };
                val->v = q;
                break;
            }
            case TYPE_IDSTRING: {
                // idstring entry: 8 bytes (2.x) / 16 bytes (3.0), hash is the leading u64.
                size_t ipos = sec.idstrings + index * lay.idstringEntry;
                val->v = read_at<uint64_t>(data, ipos);
                break;
            }
            case TYPE_TABLE:
                return sdReadTable(data, sec, lay, index);
            default:
                val->v = nullptr;
                break;
        }
        return val;
    }

    // Diesel 3.0 header: 6 section descriptors x 32 bytes {?, count u64 @8, capacity u64 @16,
    // offset u64 @24}; root item ref (u32) at offset 200 (192-byte header + 8). Detected by
    // validating that all six 64-bit section offsets fit in the buffer (a 32-bit file read as u64
    // yields huge out-of-range values, so this discriminates cleanly).
    static bool looksLike64(std::span<const uint8_t> data) {
        if (data.size() < 208) return false;
        uint8_t rootType = static_cast<uint8_t>(read_at<uint32_t>(data, 200) >> 24);
        if (rootType < 1 || rootType > 8) return false;
        for (int i = 0; i < 6; ++i) {
            uint64_t off = read_at<uint64_t>(data, static_cast<size_t>(i) * 32 + 24);
            if (off != 0 && off > data.size()) return false;
        }
        return true;
    }

    // Fills sec/lay/rootOffset for the requested width. Returns false if the buffer is too small
    // to even hold that layout's header (so the caller can skip that attempt).
    static bool sdSetupLayout(std::span<const uint8_t> data, bool wide,
                              SectionOffsets& sec, SDLayout& lay, size_t& rootOffset) {
        if (wide) {
            if (data.size() < 208) return false;
            // idstring entry is 8 bytes (u64 hash), not 16 — the hash is already 64-bit so this
            // section does not widen in 3.0. A .world file full of idstrings would otherwise drive
            // index*16 past the section and throw, causing a bad 32-bit fallback.
            lay = SDLayout{ /*wide*/ true, /*stringEntry*/ 16, /*stringOffsetField*/ 8,
                            /*idstringEntry*/ 8, /*tableStride*/ 40 };
            sec.floats      = static_cast<uint32_t>(read_at<uint64_t>(data, 0 * 32 + 24));
            sec.strings     = static_cast<uint32_t>(read_at<uint64_t>(data, 1 * 32 + 24));
            sec.vectors     = static_cast<uint32_t>(read_at<uint64_t>(data, 2 * 32 + 24));
            sec.quaternions = static_cast<uint32_t>(read_at<uint64_t>(data, 3 * 32 + 24));
            sec.idstrings   = static_cast<uint32_t>(read_at<uint64_t>(data, 4 * 32 + 24));
            sec.tables      = static_cast<uint32_t>(read_at<uint64_t>(data, 5 * 32 + 24));
            rootOffset = 200;
        } else {
            if (data.size() < 104) return false;
            lay = SDLayout{ /*wide*/ false, /*stringEntry*/ 8, /*stringOffsetField*/ 4,
                            /*idstringEntry*/ 8, /*tableStride*/ 20 };
            sec.floats      = read_at<uint32_t>(data, 12);
            sec.strings     = read_at<uint32_t>(data, 28);
            sec.vectors     = read_at<uint32_t>(data, 44);
            sec.quaternions = read_at<uint32_t>(data, 60);
            sec.idstrings   = read_at<uint32_t>(data, 76);
            sec.tables      = read_at<uint32_t>(data, 92);
            rootOffset = 100;
        }
        return true;
    }

    std::shared_ptr<ScriptDataValue> parseScriptData(std::span<const uint8_t> data) {
        // Try the width the header discriminator prefers, then fall back to the other one. The
        // 32/64-bit detector can false-positive on large files (a 2.x heist scriptdata read as
        // 64-bit produces garbage section offsets and blows past the buffer), so a parse that
        // throws out_of_range means "wrong layout" — retry with the alternative before giving up.
        const bool prefer64 = looksLike64(data);
        for (int attempt = 0; attempt < 2; ++attempt) {
            const bool wide = (attempt == 0) ? prefer64 : !prefer64;
            SectionOffsets sec{};
            SDLayout lay{};
            size_t rootOffset = 0;
            if (!sdSetupLayout(data, wide, sec, lay, rootOffset)) continue;
            try {
                return sdParseItem(data, sec, lay, rootOffset);
            } catch (const std::out_of_range&) {
                // Wrong layout guess or corrupt data — fall through to the alternative width.
            }
        }
        return nullptr;
    }

}
