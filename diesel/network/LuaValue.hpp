#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>
#include "diesel/network/BitStream.hpp"

namespace network::rpc::worldsync {

    // Userdata type ids of the six factory classes and the one registered type-10 handler class
    // (GameObject).
    inline constexpr uint32_t kUdVector3  = 0x02B4DAB5;   // 12 B: f32 x,y,z
    inline constexpr uint32_t kUdRotation = 0x80A63668;   // 16 B: raw quaternion (assumed x,y,z,w)
    inline constexpr uint32_t kUdPolar    = 0xE266CFD6;   // 12 B: 3 x f32
    inline constexpr uint32_t kUdColor    = 0x9CF6D6B8;   // 16 B: 4 x f32 (r,g,b,a)
    inline constexpr uint32_t kUdIdstring = 0xAE055CEA;   //  8 B: u64 hash
    inline constexpr uint32_t kUdSlotMask = 0x362752E8;   //  8 B: 2 x u32
    inline constexpr uint32_t kHandleClassUnit = 0x1B630B6F;

    // Fixed payload size of a type-9 userdata, -1 for an unknown type id.
    inline constexpr int userdataPayloadSize(uint32_t typeId) {
        switch (typeId) {
            case kUdVector3: case kUdPolar: return 12;
            case kUdRotation: case kUdColor: return 16;
            case kUdIdstring: case kUdSlotMask: return 8;
            default: return -1;
        }
    }

    // Sol-free Lua value tree for the Diesel world-sync blob (3.0 x64 and, per x86, 2.x). The
    // blob carries the `data` table of the global Lua `save(data)`/`load(data)` hooks and a per-unit
    // table (mission_element_data) in this form.
    struct LuaValue {
        // Userdata = stream type 9 (value userdata), GameObject = stream type 10 with the GameObject class id,
        // Unsupported = a value the stream cannot carry (function, thread, other handle): the table
        // writer drops such pairs instead of emitting the native nil-and-stop corruption.
        enum class Kind : uint8_t { Nil, Bool, Number, String, Table, Userdata, Unit, Unsupported };
        Kind kind = Kind::Nil;
        bool b = false;
        double n = 0.0;
        std::string s;
        // Table entries as parallel arrays (insertion order = wire order).
        std::vector<LuaValue> keys, vals;
        // Userdata: factory type id + payload bytes (size fixed per type).
        uint32_t typeId = 0;
        std::vector<uint8_t> payload;
        // GameObject handle (type 10): subtag 0 = key (record unit id), 1 = worldId, 2 = name + pos (+ ignored u32 `aux`).
        uint8_t unitSub = 0;
        uint64_t unitKey = 0;      // subtag 0: unit id key; subtag 2: unit name idstring
        uint32_t unitWorldId = 0;  // subtag 1: world/editor id
        uint32_t unitAux = 0;      // subtag 2: ignored u32 (unit+200)
        float unitPos[3] = {0, 0, 0};  // subtag 2

        static LuaValue nil() { return {}; }
        static LuaValue boolean(bool v) { LuaValue x; x.kind = Kind::Bool; x.b = v; return x; }
        static LuaValue number(double v) { LuaValue x; x.kind = Kind::Number; x.n = v; return x; }
        static LuaValue string(std::string v) { LuaValue x; x.kind = Kind::String; x.s = std::move(v); return x; }
        static LuaValue table() { LuaValue x; x.kind = Kind::Table; return x; }
        static LuaValue unsupported() { LuaValue x; x.kind = Kind::Unsupported; return x; }
        static LuaValue userdata(uint32_t typeId, std::vector<uint8_t> payload) {
            LuaValue x; x.kind = Kind::Userdata; x.typeId = typeId; x.payload = std::move(payload); return x;
        }
        static LuaValue unitByKey(uint64_t key) { LuaValue x; x.kind = Kind::Unit; x.unitSub = 0; x.unitKey = key; return x; }
        static LuaValue unitByWorldId(uint32_t id) { LuaValue x; x.kind = Kind::Unit; x.unitSub = 1; x.unitWorldId = id; return x; }
        static LuaValue unitByName(uint64_t name, float px, float py, float pz, uint32_t aux = 0) {
            LuaValue x; x.kind = Kind::Unit; x.unitSub = 2; x.unitKey = name; x.unitAux = aux;
            x.unitPos[0] = px; x.unitPos[1] = py; x.unitPos[2] = pz; return x;
        }
        void set(LuaValue k, LuaValue v) { keys.push_back(std::move(k)); vals.push_back(std::move(v)); }

