#pragma once
#include "BitStream.hpp"
#include "Compression.hpp"
#include "RpcRegistry.hpp"
#include <cstdint>
#include <deque>
#include <utility>
#include <functional>
#include <unordered_map>
#include <vector>

namespace network::rpc {

    // Per-peer reliable+ordered connection over Steam P2P datagrams, mirroring the engine's
    // connection layer. Wire frame: [1 byte compress flag][u16 packet_seq][sub-packets].
    // Sub-packet types (recovered): 0x00 AcknowledgePacket [u16 acked_pkt_seq] (ignored on receive),
    // 0x02 OrderedSeqnoPacket [u16 seqno][0x06][u16 msg_id][params], 0x15 WantsToSendOrderedPacket
    // [u16 start_seqno]. RPC bodies are delivered ordered.
    class RpcConnection {
    public:
        // Flat sub-packet types (each [type byte][content]). Control types carry a u16; the RPC
        // sub-packet (0x06) carries [u16 msg_id][params] (schema-driven length).
        // Full sub-packet type table from (the reader, switch 0x00..0x1C, 29 cases).
        // Wire format is a [type:u8] byte followed by a type-specific payload. The frame
        // parser (the reader) reads sub-packets sequentially until the buffer is exhausted.
        // Byte-alignment is expected before the type byte.
        enum class SubType : uint8_t {
            // SimplePacket<type, payload> template instantiations:
            Acknowledge            = 0x00, // SimplePacket<0, u16> [u16 acked_packet_seq]
            ReliableId             = 0x01, // SimplePacket<1, u16> [u16 reliable_id]
            OrderedSeqno           = 0x02, // SimplePacket<2, u16> [u16 ordered_seqno]
            DebugString            = 0x03, // SimplePacket<3, string> [u8 len][string]
            // Dynamic RPC types (runtime-registered, compared against a global/580/584):
            RpcUnreliable          = 0x04, // [u16 msg_id][params] (dynamic)
            RpcReliable            = 0x05, // [u16 msg_id][params] (dynamic)
            RpcOrdered             = 0x06, // [u16 msg_id][params] (dynamic)
            // GameObject spawn/unspawn family (byte-packed struct data):
            SpawnUnit              = 0x07, // SpawnUnitPacket [u64 hash][3×u32][4×u32][u16]
            UnspawnUnit            = 0x08, // UnspawnUnitPacket [u16 unit_id]
            Body                   = 0x09, // BodyPacket bit-packed (count + entries)
            ClientSpawnUnit        = 0x0A, // ClientSpawnUnitPacket [u64 hash][3×u32][4×u32][u16]
            AssignClientUnitId     = 0x0B, // AssignClientUnitIdPacket [u16 client_local_id][u16 net_id] (x64)
            Unit                   = 0x0C, // UnitPacket bit-packed (count + transforms)
            ClientTable            = 0x0D, // ClientTablePacket bit-packed (network table)
            ServerTable            = 0x0E, // ServerTablePacket bit-packed (network table)
            ConnControl0F          = 0x0F, // zero-byte connection-control
            ConnControl10          = 0x10, // zero-byte connection-control
            UnitPosition           = 0x11, // UnitPositionPacket bit-packed (count + positions)
            SaveGameSegment        = 0x12, // SaveGameSegmentPacket [u16 id][u16 idx][u32 size][data]
            ClientUnspawnUnit      = 0x13, // ClientUnspawnUnitPacket bit-packed unit-ref (the reader)
            SpawnUnitOnClient      = 0x14, // SpawnUnitOnClientPacket [u64 hash][3×u32][4×u32][u16]
            WantsToSendOrdered     = 0x15, // SimplePacket<0x15, u16> [u16 start_seqno]
            CannotReceiveOrdered   = 0x16, // SimplePacket<0x16, u16> [u16 seqno] (NAK)
            SaveGameReceived       = 0x17, // SaveGameReceivedPacket zero payload (20B struct)
            UnitSpawned            = 0x18, // UnitSpawnedPacket [u32 unit_id]
            // 0x19/0x1B/0x1C exist only in 2.x: the 3.0 factory has no case for
            // them; a runtime extension factory can still supply handlers for these types.
            SteamVoice             = 0x19, // SteamVoicePacket [u16 len][raw bytes] (2.x only)
            Forward                = 0x1A, // ForwardPacket [u8 to_peer][u8 from_peer][u16 len][datagram]
            UnspawnUnitFreeAssets  = 0x1B, // UnspawnUnitFreeAssetsPacket [u16 unit_id] (2.x only)
            ClientUnspawnUnitFreeAssets = 0x1C, // bit-packed unit-ref (2.x only)
        };

