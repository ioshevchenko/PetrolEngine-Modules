#pragma once
#include <cstdint>
#include <vector>
#include <optional>
#include <span>
#include "diesel/network/WorldSyncCodec.hpp"
#include "diesel/network/WorldSyncProfile.hpp"
#include "diesel/network/LuaValue.hpp"
#include "core/Math/Vector3.hpp"
#include "core/Math/Quaternion.hpp"

namespace network::rpc::worldsync {

    // Wire layout: [1b flagA][1b flagB][2b mode];
    // the transform payload is present iff (flagA && mode == 1).
    struct UnitSnapshotElement {
        bool flagA = false, flagB = false;
        uint8_t mode = 0;                     // 0..3
        core::math::Vector3   position {};    // 3× POS   (present iff flagA && mode==1)
        core::math::Quaternion rotation {};   // smallest-three, ±0.72 / 8b
        core::math::Vector3   linvel {};       // 3× linvel range
        core::math::Vector3   angvel {};       // 3× angvel range
    };

    struct UnitSnapshot {
        uint64_t name_id = 0, unit_id = 0;
        bool flag0 = false, flag1 = false;
        // Historical field names: desc+56 is the 12-bit RPC network id, not a static
        // spawn-list index; desc+60 is the 21-bit global GameObject slot/key id.
        int32_t spawn_index = -1, ext_id = -1;
        int32_t networkId() const { return spawn_index; }
        std::vector<bool> state_mask;
        std::vector<UnitSnapshotElement> elements;
        std::vector<uint8_t> scriptdata_tail;   // 2.x per-unit tail (raw scriptdata)
        // 3.0 only (desc+24 / desc+36 of x64; passed as the position/rotation args of the
        // native spawn call). Raw floats, Diesel world units.
        core::math::Vector3    spawn_pos {};
        core::math::Quaternion spawn_rot {};
        // 3.0 per-unit tail: Lua value reader (instead of scriptdata); empty = none.
        std::optional<LuaValue> tail_value;
    };

    inline void serializeUnit(BitWriter& w, const UnitSnapshot& u,
                              const WorldSyncProfile& prof = DIESEL_2X) {
        if (u.state_mask.size() > 127 || u.elements.size() > 127)
            throw std::length_error("snapshot count exceeds 127");
        w.writeUInt64(u.name_id);
        w.writeUInt64(u.unit_id);
        w.writeBool(u.flag0);
        w.writeBool(u.flag1);
        writeRangedInt(w, u.spawn_index, prof.spawnIndexMin, prof.spawnIndexMax);
        writeRangedInt(w, u.ext_id, prof.extIdMin, prof.extIdMax);
        writeRangedInt(w, static_cast<int32_t>(u.state_mask.size()), 0, 127);
        for (bool b : u.state_mask) w.writeBool(b);
        writeRangedInt(w, static_cast<int32_t>(u.elements.size()), 0, 127);
        for (const auto& e : u.elements) {
            w.writeBool(e.flagA);
            w.writeBool(e.flagB);
            writeRangedInt(w, e.mode, 0, 3);
            if (e.flagA && e.mode == 1) {
                writeQuantized(w, e.position.x, prof.pos);
                writeQuantized(w, e.position.y, prof.pos);
                writeQuantized(w, e.position.z, prof.pos);
                writeQuat(w, e.rotation, prof.quatComp);
                writeQuantized(w, e.linvel.x, prof.linvel);
                writeQuantized(w, e.linvel.y, prof.linvel);
                writeQuantized(w, e.linvel.z, prof.linvel);
                writeQuantized(w, e.angvel.x, prof.angvel);
                writeQuantized(w, e.angvel.y, prof.angvel);
                writeQuantized(w, e.angvel.z, prof.angvel);
            }
        }
        // Tail: [1b present = mission_element_data non-empty] is the LAST bit of the block;
        // then byte-align; then the raw self-delimiting scriptdata (no length prefix).
        w.writeBool(!u.scriptdata_tail.empty());
        w.alignToByte();
        for (uint8_t b : u.scriptdata_tail) w.writeBits(b, 8);
    }

    using TailSize = size_t (*)(std::span<const uint8_t>);

