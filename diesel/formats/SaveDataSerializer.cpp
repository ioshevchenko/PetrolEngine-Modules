#include "SaveDataSerializer.hpp"
#include "core/BinaryReader.hpp"

#include <iostream>

namespace diesel {
    using core::readF32;
    using core::readI16;
    using core::readI32;
    using core::readU8;
    using core::readU32;
    using core::writeF32;
    using core::writeI16;
    using core::writeI32;
    using core::writeU8;
    using core::writeU32;

    constexpr SaveDataType TYPE_MAP[] = {
        SaveDataType::Nil,        // 0: nullptr_t
        SaveDataType::Bool,       // 1: bool
        SaveDataType::Byte,       // 2: uint8_t
        SaveDataType::Short,      // 3: int16_t
        SaveDataType::Float,      // 4: float
        SaveDataType::String,     // 5: string
        SaveDataType::Dictionary, // 6: Dict
        SaveDataType::ObjRef,     // 7: ObjRef
    };

    size_t ObjRef::dataSizeFor(ObjRefType t) {
        switch (t) {
            case ObjRefType::Vector3:
            case ObjRefType::Polar:    return 12;
            case ObjRefType::Color:
            case ObjRefType::Rotation: return 16;
            case ObjRefType::Idstring:
            case ObjRefType::SlotMask: return 8;
        }
        return 0;
    }

    // Padding values are all non-zero, so an encoded string never contains a NUL and the
    // NUL-terminated scan in deserialize() below is safe.
    bool isEncodedString(const uint8_t *data, const size_t len) {
        if (len < 2 || len % 2 != 0) return false;
        for (size_t i = 1; i < len; i += 2) {
            if (data[i] != paddingAt((i - 1) / 2))
                return false;
        }
        return true;
    }

    std::string decodeString(const uint8_t *data, const size_t len) {
        std::string result;
        result.reserve(len / 2);
        for (size_t i = 0; i < len; i += 2) {
            result += static_cast<char>(0xFE - data[i]);
        }
        return result;
    }

    std::vector<uint8_t> encodeString(const std::string &str) {
        std::vector<uint8_t> result(str.size() * 2);
        for (size_t i = 0; i < str.size(); ++i) {
            result[i * 2] = static_cast<uint8_t>(0xFE - str[i]);
            result[i * 2 + 1] = paddingAt(i);
        }
        return result;
    }

    SaveValue deserialize(const uint8_t *&ptr, const uint8_t *end) {
        if (ptr >= end) return SaveValue{nullptr};

        uint8_t tag = readU8(ptr);

        switch (static_cast<SaveDataType>(tag)) {
            case SaveDataType::Nil:
                return SaveValue{nullptr};

            case SaveDataType::String: {
                // Strings are stored PLAIN. There is no string obfuscation in this format: the
                // 0xFE-complement-plus-running-key scheme exists only in Application:digest_value,
                // and that operates at the script
                // level — the manager digests a number and hands the result over as an ordinary
                // string, which the savefile then stores verbatim.
                //
                // This used to guess, via isEncodedString(), whether to decode. The guess cannot
                // work: a digest_value result is byte-indistinguishable from the "encoded" form it
                // was looking for, so every digested number got one decode too many. That is what
                // zeroed the player's level, infamy rank, money and xp — ExperienceManager:load
                // falls back to digest_value(0) whenever a field fails to read, so the corruption
                // surfaced as a fresh profile rather than as an error. The tell was in the
                // lengths: a digest result is always even, and the save reported rank=1, total=11.
                const uint8_t *start = ptr;
                while (ptr < end && *ptr != 0x00) ++ptr;
                const size_t len = ptr - start;
                if (ptr < end) ++ptr;
                return SaveValue{std::string(start, start + len)};
            }

            case SaveDataType::Float:
                return SaveValue{readF32(ptr)};

            case SaveDataType::FloatZero:
                return SaveValue{0.0f};

            case SaveDataType::Byte:
                return SaveValue{readU8(ptr)};

            case SaveDataType::Short:
                return SaveValue{readI16(ptr)};

            case SaveDataType::Bool:
                return SaveValue{readU8(ptr) != 0};

            case SaveDataType::Dictionary: {
                int32_t count = readI32(ptr);
                SaveValue::Dict dict;
                dict.reserve(static_cast<size_t>(count));
                for (int32_t i = 0; i < count; ++i) {
                    auto key = deserialize(ptr, end);
                    auto val = deserialize(ptr, end);
                    dict.emplace_back(std::move(key), std::move(val));
                }
                return SaveValue{std::move(dict)};
            }

            case SaveDataType::ObjRef: {
                if (ptr + 4 > end) return SaveValue{nullptr};
                auto typeId = static_cast<ObjRefType>(readU32(ptr));
                size_t dataSize = ObjRef::dataSizeFor(typeId);
                if (dataSize == 0) {
                    std::cerr << "[SGM] WARNING: Unknown ObjRef type 0x"
                              << std::hex << static_cast<uint32_t>(typeId) << std::dec << std::endl;
                    return SaveValue{nullptr};
                }
                if (ptr + dataSize > end) return SaveValue{nullptr};
                ObjRef ref;
                ref.typeId = typeId;
                ref.data.assign(ptr, ptr + dataSize);
                ptr += dataSize;
                return SaveValue{ref};
            }

            default: {
                std::cerr << "[SGM] WARNING: Unknown save data tag 0x"
                          << std::hex << (int)tag << std::dec << std::endl;
                return SaveValue{nullptr};
            }
        }
    }

    std::vector<uint8_t> serialize(const SaveValue &val) {
        auto buf = std::vector<uint8_t>{};

        if (std::holds_alternative<float>(val.v) && std::get<float>(val.v) == 0.0f) {
            writeU8(buf, static_cast<uint8_t>(SaveDataType::FloatZero));
            return buf;
        }

        auto type = TYPE_MAP[val.v.index()];
        writeU8(buf, static_cast<uint8_t>(type));

        switch (type) {
            case SaveDataType::String: {
                // Plain, NUL-terminated. See the String case in deserialize() for why the save
                // format does not obfuscate strings.
                const auto& s = std::get<std::string>(val.v);
                buf.insert(buf.end(), s.begin(), s.end());
                writeU8(buf, 0x00);
                break;
            }

            case SaveDataType::Float:
                writeF32(buf, std::get<float>(val.v));
                break;

            case SaveDataType::Nil:
                break;

            case SaveDataType::Byte:
                writeU8(buf, std::get<uint8_t>(val.v));
                break;

            case SaveDataType::Short:
                writeI16(buf, std::get<int16_t>(val.v));
                break;

            case SaveDataType::Bool:
                writeU8(buf, std::get<bool>(val.v) ? 1 : 0);
                break;

            case SaveDataType::Dictionary: {
                auto dict = std::get<SaveValue::Dict>(val.v);
                writeI32(buf, static_cast<int32_t>(dict.size()));

                for (const auto &[key, value] : dict) {
                    auto kb = serialize(key);
                    auto vb = serialize(value);

                    buf.insert(buf.end(), kb.begin(), kb.end());
                    buf.insert(buf.end(), vb.begin(), vb.end());
                }

                break;
            }

            case SaveDataType::ObjRef: {
                auto &ref = std::get<ObjRef>(val.v);
                writeU32(buf, static_cast<uint32_t>(ref.typeId));
                buf.insert(buf.end(), ref.data.begin(), ref.data.end());
                break;
            }

            default: ;
        }
        return buf;
    }
}