        // Delivery category of a sub-packet: 0/1 are handled at once,
        // 2 is reliable (deduplicated by the preceding ReliableId), 3 is ordered (gated by the
        // receive window the preceding OrderedSeqno selects). Not just RPC 0x06 is ordered: world
        // snapshot segments, spawns and debug strings are too.
        static int categoryOf(uint8_t type);
        std::unordered_map<std::string, size_t> sendStatus() const;
        void dropUnreliable() { m_pendingUnreliable.clear(); }

        // Decode ONE RPC ([u16 msg_id][params]) from the reader, advancing it. `dispatch` is
        // false for a retransmitted ordered RPC we've already handled: it must still be decoded
        // (to keep the bitstream in sync) but NOT delivered to receivers a second time.
        using DecodeFn = std::function<void(BitReader& r, bool dispatch)>;
        // framed bytes -> send one datagram.
        using SendFn = std::function<bool(const std::vector<uint8_t>& frame)>;
        // Called after each non-RPC sub-packet is fully parsed. The reader has been advanced past
        // the packet. The application registers this to react to spawn/body/voice/etc. events.
        // `data` points to the raw payload bytes (may be empty), `size` is its length.
        using PacketCallback = std::function<void(SubType type, const uint8_t* data, size_t size)>;
        struct BodyState {
            uint16_t unitId;
            int bodyIndex;
            core::math::Vector3 position, linearVelocity, angularVelocity;
            core::math::Quaternion rotation;
        };
        using BodyCallback = std::function<void(const BodyState&)>;
        void setBodyCallback(BodyCallback cb) { m_bodyCallback = std::move(cb); }

        // Decoded transform from a bit-packed GameObject/UnitPosition/Body sub-packet: move the unit
        // with this wire id. hasRot=false for position-only packets (rotation should be kept).
        using TransformCallback = std::function<void(uint16_t unitId,
            float px, float py, float pz, bool hasRot, float qx, float qy, float qz, float qw)>;

        RpcConnection() = default;
        explicit RpcConnection(uint64_t remoteId, bool useCompression)
            : m_remoteId(remoteId), m_useCompression(useCompression) {}

        // A datagram the ordered window put aside (it arrived ahead of the expected seqno): the raw
        // category-3 sub-packets it carried, each still prefixed by its type byte, replayed in
        // order once the gap before it fills.
        struct OrderedEntry {
            std::vector<uint8_t> data;
        };


        // ---- Timeouts, persistence, throttle flag, QoS (T2 batch 4) ----
        // Native connection ctor: timeout 3000 s (conn+132), timeout start (conn+136).
        static constexpr double kDefaultTimeoutSeconds = 3000.0;
        // Reliable-id dedup window (25 x 32 ids, see m_reliableBits) reported as qos().window.
        // ASSUMPTION: native "window" (conn[12] stats) is not decoded; this is our reliable window size.
        static constexpr size_t kReliableWindow = 800;
        // Sliding window of the byte-rate counters (native t+184 / t+224 are bytes per second).
        static constexpr double kRateWindowSeconds = 5.0;
        // Retransmit interval of unacknowledged reliable datagrams.
        static constexpr double kRetransmitIntervalSeconds = 0.5;

