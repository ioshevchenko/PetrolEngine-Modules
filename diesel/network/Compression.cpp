#include "Compression.hpp"
#include <zlib.h>
#include <algorithm>
#include <limits>

namespace network::rpc {

    std::optional<std::vector<uint8_t>> zlibInflate(const uint8_t* data, size_t size, size_t maxOutput) {
        if (!data || size == 0 || size > (std::numeric_limits<uInt>::max)() ||
            maxOutput > kMaxInflatedBytes) return std::nullopt;
        z_stream zs{};
        if (inflateInit(&zs) != Z_OK) return std::nullopt; // default windowBits => zlib header

        zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data));
        zs.avail_in = static_cast<uInt>(size);

        std::vector<uint8_t> out;
        // One extra byte distinguishes a stream ending exactly at the limit from overflow.
        const size_t capacity = maxOutput + 1;
        out.resize((std::min)(capacity, size_t(4096)));

        int ret = Z_OK;
        do {
            if (zs.total_out >= out.size()) {
                if (out.size() >= capacity) { inflateEnd(&zs); return std::nullopt; }
                out.resize((std::min)(capacity, out.size() * 2));
            }
            zs.next_out = out.data() + zs.total_out;
            zs.avail_out = static_cast<uInt>(out.size() - zs.total_out);
            ret = inflate(&zs, Z_NO_FLUSH);
            if ((ret != Z_OK && ret != Z_STREAM_END) || zs.total_out > maxOutput) {
                inflateEnd(&zs); return std::nullopt;
            }
        } while (ret != Z_STREAM_END);
        if (zs.avail_in != 0) { inflateEnd(&zs); return std::nullopt; }

        out.resize(zs.total_out);
        inflateEnd(&zs);
        return out;
    }

    std::vector<uint8_t> zlibDeflate(const uint8_t* data, size_t size, int level) {
        z_stream zs{};
        if (deflateInit(&zs, level) != Z_OK) return {};

        zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data));
        zs.avail_in = static_cast<uInt>(size);

        std::vector<uint8_t> out;
        out.resize(compressBound(static_cast<uLong>(size)));
        zs.next_out = out.data();
        zs.avail_out = static_cast<uInt>(out.size());

        const int ret = deflate(&zs, Z_FINISH);
        if (ret != Z_STREAM_END) { deflateEnd(&zs); return {}; }
        out.resize(zs.total_out);
        deflateEnd(&zs);
        return out;
    }

}
