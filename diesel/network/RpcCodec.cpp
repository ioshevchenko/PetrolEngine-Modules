#include "RpcCodec.hpp"
#include "Quantization.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace network::rpc {

    static int32_t toInt(const RpcValue& a) {
        switch (a.type()) {
            case RpcType::Int:    return a.asInt();
            case RpcType::Float:  return static_cast<int32_t>(a.asFloat());
            case RpcType::Bool:   return a.asBool() ? 1 : 0;
            case RpcType::UInt64: return static_cast<int32_t>(a.asUInt64());
            default:              return 0;
        }
    }
    static float toFloat(const RpcValue& a) {
        switch (a.type()) {
            case RpcType::Float: return a.asFloat();
            case RpcType::Int:   return static_cast<float>(a.asInt());
            default:             return 0.0f;
        }
    }

    // String length prefix width (byte-aligned). Confirmed from captured the reference client bytes: a plain
    // string uses a u8 length. longstring is not used by the join handshake (assume u16; verify).
    static int lenBits(ParamType t) { return t == ParamType::LongString ? 16 : 8; }

    // ---- heavy-type quantization, byte-exact with the reference client -------------------------------
    // Recovered from the reference client (the protocol notes 2026-06-10): param reader the reader,
    // tagged-union ref the reader, quaternion the reader, quantized vector3 the reader. The bit
    // widths live in SyncQuantization (dumped from the running game; not in network_settings).

    static uint32_t clampRaw(int64_t raw, int bits) {
        if (bits <= 0) return 0;
        if (raw < 0) raw = 0;
        const int64_t maxv = (bits >= 32) ? 0xFFFFFFFFLL : ((1LL << bits) - 1);
        if (raw > maxv) raw = maxv;
        return static_cast<uint32_t>(raw);
    }

    // Extract a unit wire id from an RPC arg. UnitRef carries it directly (-1 = nil); Int/UInt64
    // are accepted as raw ids; anything else encodes as nil (the unit_id_base sentinel).
    static int64_t unitIdFrom(const RpcValue& a, const SyncQuantization& q) {
        if (a.type() == RpcType::UnitRef) {
            const int32_t id = a.asUnitRef().id;
            return id >= 0 ? id : q.unit_id_base;
        }
        if (a.type() == RpcType::Int)    return a.asInt();
        if (a.type() == RpcType::UInt64) return static_cast<int64_t>(a.asUInt64());
        return q.unit_id_base; // nil
    }

    // Native tagged GameObject reference: tag0 network id, tag1 global slot/key, tag2 world index.
    static UnitRef readWireRef(BitReader& r, const SyncQuantization& q) {
        const int tag = q.type_tag_base + static_cast<int>(r.readBits(q.type_tag_bits));
        if (tag == 0) {
            const auto id = q.unit_id_base + static_cast<int32_t>(r.readBits(q.unit_id_bits));
            return {id, 0};
        }
        if (tag == 1) return {q.idstr64_base + static_cast<int32_t>(r.readBits(q.idstr64_bits)), 1};
        if (tag == 2) return {q.world_obj_base + static_cast<int32_t>(r.readBits(q.world_obj_bits)), 2};
        return {0, 3};
    }
    // Emit as a unit reference (tag 0). unitId is the engine unit id (< 0 / nil -> raw 0).
    static void writeWireRef(BitWriter& w, const SyncQuantization& q, int64_t unitId) {
        w.writeBits(clampRaw(static_cast<int64_t>(0) - q.type_tag_base, q.type_tag_bits), q.type_tag_bits);
        w.writeBits(clampRaw(unitId - q.unit_id_base, q.unit_id_bits), q.unit_id_bits);
    }
    static void writeWireRef(BitWriter& w, const SyncQuantization& q, const RpcValue& value) {
        if (value.type() != RpcType::UnitRef || value.asUnitRef().tag == 0) {
            writeWireRef(w, q, unitIdFrom(value, q));
            return;
        }
        const auto ref = value.asUnitRef();
        w.writeBits(clampRaw(ref.tag - q.type_tag_base, q.type_tag_bits), q.type_tag_bits);
        if (ref.tag == 1) w.writeBits(clampRaw(static_cast<int64_t>(ref.id) - q.idstr64_base, q.idstr64_bits), q.idstr64_bits);
        else if (ref.tag == 2) w.writeBits(clampRaw(static_cast<int64_t>(ref.id) - q.world_obj_base, q.world_obj_bits), q.world_obj_bits);
    }

    // the reader: quaternion compressed as [tag : tag_bits][3 × component : comp_bits]. The
    // component at index `tag` is the implicit largest one, reconstructed as sqrt(1 - Σ others²);
    // the other three are quantized like a float. Buffer slot order matches our (x,y,z,w).
    static float quantToFloat(uint32_t raw, int base, float min, float step) {
        return static_cast<float>((static_cast<double>(base) + raw) * step + min);
    }
    static uint32_t floatToQuant(float v, int base, float min, float max, float step, int bits) {
        return quantizeFloat32(v, min, max, step, base, bits);
    }

    // Rotation descriptor is per-param (`bits` default 26): tag bits then
    // three components in compBits each, range -0.72..0.72, step 1.44f/compMax.
    static core::math::Quaternion readRotation(BitReader& r, const ParamSpec& p) {
        const auto f = p.rotationFormat();
        const int largest = static_cast<int>(r.readBits(f.tagBits)) & 3;
        float c[4]; double sum = 0.0;
        for (int i = 0; i < 4; ++i) {
            if (i == largest) continue;
            c[i] = quantToFloat(r.readBits(f.compBits), 0, f.min, f.step);
            sum += static_cast<double>(c[i]) * c[i];
        }
        c[largest] = static_cast<float>(std::sqrt((std::max)(0.0, 1.0 - sum)));
        return core::math::Quaternion(c[0], c[1], c[2], c[3]);
    }
    static void writeRotation(BitWriter& w, const ParamSpec& p, const core::math::Quaternion& quat) {
        const auto f = p.rotationFormat();
        float c[4] = {quat.x, quat.y, quat.z, quat.w};
        for (float value : c) if (!std::isfinite(value)) throw std::invalid_argument("invalid quaternion");
        int largest = 0;
        for (int i = 1; i < 4; ++i) if (c[i] * c[i] > c[largest] * c[largest]) largest = i;
        if (c[largest] < 0.0f) for (float& v : c) v = -v; // q and -q are the same rotation
        w.writeBits(clampRaw(largest, f.tagBits), f.tagBits);
        for (int i = 0; i < 4; ++i)
            if (i != largest)
                w.writeBits((std::min)(floatToQuant(c[i], 0, f.min, f.max, f.step, f.compBits), f.compMax),
                            f.compBits);
    }

    static core::math::Vector3 readVector3(BitReader& r, const ParamSpec& p) {
        const auto f = p.vector3Format();
        if (!f.quantized) {
            r.alignToByte();
            const float x = r.readFloat(), y = r.readFloat(), z = r.readFloat();
            return {x, y, z};
        }
        // Native6D8200 converts the int to float, multiplies, then adds in float32.
        const float sx = static_cast<float>(r.readBits(f.bits)) * f.step;
        const float x = sx + f.min;
        const float sy = static_cast<float>(r.readBits(f.bits)) * f.step;
        const float y = sy + f.min;
        const float sz = static_cast<float>(r.readBits(f.bits)) * f.step;
        const float z = sz + f.min;
        return core::math::Vector3(x, y, z);
    }
    static void writeVector3(BitWriter& w, const ParamSpec& p, const core::math::Vector3& v) {
        const auto f = p.vector3Format();
        if (!f.quantized) {
            w.alignToByte();
            w.writeFloat(v.x); w.writeFloat(v.y); w.writeFloat(v.z);
            return;
        }
        for (float value : {v.x, v.y, v.z})
            w.writeBits((std::min)(quantizeFloat32(value, f.min, f.max, f.step, 0, f.bits), f.maxCode), f.bits);
    }

    static void encodeParam(BitWriter& w, const ParamSpec& p, const RpcValue& a, const SyncQuantization& q) {
        switch (p.type) {
            case ParamType::Int: {
                const auto f = p.intFormat();
                const int64_t v = (std::min)((std::max)(static_cast<int64_t>(toInt(a)), f.min), f.max);
                w.writeBits(static_cast<uint32_t>(v - f.min), f.bits);
                break;
            }
            case ParamType::Bool:
                w.writeBool(a.type() == RpcType::Bool ? a.asBool() : toInt(a) != 0);
                break;
            case ParamType::Float: {
                const float v = toFloat(a);
                const auto f = p.floatFormat();
                if (p.exact || p.bitmask || !f.quantized) {
                    w.alignToByte(); // native raw float writer byte-aligns first
                    w.writeFloat(v);
                } else {
                    w.writeBits((std::min)(quantizeFloat32(v, f.min, f.max, f.step, 0, f.bits), f.maxCode), f.bits);
                }
                break;
            }
            // string/longstring AND xuid/xnaddr all share the byte-array form: byte-align, then
            // a length prefix (u8; longstring u16), then raw bytes. xuid/xnaddr arrive as strings
            // from Lua ("" on Steam, which encodes as a single 0x00 length byte) — confirmed from
            // captured request_join_steam bytes. (We previously wrote xuid as a raw u64, which
            // shifted every following parameter on the wire.)
            case ParamType::String:
            case ParamType::LongString:
            case ParamType::Xuid:
            case ParamType::Xnaddr: {
                const std::string s = a.type() == RpcType::String ? a.asString() : std::string();
                const size_t maxLength = p.type == ParamType::LongString ? 65535 : 255;
                if (s.size() > maxLength) throw std::length_error("RPC string exceeds wire length");
                w.alignToByte(); // the engine byte-aligns before byte-array data
                w.writeBits(static_cast<uint32_t>(s.size()), lenBits(p.type));
                for (unsigned char c : s) w.writeBits(c, 8);
                break;
            }
            // Vector3 uses its per-param descriptor. Rotation and reference domains retain
            // recovered defaults; unrecovered custom descriptors/catalogs need separate work.
            case ParamType::Vector3:
                writeVector3(w, p, a.type() == RpcType::Vec3 ? a.asVec3() : core::math::Vector3());
                break;
            case ParamType::Rotation:
                writeRotation(w, p, a.type() == RpcType::Quat ? a.asQuat()
                                                              : core::math::Quaternion(0, 0, 0, 1));
                break;
            case ParamType::Unit:
            case ParamType::Object3d:
                writeWireRef(w, q, a);
                break;
            case ParamType::Body:
                writeWireRef(w, q, a);
                w.writeBits(clampRaw(static_cast<int64_t>(a.type() == RpcType::UnitRef ?
                    (a.asUnitRef().body ? a.asUnitRef().bodyIndex : (a.asUnitRef().id < 0 ? -1 : 0)) : -1) - q.unit_extra_base, q.unit_extra_bits),
                            q.unit_extra_bits);
                break;
            case ParamType::Idstring64: {
                const int64_t v = a.type() == RpcType::Int    ? a.asInt()
                                : a.type() == RpcType::UInt64  ? static_cast<int64_t>(a.asUInt64())
                                : q.idstr64_param_base;
                w.writeBits(clampRaw(v - q.idstr64_param_base, q.idstr64_param_bits),
                            q.idstr64_param_bits);
                break;
            }
        }
    }

    static RpcValue decodeParam(BitReader& r, const ParamSpec& p, const SyncQuantization& q) {
        switch (p.type) {
            case ParamType::Int: {
                const auto f = p.intFormat();
                return RpcValue(static_cast<int32_t>(f.min + static_cast<int64_t>(r.readBits(f.bits))));
            }
            case ParamType::Bool:
                return RpcValue(r.readBool());
            case ParamType::Float: {
                const auto f = p.floatFormat();
                if (p.exact || p.bitmask || !f.quantized) {
                    r.alignToByte();
                    return RpcValue(r.readFloat());
                }
                // Same float32 multiply-then-add as the Vector3 scalar reader (6D8200).
                const float scaled = static_cast<float>(r.readBits(f.bits)) * f.step;
                return RpcValue(scaled + f.min);
            }
            case ParamType::String:
            case ParamType::LongString:
            case ParamType::Xuid:
            case ParamType::Xnaddr: {
                r.alignToByte();
                const uint32_t len = r.readBits(lenBits(p.type));
                std::string s; s.reserve(len);
                for (uint32_t i = 0; i < len && !r.overflow(); ++i) s.push_back(static_cast<char>(r.readBits(8)));
                return RpcValue(std::move(s));
            }
            case ParamType::Vector3:   return RpcValue(readVector3(r, p));
            case ParamType::Rotation:  return RpcValue(readRotation(r, p));
            case ParamType::Unit:
            case ParamType::Object3d: {
                return RpcValue(readWireRef(r, q));
            }
            case ParamType::Body: {
                auto ref = readWireRef(r, q);
                ref.body = true;
                ref.bodyIndex = q.unit_extra_base + static_cast<int32_t>(r.readBits(q.unit_extra_bits));
                return RpcValue(ref);
            }
            case ParamType::Idstring64:
                return RpcValue(static_cast<int32_t>(
                    q.idstr64_param_base + static_cast<int64_t>(r.readBits(q.idstr64_param_bits))));
        }
        return RpcValue();
    }

    void encodeMessage(BitWriter& w, const RpcMessageDef& def, const RpcArgs& args) {
        const SyncQuantization& q = RpcRegistry::instance().sync;
        w.writeBits(def.id, 16);
        for (size_t i = 0; i < def.params.size(); ++i)
            encodeParam(w, def.params[i], i < args.size() ? args[i] : RpcValue(), q);
    }

    bool decodeMessage(BitReader& r, const RpcRegistry& reg, uint16_t& outId, RpcArgs& outArgs) {
        const SyncQuantization& q = reg.sync;
        outId = static_cast<uint16_t>(r.readBits(16));
        if (r.overflow()) return false;
        const RpcMessageDef* def = reg.byId(outId);
        if (!def) { r.fail(); return false; }
        outArgs.clear();
        outArgs.reserve(def->params.size());
        for (const auto& p : def->params) {
            outArgs.push_back(decodeParam(r, p, q));
            if (r.overflow()) return false;
        }
        return true;
    }

}