        struct QosStats {
            double downKbps = 0, upKbps = 0;   // sliding-window byte rates * 8 / 1000
            double pingMs = 0;                 // smoothed RTT of reliable datagram -> Acknowledge
            double packetLoss = 0;             // percent of reliable transmissions that were resends
            double fps = 0;                    // not tracked per connection (0)
            size_t unacknowledged = 0, window = kReliableWindow, pending = 0;
        };

        [[nodiscard]] double timeoutSeconds() const { return m_timeout; }
        // set_timeout: conn+132 = seconds, conn+136 = now.
        void setTimeout(double seconds, double now) { m_timeout = seconds; m_timeoutStart = now; }
        void setPersistent(bool on) { m_persistent = on; }
        [[nodiscard]] bool persistent() const { return m_persistent; }
        void setThrottlingDisabled(bool on) { m_throttlingDisabled = on; }
        [[nodiscard]] bool throttlingDisabled() const { return m_throttlingDisabled; }
        // Timed-out predicate: reliable/ordered data is waiting past timeout+start, or nothing has
        // been received for longer than the timeout.
        [[nodiscard]] bool timedOut(double now) const;
        [[nodiscard]] QosStats qosStats(double now) const;
        [[nodiscard]] size_t unacknowledgedCount() const { return m_unacked.size(); }
        // The connection was created at `now` (rate span / timeout start reference).
        void markCreated(double now) { m_createdAt = now; m_timeoutStart = now; }

        [[nodiscard]] uint64_t remoteId() const { return m_remoteId; }
        void setUseCompression(bool on) { m_useCompression = on; }

        // Network:receive_silent_time: now - time of the last datagram received
        // from this peer. Lua kicks a peer once this exceeds CONNECTION_TIMEOUT (10-15 s) or, while
        // it is loading, LOADING_CONNECTION_TIMEOUT (20 s). 0 until the first stamp.
        void markReceived(double now) { m_lastReceiveTime = now; }
        [[nodiscard]] double receiveSilentTime(double now) const {
            return m_lastReceiveTime < 0.0 ? 0.0 : now - m_lastReceiveTime;
        }

        // Register a callback invoked after each NON-RPC sub-packet is parsed. `type` is the
        // sub-packet type, `payload` points to the raw type-specific bytes (may be empty).
        void setPacketCallback(PacketCallback cb) { m_packetCallback = std::move(cb); }

        // Register a callback invoked per decoded unit transform (GameObject/UnitPosition/Body packets).
        void setTransformCallback(TransformCallback cb) { m_transformCallback = std::move(cb); }

        // Register a callback invoked from the SaveGameSegment (0x12) reader with the raw
        // payload AFTER the type byte: [u16 transfer_id][u16 chunk_idx][u32 total_size][data].
        // Feeds network::rpc::worldsync::parseWorldChunk on the receiving side (late-join world
        // sync). Separate from PacketCallback so the world-chunk consumer doesn't have to filter
        // every other sub-packet type out of the generic callback.
        void setWorldChunkCallback(std::function<void(const uint8_t*, size_t)> cb) { m_worldChunkCallback = std::move(cb); }

        // Queue an RPC body ([u16 msg_id][params]) for ordered delivery.
        void queueRpc(std::vector<uint8_t> body, Channel channel = Channel::Ordered);

        // Queue a pre-built sub-packet (e.g. buildSpawnUnit, already type-prefixed). Ordered ones are
        // interleaved in order with queued RPCs; reliable ones (category 2, e.g. SaveGameReceived)
        // go out on the reliable channel under a ReliableId, as the original sends them.
        void queueSubpacket(std::vector<uint8_t> payload);

        // Flush all queued RPCs immediately (used before destroying the connection).
        void flushQueuedRpc(const SendFn& send);

        // Build & send pending packets (handshake, queued ordered messages, naks). Call each tick.
        void update(const SendFn& send, double now, const SendFn& sendUnreliable = {});

        // Process one received datagram: parse sub-packets, dispatch each RPC via `decode`.
        // `now` (seconds) times the 30 s rule of WantsToSendOrdered.
        void onReceive(const uint8_t* data, size_t size, const DecodeFn& decode, double now = 0.0);

