#include "ScriptDataWriter.hpp"
#include <cstring>
#include <stdexcept>
#include <unordered_map>

namespace core::package {

    namespace {
        enum ItemType : uint8_t { T_NIL=0, T_FALSE=1, T_TRUE=2, T_FLOAT=3,
                                  T_STRING=4, T_VECTOR=5, T_QUAT=6, T_IDSTRING=7, T_TABLE=8 };

        struct QuatKey { float x,y,z,w; bool operator==(const QuatKey&o)const{
            return x==o.x&&y==o.y&&z==o.z&&w==o.w; } };
        struct QuatHash { size_t operator()(const QuatKey&k)const{
            size_t h=0; for(float f:{k.x,k.y,k.z,k.w}){ uint32_t b; std::memcpy(&b,&f,4);
            h=h*1000003u ^ b; } return h; } };
        struct VecKey { float x,y,z; bool operator==(const VecKey&o)const{
            return x==o.x&&y==o.y&&z==o.z; } };
        struct VecHash { size_t operator()(const VecKey&k)const{
            size_t h=0; for(float f:{k.x,k.y,k.z}){ uint32_t b; std::memcpy(&b,&f,4);
            h=h*1000003u ^ b; } return h; } };

        struct TableOut { int32_t metaIdx; std::vector<std::pair<uint32_t,uint32_t>> pairs; };

        struct Pools {
            std::vector<float> floats;   std::unordered_map<uint32_t,uint32_t> floatIdx; // f32 bits -> idx
            std::vector<std::string> strings; std::unordered_map<std::string,uint32_t> strIdx;
            std::vector<VecKey> vecs; std::unordered_map<VecKey,uint32_t,VecHash> vecIdx;
            std::vector<QuatKey> quats; std::unordered_map<QuatKey,uint32_t,QuatHash> quatIdx;
            std::vector<uint64_t> ids; std::unordered_map<uint64_t,uint32_t> idIdx;
            std::vector<TableOut> tables; // index == table item index, filled at first visit
        };

        uint32_t item(uint8_t type, uint32_t index) { return (uint32_t(type) << 24) | (index & 0xFFFFFF); }

        uint32_t internFloat(Pools& p, float f) {
            uint32_t bits; std::memcpy(&bits, &f, 4);
            auto it = p.floatIdx.find(bits); if (it != p.floatIdx.end()) return it->second;
            uint32_t i = uint32_t(p.floats.size()); p.floats.push_back(f); p.floatIdx[bits]=i; return i;
        }
        uint32_t internString(Pools& p, const std::string& s) {
            auto it = p.strIdx.find(s); if (it != p.strIdx.end()) return it->second;
            uint32_t i = uint32_t(p.strings.size()); p.strings.push_back(s); p.strIdx[s]=i; return i;
        }

        // Returns the item ref for `node`, interning as needed.
        uint32_t internItem(Pools& p, const ScriptDataValue& node);

        // Convert a table key string to an item ref (inverse of the parser's key stringify).
        uint32_t keyItem(Pools& p, const std::string& key) {
            if (scriptDataKeyIsNumeric(key)) {
                long n = std::strtol(key.c_str(), nullptr, 10);
                return item(T_FLOAT, internFloat(p, float(n)));
            }
            return item(T_STRING, internString(p, key));
        }

