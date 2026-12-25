#pragma once
// WorldStream — the transport layer of Diesel late-join world sync (the engine notes.
// §H). Frames a raw UnitData blob as [u32 uncompressed_size][zlib deflate], splits it into
// 1070-byte SaveGameSegment (0x12) chunks, and reassembles them on the receiving side.
// Operates on raw blob bytes; the blob (de)serialization is UnitDataBlob's job.
#include <cstdint>
#include <vector>
#include <optional>
#include <span>
#include <algorithm>
#include <unordered_map>
#include <chrono>
#include "diesel/network/Compression.hpp"

namespace network::rpc::worldsync {

    // The world-stream chunk size.
    inline constexpr size_t kChunkBytes = 1070;
    // Signed native chunk indices allow at most 32768 chunks.
    inline constexpr size_t kMaxFramedBytes = 32 * 1024 * 1024;

    // One SaveGameSegment (0x12) payload: [u16 transfer_id][u16 chunk_idx][u32 total_size][data].
    struct WorldChunk {
        uint16_t transfer_id = 0;
        uint16_t chunk_idx = 0;
        uint32_t total_size = 0;   // full framed-stream length (same on every chunk)
        std::vector<uint8_t> data; // <= kChunkBytes
    };

    // blob -> [u32 uncompressed_size LE][zlib deflate(blob)]. Mirrors blob_compress.
    inline std::vector<uint8_t> frameBlob(std::span<const uint8_t> blob) {
        std::vector<uint8_t> comp = zlibDeflate(blob);
        std::vector<uint8_t> out;
        out.reserve(4 + comp.size());
        const uint32_t n = static_cast<uint32_t>(blob.size());
        out.push_back(static_cast<uint8_t>(n & 0xFF));
        out.push_back(static_cast<uint8_t>((n >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>((n >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((n >> 24) & 0xFF));
        out.insert(out.end(), comp.begin(), comp.end());
        return out;
    }

    // Reverse of frameBlob: read [u32 uncompressed_size], inflate the rest, verify the size.
    inline std::optional<std::vector<uint8_t>> unframeBlob(std::span<const uint8_t> framed) {
        if (framed.size() < 4) return std::nullopt;
        const uint32_t n = static_cast<uint32_t>(framed[0]) |
                           (static_cast<uint32_t>(framed[1]) << 8) |
                           (static_cast<uint32_t>(framed[2]) << 16) |
                           (static_cast<uint32_t>(framed[3]) << 24);
        if (n > kMaxInflatedBytes) return std::nullopt;
        auto blob = zlibInflate(framed.data() + 4, framed.size() - 4, n);
        if (!blob || blob->size() != n) return std::nullopt;
        return blob;
    }

    // Serialize a chunk to a SaveGameSegment (0x12) payload (the bytes AFTER the type byte):
    // [u16 transfer_id LE][u16 chunk_idx LE][u32 total_size LE][data]. Matches
    // RpcConnection::buildSaveGameSegment's field layout.
    inline std::vector<uint8_t> chunkToSegmentPayload(const WorldChunk& c) {
        std::vector<uint8_t> out;
        out.reserve(8 + c.data.size());
        out.push_back(static_cast<uint8_t>(c.transfer_id & 0xFF));
        out.push_back(static_cast<uint8_t>((c.transfer_id >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(c.chunk_idx & 0xFF));
        out.push_back(static_cast<uint8_t>((c.chunk_idx >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(c.total_size & 0xFF));
        out.push_back(static_cast<uint8_t>((c.total_size >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>((c.total_size >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((c.total_size >> 24) & 0xFF));
        out.insert(out.end(), c.data.begin(), c.data.end());
        return out;
    }

    // Parse a SaveGameSegment (0x12) payload (bytes after the type byte) into a WorldChunk.
    // This is what a receiver feeds from RpcConnection's PacketCallback for that sub-type.
    inline std::optional<WorldChunk> parseWorldChunk(const uint8_t* payload, size_t size) {
        if (size < 8) return std::nullopt;
        WorldChunk c;
        c.transfer_id = static_cast<uint16_t>(payload[0]) | (static_cast<uint16_t>(payload[1]) << 8);
        c.chunk_idx   = static_cast<uint16_t>(payload[2]) | (static_cast<uint16_t>(payload[3]) << 8);
        c.total_size  = static_cast<uint32_t>(payload[4]) | (static_cast<uint32_t>(payload[5]) << 8) |
                        (static_cast<uint32_t>(payload[6]) << 16) | (static_cast<uint32_t>(payload[7]) << 24);
        c.data.assign(payload + 8, payload + size);
        return c;
    }

    // Split a framed stream into 1070-byte chunks (each tagged with transfer_id + total_size).
    inline std::vector<WorldChunk> chunkFramed(std::span<const uint8_t> framed, uint16_t transfer_id) {
        std::vector<WorldChunk> chunks;
        if (framed.size() > kMaxFramedBytes) return chunks;
        const uint32_t total = static_cast<uint32_t>(framed.size());
        uint16_t idx = 0;
        for (size_t off = 0; off < framed.size(); off += kChunkBytes, ++idx) {
            const size_t n = (std::min)(kChunkBytes, framed.size() - off);
            WorldChunk c;
            c.transfer_id = transfer_id;
            c.chunk_idx = idx;
            c.total_size = total;
            c.data.assign(framed.begin() + off, framed.begin() + off + n);
            chunks.push_back(std::move(c));
        }
        return chunks;
    }

    // Reassembles chunks per transfer_id (mirrors Net_recv_world_chunk: buffer + received
    // bitmap + count). feed() returns the complete framed stream on the final chunk, else
    // nullopt. Late/duplicate chunks are ignored; malformed (out-of-range) chunks are dropped.
    class BlobReassembler {
        struct State {
            uint32_t total = 0;
            std::vector<uint8_t> buf;
            std::vector<bool> got;
            uint32_t recv = 0;
            std::chrono::steady_clock::time_point touched;
        };
        std::unordered_map<uint16_t, State> m_transfers;

    public:
        static size_t chunkCount(uint32_t total) { return (total + kChunkBytes - 1) / kChunkBytes; }

        std::optional<std::vector<uint8_t>> feed(const WorldChunk& c) {
            if (c.total_size == 0 || c.total_size > kMaxFramedBytes) return std::nullopt;
            const size_t off = static_cast<size_t>(c.chunk_idx) * kChunkBytes;
            if (off >= c.total_size || c.data.size() != (std::min)(kChunkBytes, c.total_size - off))
                return std::nullopt;
            const auto now = std::chrono::steady_clock::now();
            std::erase_if(m_transfers, [now](const auto& e) {
                return now - e.second.touched > std::chrono::seconds(60);
            });
            // Native receive keeps one active transfer per connection.
            if (!m_transfers.contains(c.transfer_id)) m_transfers.clear();
            State& s = m_transfers[c.transfer_id];
            if (s.total == 0) {
                s.total = c.total_size;
                s.buf.resize(c.total_size);
                s.got.assign(chunkCount(c.total_size), false);
            }
            if (c.total_size != s.total) return std::nullopt;             // inconsistent transfer
            s.touched = now;
            if (c.chunk_idx >= s.got.size() || off + c.data.size() > s.buf.size())
                return std::nullopt;                                      // out-of-range chunk
            if (!s.got[c.chunk_idx]) {
                std::copy(c.data.begin(), c.data.end(), s.buf.begin() + off);
                s.got[c.chunk_idx] = true;
                ++s.recv;
            }
            if (s.recv == s.got.size()) {
                std::vector<uint8_t> out = std::move(s.buf);
                m_transfers.erase(c.transfer_id);
                return out;
            }
            return std::nullopt;
        }

        size_t received(uint16_t transferId) const {
            const auto it = m_transfers.find(transferId);
            return it == m_transfers.end() ? 0 : it->second.recv;
        }
    };

}