        // After every datagram: replay put-aside datagrams that now follow on
        // from m_inOrderedSeqno, and discard those more than 3 away from it.
        void drainOrderedBuffer(const DecodeFn& decode);

        // ---- Phase 3: sub-packet construction (byte-copied types) ----

        // DebugString: [u8 len][string bytes]
        static std::vector<uint8_t> buildDebugString(const std::string& s);

        // SpawnUnit / ClientSpawnUnit / SpawnUnitOnClient:
        // [u64 name_hash][3×u32 params][4×u32 unknown][u16 unit_id]
        static std::vector<uint8_t> buildSpawnUnit(
            uint64_t nameHash, uint32_t a, uint32_t b, uint32_t c,
            uint32_t d, uint32_t e, uint32_t f, uint32_t g, uint16_t unitId,
            SubType type = SubType::SpawnUnit);

        // UnspawnUnit / UnspawnUnitFreeAssets: [u16 unit_id]
        static std::vector<uint8_t> buildUnspawnUnit(uint16_t unitId);

        // AssignClientUnitId: [u16 client_local_id][u16 net_id] (x64 reader fills +32 then +34)
        static std::vector<uint8_t> buildAssignClientUnitId(uint16_t clientLocalId, uint16_t netId);

        // UnitSpawned: [u32 unit_id]
        static std::vector<uint8_t> buildUnitSpawned(uint32_t unitId);

        // SaveGameReceived: zero payload
        static std::vector<uint8_t> buildSaveGameReceived();

        // SteamVoice: [u16 len][raw bytes]
        static std::vector<uint8_t> buildSteamVoice(const void* data, uint16_t len);

        // Forward: [u8 to_peer][u8 from_peer][u16 len][datagram]. The host relays it to `to_peer`
        // when that is not itself; the recipient feeds the datagram into its connection with
        // `from_peer`.
        static std::vector<uint8_t> buildForward(uint8_t toPeer, uint8_t fromPeer,
                                                  const void* data, uint16_t len);

        // SaveGameSegment: [u16 id][u16 idx][u32 size][raw bytes]
        static std::vector<uint8_t> buildSaveGameSegment(uint16_t segId, uint16_t segIdx,
                                                          uint32_t segSize,
                                                          const void* data, uint32_t dataLen);

        // ---- Phase 3: bit-packed types (use SyncQuantization from RpcRegistry) ----
        // These build the bit-level payload using BitWriter with quantization.

        static std::vector<uint8_t> buildBodyPacket(
            const uint16_t* unitIds, const float* posX, const float* posY, const float* posZ,
            int count);

        static std::vector<uint8_t> buildUnitPacket(
            const uint16_t* unitIds,
            const float* posX, const float* posY, const float* posZ,
            int count);

        static std::vector<uint8_t> buildUnitPositionPacket(
            const uint16_t* unitIds,
            const float* posX, const float* posY, const float* posZ,
            int count);

    private:
        struct Unacked { uint16_t packetSeq; std::vector<uint8_t> frame; double sentAt; bool timed; };

        std::vector<uint8_t> frame(const std::vector<uint8_t>& body) const; // [flag][body]
        void sendFramed(const SendFn& send, std::vector<uint8_t> body, bool reliable, double now);

        // Parse one sub-packet whose type byte was just read; `base` is what r's byte positions are
        // relative to. Only `deliver` packets reach the decode/packet/world-chunk callbacks. Returns
        // false for a type the 3.0 factory does not know (the rest of the datagram is unreadable).
        bool parseSubpacket(BitReader& r, const uint8_t* base, uint8_t type, bool deliver,
                            const DecodeFn& decode);
        void onWantsToSendOrdered(uint16_t start, double now);
        bool markReliableSeen(uint16_t id); // true if id was already seen (a duplicate)
        // NAK `seqno` and close the ordered channel (class 3 / stale path).
        void nakAndClose(uint16_t seqno);

        // Receive-side state of the ordered window (written per packet, the dispatcher
        // reads it for every category-3 packet): deliver, put aside under m_bufferSeqno, or drop.
        enum class OrderedState : uint8_t { Deliver, Buffer, Drop };