        uint32_t internItem(Pools& p, const ScriptDataValue& node) {
            const auto& v = node.v;
            if (std::holds_alternative<std::nullptr_t>(v)) return item(T_NIL, 0);
            if (std::holds_alternative<bool>(v))  return item(std::get<bool>(v) ? T_TRUE : T_FALSE, 0);
            if (std::holds_alternative<float>(v))  return item(T_FLOAT, internFloat(p, std::get<float>(v)));
            if (std::holds_alternative<std::string>(v)) return item(T_STRING, internString(p, std::get<std::string>(v)));
            if (std::holds_alternative<uint64_t>(v)) {
                uint64_t h = std::get<uint64_t>(v);
                auto it = p.idIdx.find(h); uint32_t i;
                if (it != p.idIdx.end()) i = it->second;
                else { i = uint32_t(p.ids.size()); p.ids.push_back(h); p.idIdx[h]=i; }
                return item(T_IDSTRING, i);
            }
            if (std::holds_alternative<SDVector>(v)) {
                auto sv = std::get<SDVector>(v); VecKey k{sv.x,sv.y,sv.z};
                auto it = p.vecIdx.find(k); uint32_t i;
                if (it != p.vecIdx.end()) i = it->second;
                else { i = uint32_t(p.vecs.size()); p.vecs.push_back(k); p.vecIdx[k]=i; }
                return item(T_VECTOR, i);
            }
            if (std::holds_alternative<SDQuaternion>(v)) {
                auto q = std::get<SDQuaternion>(v); QuatKey k{q.x,q.y,q.z,q.w};
                auto it = p.quatIdx.find(k); uint32_t i;
                if (it != p.quatIdx.end()) i = it->second;
                else { i = uint32_t(p.quats.size()); p.quats.push_back(k); p.quatIdx[k]=i; }
                return item(T_QUAT, i);
            }
            // table
            const auto& t = std::get<SDTable>(v);
            uint32_t tableIndex = uint32_t(p.tables.size());
            p.tables.push_back(TableOut{}); // reserve slot before recursing (stable index)
            TableOut out;
            out.metaIdx = t.meta.empty() ? -1 : int32_t(internString(p, t.meta));
            out.pairs.reserve(t.entries.size());
            for (const auto& e : t.entries) {
                uint32_t k = keyItem(p, e.first);
                uint32_t val = e.second ? internItem(p, *e.second) : item(T_NIL, 0);
                out.pairs.emplace_back(k, val);
            }
            p.tables[tableIndex] = std::move(out);
            return item(T_TABLE, tableIndex);
        }

        void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
            b[at]=uint8_t(v); b[at+1]=uint8_t(v>>8); b[at+2]=uint8_t(v>>16); b[at+3]=uint8_t(v>>24);
        }
        void put64(std::vector<uint8_t>& b, size_t at, uint64_t v) {
            for (int i = 0; i < 8; ++i) b[at+i] = uint8_t(v >> (8*i));
        }
        void putf(std::vector<uint8_t>& b, size_t at, float f) { uint32_t x; std::memcpy(&x,&f,4); put32(b,at,x); }

