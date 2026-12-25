#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <stdexcept>
#include <vector>

namespace network::rpc {

    // LSB-first bit packing, mirroring the the engine's bit reader:
    // - within a byte, bit 0 (lowest) is filled first;
    // - across a multi-bit value, its low bits are written first;
    // - across a multi-byte value, the low byte comes first.
    // (Mirrors the engine's read primitive: it shifts the current byte right by
    // the consumed-bit count, masks `take` bits, and ORs them in at the already-read offset.)
    class BitWriter {
        std::vector<uint8_t> m_bytes;
        int m_bitPos = 0; // bits already used in the last byte (0..7); 0 means start a fresh byte

    public:
        void writeBits(uint32_t value, int nbits) {
            if (nbits < 0 || nbits > 32) throw std::invalid_argument("bit width must be 0..32");
            int done = 0;
            while (done < nbits) {
                if (m_bitPos == 0) m_bytes.push_back(0);
                const int take = (std::min)(nbits - done, 8 - m_bitPos); // parens: defeat windows.h min macro
                const uint32_t chunk = (value >> done) & ((take >= 32) ? 0xFFFFFFFFu : ((1u << take) - 1u));
                m_bytes.back() |= static_cast<uint8_t>(chunk << m_bitPos);
                m_bitPos += take;
                done += take;
                if (m_bitPos >= 8) m_bitPos = 0;
            }
        }

        // Advance to the next byte boundary (padding low bits with 0). the engine byte-aligns
        // before writing byte-array data such as strings.
        void alignToByte() { m_bitPos = 0; }

        void writeBool(bool v) { writeBits(v ? 1u : 0u, 1); }

        void writeUInt(uint32_t v, int nbits = 32) { writeBits(v, nbits); }

        void writeInt(int32_t v, int nbits = 32) { writeBits(static_cast<uint32_t>(v), nbits); }

        void writeUInt64(uint64_t v) {
            writeBits(static_cast<uint32_t>(v & 0xFFFFFFFFu), 32);
            writeBits(static_cast<uint32_t>(v >> 32), 32);
        }

        void writeFloat(float v) {
            uint32_t bits;
            std::memcpy(&bits, &v, sizeof(bits));
            writeBits(bits, 32);
        }

        // Length-prefixed string: 32-bit length then one byte per char.
        void writeString(const std::string& s) {
            writeBits(static_cast<uint32_t>(s.size()), 32);
            for (unsigned char c : s) writeBits(c, 8);
        }

        [[nodiscard]] const std::vector<uint8_t>& bytes() const { return m_bytes; }
        [[nodiscard]] size_t sizeBytes() const { return m_bytes.size(); }
        void clear() { m_bytes.clear(); m_bitPos = 0; }
    };

    class BitReader {
        const uint8_t* m_data;
        size_t m_size;
        size_t m_bytePos = 0;
        int m_bitPos = 0;
        bool m_overflow = false;

    public:
        BitReader(const uint8_t* data, size_t size) : m_data(data), m_size(size) {}
        explicit BitReader(const std::vector<uint8_t>& v) : m_data(v.data()), m_size(v.size()) {}

        uint32_t readBits(int nbits) {
            if (nbits < 0 || nbits > 32) { m_overflow = true; return 0; }
            uint32_t result = 0;
            int done = 0;
            while (done < nbits) {
                if (m_bytePos >= m_size) { m_overflow = true; return result; }
                const int take = (std::min)(nbits - done, 8 - m_bitPos); // parens: defeat windows.h min macro
                const uint32_t cur = m_data[m_bytePos];
                const uint32_t chunk = (cur >> m_bitPos) & ((take >= 32) ? 0xFFFFFFFFu : ((1u << take) - 1u));
                result |= chunk << done;
                m_bitPos += take;
                done += take;
                if (m_bitPos >= 8) { m_bitPos = 0; ++m_bytePos; }
            }
            return result;
        }

        // Skip to the next byte boundary (consume remaining bits of the current byte).
        void alignToByte() { if (m_bitPos != 0) { m_bitPos = 0; ++m_bytePos; } }

        bool readBool() { return readBits(1) != 0; }
        uint32_t readUInt(int nbits = 32) { return readBits(nbits); }
        int32_t readInt(int nbits = 32) { return static_cast<int32_t>(readBits(nbits)); }

        uint64_t readUInt64() {
            const uint64_t lo = readBits(32);
            const uint64_t hi = readBits(32);
            return lo | (hi << 32);
        }

        float readFloat() {
            const uint32_t bits = readBits(32);
            float v;
            std::memcpy(&v, &bits, sizeof(v));
            return v;
        }

        std::string readString() {
            const uint32_t len = readBits(32);
            if (len > (m_size - m_bytePos) - (m_bitPos != 0 ? 1 : 0)) {
                m_overflow = true; return {};
            }
            std::string s;
            s.reserve(len);
            for (uint32_t i = 0; i < len && !m_overflow; ++i)
                s.push_back(static_cast<char>(readBits(8)));
            return s;
        }

        [[nodiscard]] bool overflow() const { return m_overflow; }
        void fail() { m_overflow = true; }
        [[nodiscard]] bool atEnd() const { return m_bytePos >= m_size; }

        [[nodiscard]] size_t bytePos() const { return m_bytePos; }
        [[nodiscard]] int    bitPos() const { return m_bitPos; }
    };

}
