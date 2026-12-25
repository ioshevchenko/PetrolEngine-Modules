#pragma once
#include "WorldStream.hpp"
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <vector>

namespace network::rpc::worldsync {

    // Client-side SaveGameSegment (0x12) handling, mirroring the x64 behavior (sol-free so
    // it is unit-testable; the Lua binding supplies the hooks).
    //  * Chunks are accepted only when we are a client AND the sender is the stored server address.
    //  * On the last chunk the blob is applied; a failed decode/apply/load is only logged. The tail
    //    (net_save_loaded + SaveGameReceived ACK) runs regardless, otherwise the host waits forever.
    //  * net_save_received progress fires for EVERY accepted chunk, after that tail, with
    //    index = chunk_idx + 1 and total = ceil(total_size / 1070).
    class SnapshotReceiver {
    public:
        struct Context {
            bool isClient = false;
            std::optional<uint64_t> server; // stored server address (set_client)
        };
        struct Hooks {
            std::function<bool(const std::vector<uint8_t>& framed)> apply; // false = failed (ACK anyway)
            std::function<void()> loaded;                                  // net_save_loaded
            std::function<void()> sendAck;                                 // SaveGameReceived to the server
            std::function<void(int index, int total)> progress;            // net_save_received
        };

        void onChunk(const WorldChunk& chunk, uint64_t sender, const Context& ctx, const Hooks& hooks) {
            if (!ctx.isClient || !ctx.server || *ctx.server != sender) return;
            if (chunk.total_size == 0) return;
            const auto total = BlobReassembler::chunkCount(chunk.total_size);
            if (chunk.chunk_idx >= total) return;
            if (auto framed = m_reassembler.feed(chunk)) {
                if (hooks.apply && !hooks.apply(*framed))
                    std::printf("[worldsync] snapshot apply failed; acknowledging anyway (native 140985C60)\n");
                if (hooks.loaded) hooks.loaded();
                if (hooks.sendAck) hooks.sendAck();
            }
            if (hooks.progress) hooks.progress(static_cast<int>(chunk.chunk_idx) + 1, static_cast<int>(total));
        }

        void clear() { m_reassembler = BlobReassembler{}; }

    private:
        BlobReassembler m_reassembler; // native keeps one active transfer, only from the server
    };

}