        // Emits the 2.x (32-bit) blob.
        std::vector<uint8_t> serialize32(const Pools& p, uint32_t rootRef) {
            // Compute section sizes and offsets. Data starts at 104 (96 header + 4 pad + 4 root).
            const size_t headerEnd = 104;
            size_t off = headerEnd;
            const size_t floatsOff = off;                       off += p.floats.size() * 4;
            const size_t strEntriesOff = off;                   off += p.strings.size() * 8;
            std::vector<uint32_t> strCharOffsets(p.strings.size());
            for (size_t i = 0; i < p.strings.size(); ++i) { strCharOffsets[i] = uint32_t(off); off += p.strings[i].size() + 1; }
            const size_t vecsOff = off;                         off += p.vecs.size() * 12;
            const size_t quatsOff = off;                        off += p.quats.size() * 16;
            const size_t idsOff = off;                          off += p.ids.size() * 8;
            const size_t tablesOff = off;                       off += p.tables.size() * 20;
            std::vector<uint32_t> tableItemsOffset(p.tables.size());
            for (size_t i = 0; i < p.tables.size(); ++i) { tableItemsOffset[i] = uint32_t(off); off += p.tables[i].pairs.size() * 8; }

            std::vector<uint8_t> b(off, 0);

            // Header: 6 descriptors {0, count, count, offset}
            auto desc = [&](int i, uint32_t count, uint32_t offset) {
                size_t d = size_t(i) * 16;
                put32(b, d + 0, 0); put32(b, d + 4, count); put32(b, d + 8, count); put32(b, d + 12, offset);
            };
            desc(0, uint32_t(p.floats.size()),  uint32_t(floatsOff));
            desc(1, uint32_t(p.strings.size()), uint32_t(strEntriesOff));
            desc(2, uint32_t(p.vecs.size()),    uint32_t(vecsOff));
            desc(3, uint32_t(p.quats.size()),   uint32_t(quatsOff));
            desc(4, uint32_t(p.ids.size()),     uint32_t(idsOff));
            desc(5, uint32_t(p.tables.size()),  uint32_t(tablesOff));
            put32(b, 100, rootRef);

            for (size_t i = 0; i < p.floats.size(); ++i) putf(b, floatsOff + i*4, p.floats[i]);
            for (size_t i = 0; i < p.strings.size(); ++i) {
                put32(b, strEntriesOff + i*8 + 0, uint32_t(p.strings[i].size()));
                put32(b, strEntriesOff + i*8 + 4, strCharOffsets[i]);
                std::memcpy(b.data() + strCharOffsets[i], p.strings[i].data(), p.strings[i].size());
                b[strCharOffsets[i] + p.strings[i].size()] = 0;
            }
            for (size_t i = 0; i < p.vecs.size(); ++i) {
                putf(b, vecsOff + i*12 + 0, p.vecs[i].x); putf(b, vecsOff + i*12 + 4, p.vecs[i].y); putf(b, vecsOff + i*12 + 8, p.vecs[i].z);
            }
            for (size_t i = 0; i < p.quats.size(); ++i) {
                putf(b, quatsOff + i*16 + 0, p.quats[i].x); putf(b, quatsOff + i*16 + 4, p.quats[i].y);
                putf(b, quatsOff + i*16 + 8, p.quats[i].z); putf(b, quatsOff + i*16 + 12, p.quats[i].w);
            }
            for (size_t i = 0; i < p.ids.size(); ++i) {
                put32(b, idsOff + i*8 + 0, uint32_t(p.ids[i])); put32(b, idsOff + i*8 + 4, uint32_t(p.ids[i] >> 32));
            }
            for (size_t i = 0; i < p.tables.size(); ++i) {
                size_t d = tablesOff + i*20;
                put32(b, d + 0, uint32_t(p.tables[i].metaIdx));   // i32 sentinel -1 == 0xFFFFFFFF
                put32(b, d + 4, uint32_t(p.tables[i].pairs.size()));
                put32(b, d + 8, 0);
                put32(b, d + 12, tableItemsOffset[i]);
                put32(b, d + 16, 0);
                for (size_t j = 0; j < p.tables[i].pairs.size(); ++j) {
                    put32(b, tableItemsOffset[i] + j*8 + 0, p.tables[i].pairs[j].first);
                    put32(b, tableItemsOffset[i] + j*8 + 4, p.tables[i].pairs[j].second);
                }
            }
            return b;
        }

