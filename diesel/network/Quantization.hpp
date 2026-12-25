#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace network::rpc {
    // Native 6BA630/69C890: clamp -> SUBSS/DIVSS/ADDSS(0.5) -> truncate -> subtract base.
    // Keep intermediate arithmetic float32. Reject invalid input instead of reproducing
    // native CVTTSS2SI/COMISS edge cases for NaN or an invalid descriptor.
    inline uint32_t quantizeFloat32(float value, float min, float max, float step,
                                   int64_t base, int bits) {
        if (!std::isfinite(value) || !std::isfinite(min) || !std::isfinite(max) ||
            !std::isfinite(step) || step <= 0 || min > max || bits < 0 || bits > 32)
            throw std::invalid_argument("invalid quantized float");
        const float delta = std::clamp(value, min, max) - min;
        const float scaled = delta / step;
        const float rounded = scaled + 0.5f;
        if (!std::isfinite(rounded) || static_cast<double>(rounded) >= 9223372036854775808.0)
            throw std::invalid_argument("quantized float exceeds integer range");
        const int64_t raw = static_cast<int64_t>(rounded) - base;
        const int64_t mask = bits == 32 ? 0xFFFFFFFFLL : (1LL << bits) - 1;
        return static_cast<uint32_t>(std::clamp<int64_t>(raw, 0, mask));
    }
}
