#pragma once
#include "BitStream.hpp"
#include "core/Math/Vector3.hpp"
#include "core/Math/Quaternion.hpp"
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace network::rpc {

    // Self-describing value tags. The low values intentionally match the the engine's
    // parameter type enum (1=bool, 2=int, 3=float, 4=string) so a future schema-driven mode
    // can reuse them; UInt64 carries SteamID/Idstring-style 64-bit ids. Vec3/Quat carry the
    // real position/rotation values the schema codec quantizes for vector3/rotation params.
    enum class RpcType : uint8_t {
        Nil     = 0,
        Bool    = 1,
        Int     = 2,
        Float   = 3,
        String  = 4,
        UInt64  = 5,
        Vec3    = 6,
        Quat    = 7,
        UnitRef = 8,
    };

    // A networked unit reference carried by `unit`/`object3d`/`body` params: the wire id
    // (the reference client 0..4094, -1 = nil/no-unit). Kept distinct from a plain Int so the binding layer can
    // resolve it back to a GameObject* via UnitNetworkManager on receive. The codec stays world-agnostic.
    struct UnitRef {
        int32_t id = -1;
        uint8_t tag = 0; // 0 network GameObject id, 1 global GameObject slot/key id, 2 world index
        int32_t bodyIndex = -1;
        bool body = false;
    };

    // A single RPC argument. In self-describing mode each value writes its tag then payload,
    // which lets PetrolEngine<->PetrolEngine talk without a pre-shared per-message schema.
    class RpcValue {
        std::variant<std::monostate, bool, int32_t, float, std::string, uint64_t,
                     core::math::Vector3, core::math::Quaternion, UnitRef> m_data;

    public:
        RpcValue() = default;
        RpcValue(bool v)               : m_data(v) {}
        RpcValue(int32_t v)            : m_data(v) {}
        RpcValue(float v)              : m_data(v) {}
        RpcValue(std::string v)        : m_data(std::move(v)) {}
        RpcValue(uint64_t v)           : m_data(v) {}
        RpcValue(const core::math::Vector3& v)    : m_data(v) {}
        RpcValue(const core::math::Quaternion& v) : m_data(v) {}
        RpcValue(UnitRef v)            : m_data(v) {}

        [[nodiscard]] RpcType type() const {
            switch (m_data.index()) {
                case 1: return RpcType::Bool;
                case 2: return RpcType::Int;
                case 3: return RpcType::Float;
                case 4: return RpcType::String;
                case 5: return RpcType::UInt64;
                case 6: return RpcType::Vec3;
                case 7: return RpcType::Quat;
                case 8: return RpcType::UnitRef;
                default: return RpcType::Nil;
            }
        }

        [[nodiscard]] bool        asBool()   const { return std::get<bool>(m_data); }
        [[nodiscard]] int32_t     asInt()    const { return std::get<int32_t>(m_data); }
        [[nodiscard]] float       asFloat()  const { return std::get<float>(m_data); }
        [[nodiscard]] const std::string& asString() const { return std::get<std::string>(m_data); }
        [[nodiscard]] uint64_t    asUInt64() const { return std::get<uint64_t>(m_data); }
        [[nodiscard]] const core::math::Vector3&    asVec3() const { return std::get<core::math::Vector3>(m_data); }
        [[nodiscard]] const core::math::Quaternion& asQuat() const { return std::get<core::math::Quaternion>(m_data); }
        [[nodiscard]] UnitRef asUnitRef() const { return std::get<UnitRef>(m_data); }

        [[nodiscard]] bool is(RpcType t) const { return type() == t; }

        void serialize(BitWriter& w) const {
            w.writeBits(static_cast<uint32_t>(type()), 8);
            switch (type()) {
                case RpcType::Bool:   w.writeBool(asBool());      break;
                case RpcType::Int:    w.writeInt(asInt());        break;
                case RpcType::Float:  w.writeFloat(asFloat());    break;
                case RpcType::String: w.writeString(asString()); break;
                case RpcType::UInt64: w.writeUInt64(asUInt64()); break;
                case RpcType::Vec3: {
                    const auto& v = asVec3();
                    w.writeFloat(v.x); w.writeFloat(v.y); w.writeFloat(v.z);
                    break;
                }
                case RpcType::Quat: {
                    const auto& q = asQuat();
                    w.writeFloat(q.x); w.writeFloat(q.y); w.writeFloat(q.z); w.writeFloat(q.w);
                    break;
                }
                case RpcType::UnitRef: w.writeInt(asUnitRef().id); break;
                case RpcType::Nil:    break;
            }
        }

        static RpcValue deserialize(BitReader& r) {
            const auto t = static_cast<RpcType>(r.readBits(8));
            switch (t) {
                case RpcType::Bool:   return RpcValue(r.readBool());
                case RpcType::Int:    return RpcValue(r.readInt());
                case RpcType::Float:  return RpcValue(r.readFloat());
                case RpcType::String: return RpcValue(r.readString());
                case RpcType::UInt64: return RpcValue(r.readUInt64());
                case RpcType::Vec3: {
                    const float x = r.readFloat(), y = r.readFloat(), z = r.readFloat();
                    return RpcValue(core::math::Vector3(x, y, z));
                }
                case RpcType::Quat: {
                    const float x = r.readFloat(), y = r.readFloat(), z = r.readFloat(), wv = r.readFloat();
                    return RpcValue(core::math::Quaternion(x, y, z, wv));
                }
                case RpcType::UnitRef: return RpcValue(UnitRef{ r.readInt() });
                case RpcType::Nil:    return RpcValue();
            }
            return RpcValue();
        }
    };

    using RpcArgs = std::vector<RpcValue>;

}
