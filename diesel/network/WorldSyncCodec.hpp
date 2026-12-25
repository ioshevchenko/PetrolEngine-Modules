#pragma once
#include <cstdint>
#include <cmath>
#include "core/Math/Quaternion.hpp"
#include "diesel/network/BitStream.hpp"
#include "diesel/network/Quantization.hpp"

namespace network::rpc::worldsync {

    // Bits to represent values 0..n inclusive. bits_needed(0)==1.
    inline int bits_needed(uint32_t n) {
        int b = 1;
        while (b < 32 && (n >> b) != 0) ++b;
        return b;
    }

    struct QuantRange {
        float fmin, fmax, step;
        [[nodiscard]] uint32_t irange() const {
            return static_cast<uint32_t>((fmax - fmin) / step + 0.5f);
        }
        [[nodiscard]] int nbits() const { return bits_needed(irange()); }
    };

    // Canonical quantization ranges.
    inline constexpr QuantRange POS { -100000.f, 100000.f, 1.f };
    inline constexpr QuantRange ROT1{ -10000.f,  10000.f, 10.f };
    inline constexpr QuantRange ROT2{ -40.f,     40.f,    0.1f };

    inline uint32_t clamp_u32(int64_t v, uint32_t hi) {
        if (v < 0) return 0;
        if (v > static_cast<int64_t>(hi)) return hi;
        return static_cast<uint32_t>(v);
    }

    inline void writeQuantized(BitWriter& w, float v, const QuantRange& q) {
        w.writeBits((std::min)(quantizeFloat32(v, q.fmin, q.fmax, q.step, 0, q.nbits()), q.irange()), q.nbits());
    }

    inline float readQuantized(BitReader& r, const QuantRange& q) {
        const uint32_t qi = r.readBits(q.nbits());
        return q.fmin + static_cast<float>(qi) * q.step;
    }

    inline void writeRangedInt(BitWriter& w, int32_t v, int32_t lo, int32_t hi) {
        const uint32_t span = static_cast<uint32_t>(static_cast<int64_t>(hi) - lo);
        int32_t c = v < lo ? lo : (v > hi ? hi : v);
        w.writeBits(static_cast<uint32_t>(static_cast<int64_t>(c) - lo), bits_needed(span));
    }

    inline int32_t readRangedInt(BitReader& r, int32_t lo, int32_t hi) {
        const uint32_t span = static_cast<uint32_t>(static_cast<int64_t>(hi) - lo);
        const auto raw = r.readBits(bits_needed(span));
        if (raw > span) r.fail();
        return static_cast<int32_t>(static_cast<int64_t>(lo) + raw);
    }

    // Quaternion smallest-three component range for Diesel 2.x: components quantized over
    // ±0.72 with 8 bits (0..255),
    // step = 1.44/255. Total quaternion = 2-bit index + 3×8 = 26 bits.
    inline constexpr QuantRange QUAT_COMP { -0.72f, 0.72f, 1.44f / 255.f };

    inline void writeQuat(BitWriter& w, const core::math::Quaternion& q, const QuantRange& comp) {
        const float c[4] = { q.x, q.y, q.z, q.w };
        for (float value : c) if (!std::isfinite(value)) throw std::invalid_argument("invalid quaternion");
        int largest = 0;
        for (int i = 1; i < 4; ++i)
            if (c[i]*c[i] > c[largest]*c[largest]) largest = i;
        const float sign = c[largest] < 0.f ? -1.f : 1.f;
        w.writeBits(static_cast<uint32_t>(largest), 2);
        for (int i = 0; i < 4; ++i)
            if (i != largest) writeQuantized(w, sign * c[i], comp);
    }

    inline core::math::Quaternion readQuat(BitReader& r, const QuantRange& comp) {
        const int largest = static_cast<int>(r.readBits(2));
        float c[4];
        float sumSq = 0.f;
        for (int i = 0; i < 4; ++i) {
            if (i == largest) continue;
            c[i] = readQuantized(r, comp);
            sumSq += c[i]*c[i];
        }
        c[largest] = std::sqrt(sumSq < 1.f ? 1.f - sumSq : 0.f);
        return core::math::Quaternion(c[0], c[1], c[2], c[3]);
    }

}