        // Emits the 3.0 (64-bit) blob. Layout per the engine notes and ScriptDataParser.cpp's
        // SDLayout/looksLike64: 6 x 32-byte section descriptors {?, count u64@8, capacity u64@16,
        // offset u64@24} -> 192-byte header, root item ref u32 @ offset 200. Item ref and table
        // entry pair (8 bytes) are unchanged. String entry widens to 16 bytes (char-data offset u32
        // @ +8); idstring entry stays 8 bytes (u64 hash, does not widen). Table descriptor widens to
        // 40 bytes {meta_idx i32@0, ?@4, count u64@8, capacity u64@16, items_offset u64@24, trailing u64@32}.
        std::vector<uint8_t> serialize64(const Pools& p, uint32_t rootRef) {
            const size_t headerEnd = 208; // 192-byte header + 8-byte root slot (rounded), root ref @200
            size_t off = headerEnd;
            const size_t floatsOff = off;                       off += p.floats.size() * 4;
            const size_t strEntriesOff = off;                   off += p.strings.size() * 16;
            std::vector<uint32_t> strCharOffsets(p.strings.size());
            for (size_t i = 0; i < p.strings.size(); ++i) { strCharOffsets[i] = uint32_t(off); off += p.strings[i].size() + 1; }
            const size_t vecsOff = off;                         off += p.vecs.size() * 12;
            const size_t quatsOff = off;                        off += p.quats.size() * 16;
            const size_t idsOff = off;                          off += p.ids.size() * 8;
            const size_t tablesOff = off;                       off += p.tables.size() * 40;
            std::vector<uint32_t> tableItemsOffset(p.tables.size());
            for (size_t i = 0; i < p.tables.size(); ++i) { tableItemsOffset[i] = uint32_t(off); off += p.tables[i].pairs.size() * 8; }

            std::vector<uint8_t> b(off, 0);

            // Header: 6 descriptors x 32 bytes {?, count u64@8, capacity u64@16, offset u64@24}.
            auto desc = [&](int i, uint64_t count, uint64_t offset) {
                size_t d = size_t(i) * 32;
                put64(b, d + 8,  count);
                put64(b, d + 16, count);
                put64(b, d + 24, offset);
            };
            desc(0, p.floats.size(),  floatsOff);
            desc(1, p.strings.size(), strEntriesOff);
            desc(2, p.vecs.size(),    vecsOff);
            desc(3, p.quats.size(),   quatsOff);
            desc(4, p.ids.size(),     idsOff);
            desc(5, p.tables.size(),  tablesOff);
            put32(b, 200, rootRef);

            for (size_t i = 0; i < p.floats.size(); ++i) putf(b, floatsOff + i*4, p.floats[i]);
            for (size_t i = 0; i < p.strings.size(); ++i) {
                put32(b, strEntriesOff + i*16 + 0, uint32_t(p.strings[i].size()));
                put32(b, strEntriesOff + i*16 + 8, strCharOffsets[i]);
                std::memcpy(b.data() + strCharOffsets[i], p.strings[i].data(), p.strings[i].size());
                b[strCharOffsets[i] + p.strings[i].size()] = 0;
            }
            for (size_t i = 0; i < p.vecs.size(); ++i) {
                putf(b, vecsOff + i*12 + 0, p.vecs[i].x); putf(b, vecsOff + i*12 + 4, p.vecs[i].y); putf(b, vecsOff + i*12 + 8, p.vecs[i].z);
            }
            for (size_t i = 0; i < p.quats.size(); ++i) {
                putf(b, quatsOff + i*16 + 0, p.quats[i].x); putf(b, quatsOff + i*16 + 4, p.quats[i].y);
                putf(b, quatsOff + i*16 + 8, p.quats[i].z); putf(b, quatsOff + i*16 + 12, p.quats[i].w);
            }
            for (size_t i = 0; i < p.ids.size(); ++i) {
                put64(b, idsOff + i*8, p.ids[i]);
            }
            for (size_t i = 0; i < p.tables.size(); ++i) {
                size_t d = tablesOff + i*40;
                put32(b, d + 0, uint32_t(p.tables[i].metaIdx));   // i32 sentinel -1 == 0xFFFFFFFF
                put64(b, d + 8,  uint64_t(p.tables[i].pairs.size()));
                put64(b, d + 16, uint64_t(p.tables[i].pairs.size()));
                put64(b, d + 24, uint64_t(tableItemsOffset[i]));
                put64(b, d + 32, 0);
                for (size_t j = 0; j < p.tables[i].pairs.size(); ++j) {
                    put32(b, tableItemsOffset[i] + j*8 + 0, p.tables[i].pairs[j].first);
                    put32(b, tableItemsOffset[i] + j*8 + 4, p.tables[i].pairs[j].second);
                }
            }
            return b;
        }
    } // namespace

    bool scriptDataKeyIsNumeric(const std::string& key) {
        if (key.empty()) return false;
        for (char c : key) if (c < '0' || c > '9') return false;
        long n = std::strtol(key.c_str(), nullptr, 10);
        return n >= 1;
    }

    std::vector<uint8_t> serializeScriptData(const ScriptDataValue& root, ScriptDataWidth width) {
        Pools p;
        uint32_t rootRef = internItem(p, root);
        return (width == ScriptDataWidth::Bits64) ? serialize64(p, rootRef) : serialize32(p, rootRef);
    }

    size_t scriptDataByteSize(std::span<const uint8_t> data) {
        auto u32 = [&](size_t at) -> uint32_t {
            return data[at] | (data[at+1]<<8) | (data[at+2]<<16) | (uint32_t(data[at+3])<<24);
        };
        auto u64 = [&](size_t at) -> uint64_t {
            uint64_t lo = u32(at), hi = u32(at + 4);
            return lo | (hi << 32);
        };

        // Mirror parseScriptData's looksLike64 discriminator: 3.0 root item ref lives at offset
        // 200 and all six 64-bit section offsets must fit in the buffer.
        bool wide = false;
        if (data.size() >= 208) {
            uint8_t rootType = static_cast<uint8_t>(u32(200) >> 24);
            if (rootType >= 1 && rootType <= 8) {
                wide = true;
                for (int i = 0; i < 6; ++i) {
                    uint64_t off = u64(size_t(i) * 32 + 24);
                    if (off != 0 && off > data.size()) { wide = false; break; }
                }
            }
        }

        if (wide) {
            auto count  = [&](int i){ return u64(size_t(i)*32 + 8); };
            auto offset = [&](int i){ return u64(size_t(i)*32 + 24); };
            size_t end = 208;
            auto bump = [&](size_t e){ if (e > end) end = e; };

            bump(size_t(offset(0)) + size_t(count(0)) * 4);            // floats
            // strings (16-byte entry, char offset u32 @ +8)
            { uint64_t n = count(1); size_t base = size_t(offset(1)); bump(base + size_t(n)*16);
              for (uint64_t i = 0; i < n; ++i) {
                  size_t e = base + size_t(i)*16; if (e + 16 > data.size()) break;
                  uint32_t co = u32(e + 8); size_t j = co;
                  while (j < data.size() && data[j] != 0) ++j;
                  bump(j + 1);
              } }
            bump(size_t(offset(2)) + size_t(count(2)) * 12);           // vectors
            bump(size_t(offset(3)) + size_t(count(3)) * 16);           // quaternions
            bump(size_t(offset(4)) + size_t(count(4)) * 8);            // idstrings (8B, unwidened)
            // tables (40-byte descriptor)
            { uint64_t n = count(5); size_t base = size_t(offset(5)); bump(base + size_t(n)*40);
              for (uint64_t i = 0; i < n; ++i) {
                  size_t d = base + size_t(i)*40; if (d + 40 > data.size()) break;
                  uint64_t pc = u64(d + 8), io = u64(d + 24);
                  bump(size_t(io) + size_t(pc)*8);
              } }
            return end > data.size() ? data.size() : end;
        }

        if (data.size() < 104) return 0;
        auto count  = [&](int i){ return u32(size_t(i)*16 + 4); };
        auto offset = [&](int i){ return u32(size_t(i)*16 + 12); };
        size_t end = 104;
        auto bump = [&](size_t e){ if (e > end) end = e; };

        bump(offset(0) + size_t(count(0)) * 4);           // floats
        // strings
        { uint32_t n = count(1), base = offset(1); bump(base + size_t(n)*8);
          for (uint32_t i = 0; i < n; ++i) {
              size_t e = base + size_t(i)*8; if (e + 8 > data.size()) break;
              uint32_t co = u32(e + 4); size_t j = co;
              while (j < data.size() && data[j] != 0) ++j;
              bump(j + 1);
          } }
        bump(offset(2) + size_t(count(2)) * 12);          // vectors
        bump(offset(3) + size_t(count(3)) * 16);          // quaternions
        bump(offset(4) + size_t(count(4)) * 8);           // idstrings
        // tables
        { uint32_t n = count(5), base = offset(5); bump(base + size_t(n)*20);
          for (uint32_t i = 0; i < n; ++i) {
              size_t d = base + size_t(i)*20; if (d + 20 > data.size()) break;
              uint32_t pc = u32(d + 4), io = u32(d + 12);
              bump(io + size_t(pc)*8);
          } }
        return end > data.size() ? data.size() : end;
    }

}
