#ifndef PETROLENGINE_SAVEDATASERIALIZER_HPP
#define PETROLENGINE_SAVEDATASERIALIZER_HPP

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace diesel {

    enum class ObjRefType : uint32_t {
        Vector3  = 0x02B4DAB5,
        Color    = 0x9CF6D6B8,
        Rotation = 0x80A63668,
        Polar    = 0xE266CFD6,
        Idstring = 0xAE055CEA,
        SlotMask = 0x362752E8,
    };

    struct ObjRef {
        ObjRefType typeId;
        std::vector<uint8_t> data;

        static size_t dataSizeFor(ObjRefType t);
    };

    struct SaveValue {
        using Dict = std::vector<std::pair<SaveValue, SaveValue>>;
        using Value = std::variant<
            std::nullptr_t,  // 0x00 Nil
            bool,            // 0x06 Bool
            uint8_t,         // 0x04 Byte
            int16_t,         // 0x05 Short
            float,           // 0x02 Float / 0x03 FloatZero
            std::string,     // 0x01 String
            Dict,            // 0x07 Dictionary
            ObjRef           // 0x09 ObjRef
        >;
        Value v;
    };

    enum class SaveDataType : uint8_t {
        Nil        = 0x00,
        String     = 0x01,
        Float      = 0x02,
        FloatZero  = 0x03,
        Byte       = 0x04,
        Short      = 0x05,
        Bool       = 0x06,
        Dictionary = 0x07,
        ObjRef     = 0x09,
    };

    // Encoded string helpers (0xFE - char interleaved with padding pattern)
    // Odd byte of the i-th character of an encoded save string.
    //
    // These twelve values are the first twelve of Application:digest_value's running key
    // (731, +732 per character, modulo 254), but the savefile encoding does
    // NOT continue that key: it repeats the twelve. That was established the hard way — extending
    // it to the full 127-long key made isEncodedString reject every string longer than twelve
    // characters, and the 17-character user_id came back as raw bytes, so the game decided the
    // profile belonged to somebody else and dropped all progress. Same-looking constants, two
    // different encodings; do not merge them again.
    constexpr uint8_t paddingAt(const size_t index) {
        constexpr uint8_t pattern[] = {0xDF, 0xC1, 0xA3, 0x85, 0x67, 0x49,
                                       0x2B, 0x0D, 0xED, 0xCF, 0xB1, 0x93};
        return pattern[index % 12];
    }

    std::string decodeString(const uint8_t* data, size_t len);
    std::vector<uint8_t> encodeString(const std::string& str);
    bool isEncodedString(const uint8_t* data, size_t len);

    SaveValue deserialize(const uint8_t*& ptr, const uint8_t* end);
    std::vector<uint8_t> serialize(const SaveValue& val);

}

#endif