    // Deserialize one unit. `buf` is the full blob buffer; the reader's current byte position
    // marks this unit's start. After the byte-aligned present bit, the tail is a self-delimiting
    // blob whose length comes from the format's tail-size callback over the remaining bytes.
    inline UnitSnapshot deserializeUnit(BitReader& r, std::span<const uint8_t> buf,
                                        const WorldSyncProfile& prof = DIESEL_2X,
                                        TailSize tailSize = nullptr) {
        UnitSnapshot u;
        u.name_id = r.readUInt64();
        u.unit_id = r.readUInt64();
        u.flag0 = r.readBool();
        u.flag1 = r.readBool();
        u.spawn_index = readRangedInt(r, prof.spawnIndexMin, prof.spawnIndexMax);
        u.ext_id = readRangedInt(r, prof.extIdMin, prof.extIdMax);
        const int32_t maskN = readRangedInt(r, 0, 127);
        u.state_mask.resize(maskN < 0 ? 0 : maskN);
        for (int i = 0; i < maskN && !r.overflow(); ++i) u.state_mask[i] = r.readBool();
        const int32_t elemN = readRangedInt(r, 0, 127);
        for (int i = 0; i < elemN && !r.overflow(); ++i) {
            UnitSnapshotElement e;
            e.flagA = r.readBool();
            e.flagB = r.readBool();
            e.mode = static_cast<uint8_t>(readRangedInt(r, 0, 3));
            if (e.flagA && e.mode == 1) {
                e.position.x = readQuantized(r, prof.pos);
                e.position.y = readQuantized(r, prof.pos);
                e.position.z = readQuantized(r, prof.pos);
                e.rotation = readQuat(r, prof.quatComp);
                e.linvel.x = readQuantized(r, prof.linvel);
                e.linvel.y = readQuantized(r, prof.linvel);
                e.linvel.z = readQuantized(r, prof.linvel);
                e.angvel.x = readQuantized(r, prof.angvel);
                e.angvel.y = readQuantized(r, prof.angvel);
                e.angvel.z = readQuantized(r, prof.angvel);
            }
            u.elements.push_back(e);
        }
        const bool present = r.readBool();
        r.alignToByte();
        if (present && !r.overflow()) {
            const size_t start = r.bytePos();
            if (tailSize && start <= buf.size()) {
                const size_t n = tailSize(buf.subspan(start));
                if (n == 0 || n > buf.size() - start) { r.fail(); return u; }
                for (size_t i = 0; i < n && !r.overflow(); ++i)
                    u.scriptdata_tail.push_back(static_cast<uint8_t>(r.readBits(8)));
            } else r.fail();
        }
        return u;
    }

    // ---- Diesel 3.0 (x64) unit record ----
    // [u64 name][u64 unit_id][12 B spawn pos][16 B spawn rot] then one bit block:
    // flag0, flag1, network id (ranged), slot id (ranged), state mask, elements, [tail present]
    // (byte-aligned) and, if present, the tail as a Lua value (string indices into the blob table).
    inline void serializeUnit3(BitWriter& w, const UnitSnapshot& u, const WorldSyncProfile& prof,
                               LuaStringTable& strings) {
        if (u.state_mask.size() > 127 || u.elements.size() > 127)
            throw std::length_error("snapshot count exceeds 127");
        w.writeUInt64(u.name_id);
        w.writeUInt64(u.unit_id);
        w.writeFloat(u.spawn_pos.x); w.writeFloat(u.spawn_pos.y); w.writeFloat(u.spawn_pos.z);
        w.writeFloat(u.spawn_rot.x); w.writeFloat(u.spawn_rot.y);
        w.writeFloat(u.spawn_rot.z); w.writeFloat(u.spawn_rot.w);
        w.writeBool(u.flag0);
        w.writeBool(u.flag1);
        writeRangedInt(w, u.spawn_index, prof.spawnIndexMin, prof.spawnIndexMax);
        writeRangedInt(w, u.ext_id, prof.extIdMin, prof.extIdMax);
        writeRangedInt(w, static_cast<int32_t>(u.state_mask.size()), 0, 127);
        for (bool b : u.state_mask) w.writeBool(b);
        writeRangedInt(w, static_cast<int32_t>(u.elements.size()), 0, 127);
        for (const auto& e : u.elements) {
            w.writeBool(e.flagA);
            w.writeBool(e.flagB);
            writeRangedInt(w, e.mode, 0, 3);
            if (e.flagA && e.mode == 1) {
                writeQuantized(w, e.position.x, prof.pos);
                writeQuantized(w, e.position.y, prof.pos);
                writeQuantized(w, e.position.z, prof.pos);
                writeQuat(w, e.rotation, prof.quatComp);
                writeQuantized(w, e.linvel.x, prof.linvel);
                writeQuantized(w, e.linvel.y, prof.linvel);
                writeQuantized(w, e.linvel.z, prof.linvel);
                writeQuantized(w, e.angvel.x, prof.angvel);
                writeQuantized(w, e.angvel.y, prof.angvel);
                writeQuantized(w, e.angvel.z, prof.angvel);
            }
        }
        w.writeBool(u.tail_value.has_value());
        w.alignToByte();
        if (u.tail_value) writeLuaValue(w, *u.tail_value, strings);
    }

