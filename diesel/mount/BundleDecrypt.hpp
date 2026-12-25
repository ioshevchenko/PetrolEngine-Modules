#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace core {
    // Decrypts a Diesel bundle Lua file in-place.
    //
    // Algorithm (per-byte, size-dependent):
    //   data[i] ^= (key[((size + i) * 7) % 19] * (size - i)) & 0xFF
    //
    // Key: "asljfowk4_5u2333crj" (19 bytes)
    inline void bundle_decrypt_lua(uint8_t *data, size_t size) {
        static constexpr uint8_t key[] = "asljfowk4_5u2333crj";
        for (size_t i = 0; i < size; i++) {
            data[i] ^= static_cast<uint8_t>(key[((size + i) * 7) % 19] * (size - i));
        }
    }
}
