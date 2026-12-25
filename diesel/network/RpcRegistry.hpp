#pragma once
#include "RpcValue.hpp"
#include "network/IP2PTransport.hpp"
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace network::rpc {

    // Parameter wire type, mirroring network.network_settings `type="..."`.
    enum class ParamType : uint8_t {
        Int, Float, Bool, String, LongString, Vector3, Rotation, Unit, Body, Object3d, Xuid, Xnaddr,
        Idstring64,
    };

    // One message parameter's wire spec (from the settings file). Quantization:
    // - int: min/max -> value sent as (v-min) in ceil(log2(max-min+1)) bits.
    // - float: exact -> raw 32-bit (bitmask -> reinterpret int bits); else min/max/step quantized.
    // - vector3: per-param min/max/step, raw if exact/step0/levels>=2e9.
    // - rotation: explicit `bits`.
    struct Vector3ParamFormat {
        float min, max, step;
        uint32_t maxCode;
        int bits;
        bool quantized;
    };
    struct IntParamFormat { int64_t min, max; int bits; };
    struct RotationParamFormat {
        int tagBits;       // 2 (desc+8)
        int compBits;      // bit_width(compMax)
        uint32_t compMax;  // (1 << ((bits-2)/3)) - 1
        float min, max, step;
    };
    struct ParamSpec {
        ParamType type = ParamType::Int;
        double min = 0.0, max = 0.0, step = 0.0;
        int    bits = 0;
        bool   hasMin = false, hasMax = false, hasStep = false;
        bool   exact = false;
        bool   bitmask = false;

        // Integer format defaults: min/max default -2^25/+2^25, width = bit_width(max-min); the
        // `bits` attribute is ignored. The same rule is applied to every build for now.
        IntParamFormat intFormat() const {
            IntParamFormat f{hasMin ? static_cast<int64_t>(min) : -(int64_t(1) << 25),
                             hasMax ? static_cast<int64_t>(max) : (int64_t(1) << 25), 0};
            if (f.min > f.max) throw std::invalid_argument("invalid int descriptor");
            f.bits = static_cast<int>(std::bit_width(static_cast<uint64_t>(f.max - f.min)));
            return f;
        }

        // Native rotation builder (bits, default 26): tag 2 bits, components
        // -0.72..0.72 with max code (1 << ((bits-2)/3)) - 1, step 1.44f / maxCode.
        RotationParamFormat rotationFormat() const {
            const int total = bits > 0 ? bits : 26;
            const int k = (total - 2) / 3;
            if (total < 5 || k > 31) throw std::invalid_argument("invalid rotation bits");
            RotationParamFormat f{2, k, (1u << k) - 1u, -0.72f, 0.72f, 0.f};
            f.step = 1.44f / static_cast<float>(f.compMax);
            return f;
        }

        // Scalar float shares the Vector3 scalar descriptor (x64): defaults
        // -100000/+100000/0.01, raw when exact/step 0/levels >= 2e9.
        Vector3ParamFormat floatFormat() const { return vector3Format(); }

        Vector3ParamFormat vector3Format() const {
            // Native 6A9C60 defaults and branch predicate; 65B540 builds the scalar range.
            Vector3ParamFormat f{hasMin ? static_cast<float>(min) : -100000.f,
                hasMax ? static_cast<float>(max) : 100000.f,
                hasStep ? static_cast<float>(step) : .01f, 0, 0, false};
            if (!std::isfinite(f.min) || !std::isfinite(f.max) || !std::isfinite(f.step) ||
                f.min > f.max || f.step < 0)
                throw std::invalid_argument("invalid Vector3 descriptor");
            if (exact || f.step == 0) return f;
            const float span = f.max - f.min;
            const float levels = span / f.step;
            if (!(levels < 2000000000.f)) return f;
            f.quantized = true;
            f.maxCode = static_cast<uint32_t>(levels + .5f);
            f.bits = static_cast<int>(std::bit_width(f.maxCode));
            return f;
        }
    };

    struct RpcMessageDef {
        uint16_t    id;
        std::string name;
        Channel     channel = Channel::Ordered;
        std::string receiver;
        uint8_t     direction = 0;
        std::vector<ParamSpec> params;
    };

    // Global quantization parameters for the network wire protocol (sub-packet types 0x07..0x1C).
    // These are the engine's globals (a global..a global) set at runtime from
    // the toplevel of network_settings. They control bit widths used by the bit-packed
    // sub-packets (Body, GameObject, UnitPosition, ClientTable, ServerTable, ClientUnspawnUnit).
    //
    // If the settings file does not provide them, the defaults below match the .data section
    // of the reference client (reasonable for basic interop; the the engine
    // overwrites them at init from settings/network.network_settings).
    // Defaults below are the LIVE values dumped from the current the reference client Steam build
    // (the protocol notes + the protocol notes). They are NOT present
    // in network_settings (no quantization section there); the engine fills these globals
    // at network init, so we hardcode the dumped values for byte-exact vanilla interop.
    struct SyncQuantization {
        int   unit_id_base = -1;         // a global (min unit id)
        int   unit_id_bits = 12;         // a global (bits for unit id)
        int   unit_id_max  = 4094;       // a global (clamp; 0xFFE in binary)

        // Historical idstr64 names: tag1 actually addresses global GameObject slots (6BAE80/6D8080).
        int   idstr64_base = -1;
        int   idstr64_bits = 21;         // a global
        int   idstr64_max  = 1048576;    // a global

        // the reader (tagged-union ref) extra payload for `body` param (enum 9): +readBits(unit_extra_bits)
        int   unit_extra_base = -1;      // a global
        int   unit_extra_bits = 10;      // a global

        // standalone idstring64 param (enum 11): idstr64_param_base + readBits(idstr64_param_bits)
        int   idstr64_param_base = -1;   // a global
        int   idstr64_param_bits = 10;   // a global

        // Legacy observed Vector3 defaults. RPC codec now resolves ParamSpec.vector3Format()
        // independently; these global fields do not choose a per-message vector wire format.
        // each component = (vec3_base + readBits(vec3_bits)) * vec3_scale + vec3_min
        int   vec3_base  = 0;            // desc+0x4C
        int   vec3_bits  = 25;           // desc+0x54
        float vec3_min   = -100000.0f;   // desc+0x58
        float vec3_max   = 100000.0f;
        float vec3_scale = 0.01f;        // desc+0x60

        int   body_cnt_base = 1;         // a global
        int   body_cnt_bits = 6;         // a global
        int   body_cnt_max  = 64;        // a global

        // Body packet (0x09, the reader) inner blocks (live values, dumped 2026-06-11). Per unit:
        // subcount bodies, each = [body_idx(unit_extra)][3× pos_float][quaternion][3× velA][3× velB].
        int   body_subcnt_base = 1;      // a global
        int   body_subcnt_bits = 4;      // a global
        int   body_velA_base = 0;        // a global (velocity)
        int   body_velA_bits = 11;       // a global
        float body_velA_min  = -10000.f; // a global
        float body_velA_step = 10.f;     // a global
        int   body_velB_base = 0;        // a global (angular velocity)
        int   body_velB_bits = 10;       // a global
        float body_velB_min  = -40.f;    // a global
        float body_velB_step = 0.1f;     // a global

        int   unit_cnt_base = 1;         // a global
        int   unit_cnt_bits = 8;         // a global
        int   unit_cnt_max  = 256;       // a global

        int   pos_cnt_base  = 1;         // a global
        int   pos_cnt_bits  = 9;         // a global
        int   pos_cnt_max   = 512;       // a global

        int   world_obj_base = 0;        // a global (the reader tag2)
        int   world_obj_bits = 31;       // a global

        int   type_tag_base = 0;         // a global (the reader tag)
        int   type_tag_bits = 2;         // a global

        float pos_float_base = 0.0f;     // a global (subpacket float, NOT param vector3)
        int   pos_float_bits = 18;       // a global
        float pos_float_min  = -100000.0f;// a global
        float pos_float_max  = 100000.0f;
        float pos_float_step = 1.0f;     // a global

        // rotation param/subpacket (enum 5, the reader) — dumped per-descriptor defaults.
        int   rot_tag_bits  = 2;
        int   rot_comp_bits = 8;
        float rot_comp_min  = -0.72f;
        float rot_comp_max  = 0.72f;
        float rot_comp_step = 0.00564706f;

        // GameObject-reference widths per Diesel version. 2.x (x86): tag0 network id 12 b (-1..4094),
        // tag1 slot 21 b (-1..1048576). 3.0 (x64 reader, ranges):
        // tag0 13 b (-1..8190), tag1 26 b (-1..0x2000000), tag2 31 b (0..2e9) — tag2 is a
        // per-sender client id, not a world index.
        void applyWireProfile(bool is3x) {
            unit_id_base = -1;  unit_id_bits = is3x ? 13 : 12;  unit_id_max = is3x ? 8190 : 4094;
            idstr64_base = -1;  idstr64_bits = is3x ? 26 : 21;  idstr64_max = is3x ? 33554432 : 1048576;
            world_obj_base = 0; world_obj_bits = 31;
        }

        float decodePositionFloat(uint64_t raw) const {
            return (pos_float_base + static_cast<float>(raw)) * pos_float_step + pos_float_min;
        }
    };

    // Byte-exact message catalog, loaded at runtime from settings/network.network_settings
    // (the same source the reference client uses). Message id is the index = the reference client's wire id.
    class RpcRegistry {
        std::vector<RpcMessageDef> m_defs;
        std::unordered_map<std::string, uint16_t> m_byName;

    public:
        static RpcRegistry& instance();

        void clear() { m_defs.clear(); m_byName.clear(); }
        [[nodiscard]] bool loaded() const { return !m_defs.empty(); }

        uint16_t add(RpcMessageDef def) {
            const auto id = static_cast<uint16_t>(m_defs.size());
            def.id = id;
            m_byName[def.name] = id;
            m_defs.push_back(std::move(def));
            return id;
        }

        using BinarySettingsDecoder = void (*)(RpcRegistry&, std::span<const uint8_t>);
        size_t loadFromSettings(std::span<const uint8_t> bytes, BinarySettingsDecoder decoder = nullptr);

        [[nodiscard]] std::optional<uint16_t> idOf(const std::string& name) const {
            auto it = m_byName.find(name);
            if (it == m_byName.end()) return std::nullopt;
            return it->second;
        }
        [[nodiscard]] const RpcMessageDef* byId(uint16_t id) const {
            return id < m_defs.size() ? &m_defs[id] : nullptr;
        }
        [[nodiscard]] const std::vector<RpcMessageDef>& all() const { return m_defs; }

        SyncQuantization sync;

        // Select the unit-ref dialect (false = 2.x, true = 3.0). Persists across loadFromSettings.
        void setWireProfile(bool is3x) { m_is3x = is3x; sync.applyWireProfile(is3x); }
        [[nodiscard]] bool wireProfile3x() const { return m_is3x; }

    private:
        bool m_is3x = false;
    };

}