    inline UnitSnapshot deserializeUnit3(BitReader& r, const WorldSyncProfile& prof,
                                         const std::vector<std::string>& strtab) {
        UnitSnapshot u;
        u.name_id = r.readUInt64();
        u.unit_id = r.readUInt64();
        u.spawn_pos.x = r.readFloat(); u.spawn_pos.y = r.readFloat(); u.spawn_pos.z = r.readFloat();
        u.spawn_rot.x = r.readFloat(); u.spawn_rot.y = r.readFloat();
        u.spawn_rot.z = r.readFloat(); u.spawn_rot.w = r.readFloat();
        u.flag0 = r.readBool();
        u.flag1 = r.readBool();
        u.spawn_index = readRangedInt(r, prof.spawnIndexMin, prof.spawnIndexMax);
        u.ext_id = readRangedInt(r, prof.extIdMin, prof.extIdMax);
        const int32_t maskN = readRangedInt(r, 0, 127);
        u.state_mask.resize(maskN < 0 ? 0 : maskN);
        for (int i = 0; i < maskN && !r.overflow(); ++i) u.state_mask[i] = r.readBool();
        const int32_t elemN = readRangedInt(r, 0, 127);
        for (int i = 0; i < elemN && !r.overflow(); ++i) {
            UnitSnapshotElement e;
            e.flagA = r.readBool();
            e.flagB = r.readBool();
            e.mode = static_cast<uint8_t>(readRangedInt(r, 0, 3));
            if (e.flagA && e.mode == 1) {
                e.position.x = readQuantized(r, prof.pos);
                e.position.y = readQuantized(r, prof.pos);
                e.position.z = readQuantized(r, prof.pos);
                e.rotation = readQuat(r, prof.quatComp);
                e.linvel.x = readQuantized(r, prof.linvel);
                e.linvel.y = readQuantized(r, prof.linvel);
                e.linvel.z = readQuantized(r, prof.linvel);
                e.angvel.x = readQuantized(r, prof.angvel);
                e.angvel.y = readQuantized(r, prof.angvel);
                e.angvel.z = readQuantized(r, prof.angvel);
            }
            u.elements.push_back(e);
        }
        const bool present = r.readBool();
        r.alignToByte();
        if (present && !r.overflow()) {
            LuaValue v;
            if (!readLuaValue(r, strtab, v)) { r.fail(); return u; }
            u.tail_value = std::move(v);
        }
        return u;
    }

    struct Blob {
        std::vector<UnitSnapshot> units;
        std::optional<LuaValue> lua_table;   // the `data` argument of the global Lua load(data) (3.0 and 2.x)
    };

    // Shared blob frame (x64, and per x86 World_serialize_blob the 2.x layout):
    // [u32 string table offset][u32 unit count][units][Lua value] ... [u32 n][n NUL strings].
    // Only the per-unit record differs between 2.x (scriptdata tail) and 3.0 (spawn transform + Lua tail).
    template <typename WriteUnit>
    inline std::vector<uint8_t> serializeBlobFrame(size_t unitCount, const std::optional<LuaValue>& table,
                                                   WriteUnit&& writeUnit) {
        LuaStringTable strings;
        BitWriter body;
        body.writeBits(static_cast<uint32_t>(unitCount), 32);
        writeUnit(body, strings);
        // native pushes nil when the save() table ref is invalid
        writeLuaValue(body, table ? *table : LuaValue::nil(), strings);
        BitWriter w;
        w.writeBits(static_cast<uint32_t>(4 + body.sizeBytes()), 32);   // string table offset
        for (uint8_t b : body.bytes()) w.writeBits(b, 8);
        w.writeBits(static_cast<uint32_t>(strings.strings.size()), 32);
        for (const auto& str : strings.strings) {
            for (unsigned char c : str) w.writeBits(c, 8);
            w.writeBits(0, 8);
        }
        return w.bytes();
    }

    inline std::vector<uint8_t> serializeBlob3(const std::vector<UnitSnapshot>& units,
                                               const WorldSyncProfile& prof,
                                               const std::optional<LuaValue>& table) {
        return serializeBlobFrame(units.size(), table, [&](BitWriter& body, LuaStringTable& strings) {
            for (const auto& u : units) serializeUnit3(body, u, prof, strings);
        });
    }