        bool operator==(const LuaValue& o) const {
            if (kind != o.kind) return false;
            switch (kind) {
                case Kind::Nil: case Kind::Unsupported: return true;
                case Kind::Bool: return b == o.b;
                case Kind::Number: return n == o.n;
                case Kind::String: return s == o.s;
                case Kind::Table: return keys == o.keys && vals == o.vals;
                case Kind::Userdata: return typeId == o.typeId && payload == o.payload;
                case Kind::Unit:
                    return unitSub == o.unitSub && unitKey == o.unitKey && unitWorldId == o.unitWorldId &&
                           unitAux == o.unitAux && unitPos[0] == o.unitPos[0] && unitPos[1] == o.unitPos[1] &&
                           unitPos[2] == o.unitPos[2];
            }
            return false;
        }
    };

    // Shared string table of the blob (native per entry: NUL-terminated). Lua strings
    // inside the value stream are u16 indices into it (read context width 2).
    struct LuaStringTable {
        std::vector<std::string> strings;
        std::unordered_map<std::string, uint32_t> index;
        uint32_t intern(const std::string& v) {
            if (const auto it = index.find(v); it != index.end()) return it->second;
            const auto id = static_cast<uint32_t>(strings.size());
            strings.push_back(v);
            index.emplace(v, id);
            return id;
        }
    };

    // Native Lua value stream reader: [u8 type] + payload (all raw little-endian bytes).
    //   0 nil | 1 string (u16 index) | 2 float32 | 3 number 0 | 4 SIGNED i8 | 5 signed i16 | 6 bool(u8)
    //   7 table: [i32 count] then count x (key value, value value)
    //   9 value userdata: [u32 type id][fixed payload] (Vector3 12, Rotation 16, Polar 12, Color 16,
    //     Idstring 8, SlotMask 8); an unknown type id has no factory natively (crash) -> read fails
    //   10 handle userdata: [u32 class id]; only GameObject (0x1B630B6F) has a handler: [u8 subtag] 0 + u64 key
    //     | 1 + u32 world id | 2 + u32 (ignored) + u64 unit name + 12 B Vector3; any other class id
    //     -> nil with NO payload consumed | anything else = nil, no payload.
    inline constexpr int kLuaValueMaxDepth = 64;

    inline bool readLuaValue(BitReader& r, const std::vector<std::string>& strtab,
                             LuaValue& out, int depth = 0) {
        if (depth > kLuaValueMaxDepth) { r.fail(); return false; }
        const uint32_t type = r.readBits(8);
        if (r.overflow()) return false;
        switch (type) {
            case 0: out = LuaValue::nil(); return true;
            case 1: {
                const uint32_t idx = r.readBits(16);
                if (r.overflow() || idx >= strtab.size()) { r.fail(); return false; }
                out = LuaValue::string(strtab[idx]);
                return true;
            }
            case 2: {
                const float f = r.readFloat();
                if (r.overflow()) return false;
                out = LuaValue::number(f);
                return true;
            }
            case 3: out = LuaValue::number(0.0); return true;
            case 4: {
                const auto v = static_cast<int8_t>(r.readBits(8));   // movsx byte
                if (r.overflow()) return false;
                out = LuaValue::number(v);
                return true;
            }
            case 5: {
                const auto v = static_cast<int16_t>(r.readBits(16));
                if (r.overflow()) return false;
                out = LuaValue::number(v);
                return true;
            }
            case 6: {
                const uint32_t v = r.readBits(8);
                if (r.overflow()) return false;
                out = LuaValue::boolean(v != 0);
                return true;
            }
            case 7: {
                const auto count = static_cast<int32_t>(r.readBits(32));
                if (r.overflow()) return false;
                out = LuaValue::table();
                // each entry is at least 2 bytes (two type bytes); reject absurd counts up front
                if (count < 0 || static_cast<size_t>(count) > 1u << 24) { r.fail(); return false; }
                for (int32_t i = 0; i < count; ++i) {
                    LuaValue k, v;
                    if (!readLuaValue(r, strtab, k, depth + 1)) return false;
                    if (!readLuaValue(r, strtab, v, depth + 1)) return false;
                    out.keys.push_back(std::move(k));
                    out.vals.push_back(std::move(v));
                }
                return true;
            }
            case 9: {
                const uint32_t typeId = r.readBits(32);
                if (r.overflow()) return false;
                const int size = userdataPayloadSize(typeId);
                if (size < 0) { r.fail(); return false; }
                std::vector<uint8_t> payload(static_cast<size_t>(size));
                for (auto& byte : payload) byte = static_cast<uint8_t>(r.readBits(8));
                if (r.overflow()) return false;
                out = LuaValue::userdata(typeId, std::move(payload));
                return true;
            }
            case 10: {
                const uint32_t cls = r.readBits(32);
                if (r.overflow()) return false;
                if (cls != kHandleClassUnit) { out = LuaValue::nil(); return true; }   // unregistered handler
                const uint32_t sub = r.readBits(8);
                if (r.overflow()) return false;
                if (sub == 0) {
                    const uint64_t key = r.readUInt64();
                    if (r.overflow()) return false;
                    out = LuaValue::unitByKey(key);
                } else if (sub == 1) {
                    const uint32_t id = r.readBits(32);
                    if (r.overflow()) return false;
                    out = LuaValue::unitByWorldId(id);
                } else if (sub == 2) {
                    const uint32_t aux = r.readBits(32);
                    const uint64_t name = r.readUInt64();
                    const float x = r.readFloat(), y = r.readFloat(), z = r.readFloat();
                    if (r.overflow()) return false;
                    out = LuaValue::unitByName(name, x, y, z, aux);
                } else {
                    r.fail();   // unknown subtag: the stream cannot be advanced
                    return false;
                }
                return true;
            }
            default: out = LuaValue::nil(); return true;
        }
    }

