#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace network::rpc {

    // zlib (deflate) with the standard zlib wrapper (header 0x78 0x9c) — the format the reference client uses
    // for compressed P2P packets (the packet's first byte is a flag: 0=raw, 1=zlib payload).

    // Reject truncated streams and output above the caller's bound.
    inline constexpr size_t kMaxInflatedBytes = 32 * 1024 * 1024;
    std::optional<std::vector<uint8_t>> zlibInflate(const uint8_t* data, size_t size,
                                                  size_t maxOutput = kMaxInflatedBytes);
    inline std::optional<std::vector<uint8_t>> zlibInflate(std::span<const uint8_t> s) {
        return zlibInflate(s.data(), s.size());
    }

    // Deflate to a zlib stream. level: 0..9 (-1 = default).
    std::vector<uint8_t> zlibDeflate(const uint8_t* data, size_t size, int level = -1);
    inline std::vector<uint8_t> zlibDeflate(std::span<const uint8_t> s, int level = -1) {
        return zlibDeflate(s.data(), s.size(), level);
    }

}