        PacketCallback m_packetCallback;
        BodyCallback m_bodyCallback;
        TransformCallback m_transformCallback;
        std::function<void(const uint8_t*, size_t)> m_worldChunkCallback;
        uint64_t m_remoteId = 0;
        bool     m_useCompression = true;
        double   m_lastReceiveTime = -1.0;

        uint16_t m_outPacketSeq = 1;   // next outgoing packet_seq
        uint16_t m_outOrderedSeqno = 0; // next ordered seqno (set at handshake)
        uint16_t m_outOrderedStart = 0; // start announced by WantsToSendOrdered
        bool     m_handshakeSent = false;
        uint32_t m_restartRng = 0;      // the original's LCG for a restarted channel's start
        // The peer NAKed our last ordered seqno: restart the channel: new start, unacked ordered
        // datagrams renumbered from it, start
        // announced again.
        void restartOrderedChannel(double now);

        uint16_t m_inOrderedSeqno = 0;        // следующий ожидаемый входящий ordered seqno
        bool     m_haveOrderedBaseline = false; // false до первого OrderedSeqno или WantsToSendOrdered
        OrderedState m_orderedState = OrderedState::Deliver;
        uint16_t m_bufferSeqno = 0;           // entry category-3 packets go to while Buffer
        // Channel open state: set by WantsToSendOrdered, cleared when we NAK; while
        // closed, categories 2 and 3 are dropped until the peer restarts the channel. Starts open
        // so a peer that never announced (not the original) is still heard.
        bool     m_orderedOpen = true;
        double   m_orderedResetAt = -1.0e9;   // last receive-window reset (30 s rule)

        double   m_staleSince = -1.0;         // first far-behind seqno (6 s NAK rule), -1 = none

        // Reliable channel: outgoing [0x01 ReliableId][packets]. Incoming ids go into the original's
        // window (case 1): 25 x 32-bit words starting at id m_reliableBase, word
        // m_reliableWord first; an id 800+ ahead slides the window 32 ids at a time. A set bit marks
        // the following category-2 packets duplicate.
        uint16_t m_outReliableId = 0;
        std::deque<std::vector<uint8_t>> m_pendingReliable;
        std::deque<std::vector<uint8_t>> m_pendingUnreliable;
        uint32_t m_reliableBits[25] = {};
        int      m_reliableWord = 0;
        int      m_reliableBase = 0;
        bool     m_reliableDup = false;


        // QoS / timeout state.
        double   m_timeout = kDefaultTimeoutSeconds;
        double   m_timeoutStart = 0.0;
        bool     m_persistent = false;
        bool     m_throttlingDisabled = false; // stored only: the native per-frame send budget is not modelled
        double   m_createdAt = 0.0;
        double   m_lastNow = 0.0;              // last clock value seen (flush paths pass none)
        double   m_srttMs = -1.0;              // smoothed RTT, -1 = no sample yet
        uint64_t m_reliableSent = 0, m_reliableResent = 0;
        std::deque<std::pair<double, size_t>> m_sentSamples, m_recvSamples;
        void noteBytes(std::deque<std::pair<double, size_t>>& q, double now, size_t n);
        [[nodiscard]] double rateKbps(const std::deque<std::pair<double, size_t>>& q, double now) const;

        std::deque<std::vector<uint8_t>> m_pendingRpc;       // RPC тела, ждущие ordered-отправки
        std::vector<Unacked> m_unacked;                      // надежные/ordered пакеты, ждущие ack
        std::vector<uint16_t> m_pendingAcks;                 // полученные packet_seq для ack
        std::unordered_map<uint16_t, OrderedEntry> m_orderedBuffer; // seqno → сырые байты RPC
        std::vector<uint16_t> m_pendingNaks;                 // seqno для CannotReceiveOrdered (NAK)
        uint32_t m_cannotRecvLogged = 0;                     // счётчик принятых NAK (rate-limit лога)
    };

}