    // Reads the string table + frame; `readUnits(reader, count, strtab, spanOfUnitRegion)` fills the units.
    template <typename ReadUnits>
    inline std::optional<Blob> deserializeBlobFrame(std::span<const uint8_t> bytes, size_t minUnitBytes,
                                                    ReadUnits&& readUnits) {
        BitReader head(bytes.data(), bytes.size());
        const uint32_t strOff = head.readBits(32);
        if (head.overflow() || strOff < 4 || strOff > bytes.size()) return std::nullopt;
        // String table: [i32 n][n x NUL-terminated string] (native per entry).
        BitReader sr(bytes.data() + strOff, bytes.size() - strOff);
        const auto n = static_cast<int32_t>(sr.readBits(32));
        if (sr.overflow() || n < 0 || static_cast<size_t>(n) > bytes.size()) return std::nullopt;
        std::vector<std::string> strtab;
        strtab.reserve(static_cast<size_t>(n));
        for (int32_t i = 0; i < n; ++i) {
            std::string str;
            for (;;) {
                const uint32_t c = sr.readBits(8);
                if (sr.overflow()) return std::nullopt;
                if (c == 0) break;
                str.push_back(static_cast<char>(c));
            }
            strtab.push_back(std::move(str));
        }
        if (!sr.atEnd()) return std::nullopt;   // nothing may follow the string table
        // Units + table live between the offset field and the string table.
        const auto region = bytes.subspan(4, strOff - 4);
        BitReader r(region.data(), region.size());
        const uint32_t count = r.readBits(32);
        if (r.overflow()) return std::nullopt;
        if (count > bytes.size() / minUnitBytes) return std::nullopt;
        Blob blob;
        blob.units.reserve(count);
        if (!readUnits(r, count, strtab, region, blob.units)) return std::nullopt;
        LuaValue table;
        if (!readLuaValue(r, strtab, table)) return std::nullopt;
        if (!r.atEnd()) return std::nullopt;     // the Lua value ends exactly at the string table
        blob.lua_table = std::move(table);
        return blob;
    }

    inline std::optional<Blob> deserializeBlob3(std::span<const uint8_t> bytes, const WorldSyncProfile& prof) {
        constexpr size_t kMinUnitBytes = 16 + 28 + 7;   // ids + spawn transform + bit block
        return deserializeBlobFrame(bytes, kMinUnitBytes,
            [&](BitReader& r, uint32_t count, const std::vector<std::string>& strtab,
                std::span<const uint8_t>, std::vector<UnitSnapshot>& out) {
                for (uint32_t i = 0; i < count; ++i) {
                    UnitSnapshot u = deserializeUnit3(r, prof, strtab);
                    if (r.overflow()) return false;
                    out.push_back(std::move(u));
                }
                return true;
            });
    }

    // 2.x blob: same frame, per-unit records keep the 2.x layout (scriptdata tail).
    inline std::vector<uint8_t> serializeBlob2(const std::vector<UnitSnapshot>& units,
                                               const WorldSyncProfile& prof,
                                               const std::optional<LuaValue>& table) {
        return serializeBlobFrame(units.size(), table, [&](BitWriter& body, LuaStringTable&) {
            for (const auto& u : units) serializeUnit(body, u, prof);
        });
    }

    inline std::optional<Blob> deserializeBlob2(std::span<const uint8_t> bytes, const WorldSyncProfile& prof,
                                                TailSize tailSize = nullptr) {
        constexpr size_t kMinUnitBytes = 23;   // 16 ids + 7B min bit block
        return deserializeBlobFrame(bytes, kMinUnitBytes,
            [&](BitReader& r, uint32_t count, const std::vector<std::string>&,
                std::span<const uint8_t> region, std::vector<UnitSnapshot>& out) {
                for (uint32_t i = 0; i < count; ++i) {
                    UnitSnapshot u = deserializeUnit(r, region, prof, tailSize);
                    if (r.overflow()) return false;
                    out.push_back(std::move(u));
                }
                return true;
            });
    }

    // `table` is the global Lua save(data) table (both versions; nil when absent).
    inline std::vector<uint8_t> serializeBlob(const std::vector<UnitSnapshot>& units,
                                              const WorldSyncProfile& prof = DIESEL_2X,
                                              const std::optional<LuaValue>& table = std::nullopt) {
        return prof.v3Layout ? serializeBlob3(units, prof, table) : serializeBlob2(units, prof, table);
    }

    inline std::optional<Blob> deserializeBlob(std::span<const uint8_t> bytes,
                                               const WorldSyncProfile& prof = DIESEL_2X,
                                               TailSize tailSize = nullptr) {
        return prof.v3Layout ? deserializeBlob3(bytes, prof) : deserializeBlob2(bytes, prof, tailSize);
    }

}