    // Can the value be written into the stream (the table writer drops pairs that cannot)?
    inline bool isWritableLuaValue(const LuaValue& v) {
        switch (v.kind) {
            case LuaValue::Kind::Unsupported: return false;
            case LuaValue::Kind::Userdata:
                return userdataPayloadSize(v.typeId) == static_cast<int>(v.payload.size());
            default: return true;
        }
    }

    // Writer. Numbers: converted to float32 FIRST, then
    // f == 0 (also -0 and NaN, ucomiss) -> type 3; integral (fmodf(f,1) == 0) in [-128,127] -> 4 + i8;
    // in [-32768,32767] -> 5 + i16; everything else -> 2 + f32.
    // Deliberate divergence: the native table writer emits `count` first and then aborts at the first
    // unsupported value, leaving a corrupt table. Here pairs with an unsupported key or value are
    // dropped and the written count matches the pairs written (wire-valid for the native reader).
    inline void writeLuaValue(BitWriter& w, const LuaValue& v, LuaStringTable& st, int depth = 0) {
        if (depth > kLuaValueMaxDepth) throw std::length_error("lua value nesting too deep");
        switch (v.kind) {
            case LuaValue::Kind::Nil: case LuaValue::Kind::Unsupported: w.writeBits(0, 8); return;
            case LuaValue::Kind::Bool: w.writeBits(6, 8); w.writeBits(v.b ? 1u : 0u, 8); return;
            case LuaValue::Kind::String: {
                const uint32_t idx = st.intern(v.s);
                if (idx > 0xFFFF) throw std::length_error("lua string table exceeds u16 index");
                w.writeBits(1, 8); w.writeBits(idx, 16);
                return;
            }
            case LuaValue::Kind::Number: {
                const float f = static_cast<float>(v.n);
                if (f == 0.0f || std::isnan(f)) { w.writeBits(3, 8); return; }
                if (std::fmod(f, 1.0f) == 0.0f) {
                    if (f >= -128.0f && f <= 127.0f) {
                        w.writeBits(4, 8); w.writeBits(static_cast<uint8_t>(static_cast<int8_t>(f)), 8);
                        return;
                    }
                    if (f >= -32768.0f && f <= 32767.0f) {
                        w.writeBits(5, 8);
                        w.writeBits(static_cast<uint16_t>(static_cast<int16_t>(f)), 16);
                        return;
                    }
                }
                w.writeBits(2, 8); w.writeFloat(f);
                return;
            }
            case LuaValue::Kind::Userdata: {
                if (!isWritableLuaValue(v)) { w.writeBits(0, 8); return; }
                w.writeBits(9, 8); w.writeBits(v.typeId, 32);
                for (uint8_t b : v.payload) w.writeBits(b, 8);
                return;
            }
            case LuaValue::Kind::Unit: {
                w.writeBits(10, 8); w.writeBits(kHandleClassUnit, 32);
                w.writeBits(v.unitSub, 8);
                if (v.unitSub == 0) w.writeUInt64(v.unitKey);
                else if (v.unitSub == 1) w.writeBits(v.unitWorldId, 32);
                else {
                    w.writeBits(v.unitAux, 32);
                    w.writeUInt64(v.unitKey);
                    w.writeFloat(v.unitPos[0]); w.writeFloat(v.unitPos[1]); w.writeFloat(v.unitPos[2]);
                }
                return;
            }
            case LuaValue::Kind::Table: {
                w.writeBits(7, 8);
                uint32_t count = 0;
                for (size_t i = 0; i < v.keys.size(); ++i)
                    if (v.keys[i].kind != LuaValue::Kind::Nil && isWritableLuaValue(v.keys[i]) &&
                        isWritableLuaValue(v.vals[i])) ++count;
                w.writeBits(count, 32);
                for (size_t i = 0; i < v.keys.size(); ++i) {
                    if (v.keys[i].kind == LuaValue::Kind::Nil || !isWritableLuaValue(v.keys[i]) ||
                        !isWritableLuaValue(v.vals[i])) continue;
                    writeLuaValue(w, v.keys[i], st, depth + 1);
                    writeLuaValue(w, v.vals[i], st, depth + 1);
                }
                return;
            }
        }
    }

}
