#include "test_main.hpp"
#include "FakeTransport.hpp"
#include "diesel/network/RpcConnection.hpp"
#include "diesel/network/WorldStream.hpp"
#include <cstdint>
#include <vector>
using network::rpc::Channel;
using network::rpc::RpcConnection;

TEST_CASE(fake_transport_records_sends) {
    FakeTransport t;
    std::vector<uint8_t> msg = {1, 2, 3, 4};
    bool ok = t.send(0xABCDEF12u, msg.data(), msg.size(), Channel::Reliable);
    CHECK(ok);
    CHECK_EQ(t.sent.size(), size_t(1));
    CHECK_EQ(t.sent[0].remoteId, uint64_t(0xABCDEF12u));
    CHECK_EQ(t.sent[0].data.size(), size_t(4));
    CHECK(t.sent[0].data == msg);
}

TEST_CASE(fake_transport_delivers_received_bytes) {
    FakeTransport t;
    uint64_t gotFrom = 0; std::vector<uint8_t> gotData;
    t.setReceiveCallback([&](uint64_t from, const uint8_t* d, size_t n) {
        gotFrom = from; gotData.assign(d, d + n);
    });
    std::vector<uint8_t> frame = {9, 8, 7};
    t.deliver(0x77ull, frame.data(), frame.size());
    CHECK_EQ(gotFrom, uint64_t(0x77));
    CHECK(gotData == frame);
}

// Regression for the off-by-2 SaveGameSegment reader bug: RpcConnection::onReceive builds its
// BitReader at payload.data()+2 (skipping the [u16 packetSeq] header), so the reader's bytePos()
// is relative to THAT base, not to payload.data(). The world-chunk callback must be handed
// payload.data() + 2 + bytePos(), not payload.data() + bytePos(). This test drives a full,
// realistically-framed datagram (the same shape RpcConnection::update/frame would produce:
// [u8 compress_flag=0][u16 packetSeq][u8 SaveGameSegment type][u16 transfer_id][u16 chunk_idx]
// [u32 total_size][data]) through the real RpcConnection::onReceive and checks that
// parseWorldChunk recovers the exact fields the send side (buildSaveGameSegment) put on the wire.
TEST_CASE(rpcconnection_onreceive_delivers_correct_savegamesegment_offset) {
    using namespace network::rpc::worldsync;

    RpcConnection conn(/*remoteId=*/1, /*useCompression=*/false);

    const uint16_t transferId = 0x1234;
    const uint16_t chunkIdx = 0x0007;
    const uint32_t totalSize = chunkIdx * 1070u + 7u; // final chunk has seven bytes
    const std::vector<uint8_t> chunkData = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03};

    // Build the sub-packet exactly as the send side does.
    auto subpacket = RpcConnection::buildSaveGameSegment(
        transferId, chunkIdx, totalSize, chunkData.data(),
        static_cast<uint32_t>(chunkData.size()));

    // Wrap it in a full datagram: [flag=0][u16 packetSeq][subpacket...].
    std::vector<uint8_t> datagram;
    datagram.push_back(0); // no compression
    const uint16_t packetSeq = 42;
    datagram.push_back(static_cast<uint8_t>(packetSeq & 0xFF));
    datagram.push_back(static_cast<uint8_t>((packetSeq >> 8) & 0xFF));
    datagram.insert(datagram.end(), subpacket.begin(), subpacket.end());

    bool gotCallback = false;
    std::vector<uint8_t> gotBytes;
    conn.setWorldChunkCallback([&](const uint8_t* data, size_t size) {
        gotCallback = true;
        gotBytes.assign(data, data + size);
    });

    // decode() is only invoked for RPC sub-types (0x04/0x05/0x06); SaveGameSegment doesn't need it.
    conn.onReceive(datagram.data(), datagram.size(),
                   [](network::rpc::BitReader&, bool) {});

    CHECK(gotCallback);
    if (!(gotCallback)) return;

    auto parsed = parseWorldChunk(gotBytes.data(), gotBytes.size());
    CHECK(parsed.has_value());
    if (!(parsed.has_value())) return;

    CHECK_EQ(parsed->transfer_id, transferId);
    CHECK_EQ(parsed->chunk_idx, chunkIdx);
    CHECK_EQ(parsed->total_size, totalSize);
    CHECK(parsed->data == chunkData);
}

// Regression for the same off-by-2 class of bug, but in the generic PacketCallback dispatch
// (RpcConnection::onReceive, the `type >= 0x07 && type <= 0x1C` block). That code computed the
// callback pointer as payload.data() + payloadOff + 1, where payloadOff = r.bytePos() is relative
// to the BitReader constructed at payload.data() + 2 (skipping the [u16 packetSeq] header) -- so
// the pointer was short by 2 bytes, same as the SaveGameSegment bug fixed above. This drives a
// full, realistically-framed datagram ([u8 compress_flag=0][u16 packetSeq][u8 UnitSpawned type]
// [u32 unit_id]) through the real RpcConnection::onReceive and checks the PacketCallback receives
// exactly the 4 raw unit_id bytes that buildUnitSpawned put on the wire (not 2 bytes into the
// packetSeq header, and not corrupted/truncated).
TEST_CASE(rpcconnection_onreceive_delivers_correct_packetcallback_offset) {
    RpcConnection conn(/*remoteId=*/1, /*useCompression=*/false);

    const uint32_t unitId = 0xAABBCCDDu;
    auto subpacket = RpcConnection::buildUnitSpawned(unitId);

    // Wrap it in a full datagram: [flag=0][u16 packetSeq][subpacket...].
    std::vector<uint8_t> datagram;
    datagram.push_back(0); // no compression
    const uint16_t packetSeq = 7;
    datagram.push_back(static_cast<uint8_t>(packetSeq & 0xFF));
    datagram.push_back(static_cast<uint8_t>((packetSeq >> 8) & 0xFF));
    datagram.insert(datagram.end(), subpacket.begin(), subpacket.end());

    bool gotCallback = false;
    network::rpc::RpcConnection::SubType gotType{};
    std::vector<uint8_t> gotBytes;
    conn.setPacketCallback([&](network::rpc::RpcConnection::SubType type, const uint8_t* data, size_t size) {
        gotCallback = true;
        gotType = type;
        gotBytes.assign(data, data + size);
    });

    conn.onReceive(datagram.data(), datagram.size(),
                   [](network::rpc::BitReader&, bool) {});

    CHECK(gotCallback);
    if (!(gotCallback)) return;

    CHECK(gotType == network::rpc::RpcConnection::SubType::UnitSpawned);
    CHECK_EQ(gotBytes.size(), size_t(4));
    if (gotBytes.size() != 4) return;

    const uint32_t gotUnitId = static_cast<uint32_t>(gotBytes[0]) |
                                (static_cast<uint32_t>(gotBytes[1]) << 8) |
                                (static_cast<uint32_t>(gotBytes[2]) << 16) |
                                (static_cast<uint32_t>(gotBytes[3]) << 24);
    CHECK_EQ(gotUnitId, unitId);
}

// ---- ordered / reliable channel, as the 3.0 dispatcher runs it ----

namespace {
    using ST = network::rpc::RpcConnection::SubType;

    std::vector<uint8_t> datagram(uint16_t packetSeq, std::initializer_list<std::vector<uint8_t>> subs) {
        std::vector<uint8_t> d = {0, static_cast<uint8_t>(packetSeq & 0xFF), static_cast<uint8_t>(packetSeq >> 8)};
        for (const auto& s : subs) d.insert(d.end(), s.begin(), s.end());
        return d;
    }
    std::vector<uint8_t> u16sub(ST t, uint16_t v) {
        return {static_cast<uint8_t>(t), static_cast<uint8_t>(v & 0xFF), static_cast<uint8_t>(v >> 8)};
    }
    // An ordered RPC carrying only its msg id (the test decoder reads just that).
    std::vector<uint8_t> rpc(uint16_t msgId) { return u16sub(ST::RpcOrdered, msgId); }

    struct Rx {
        RpcConnection conn{1, false};
        std::vector<std::pair<uint16_t, bool>> rpcs; // (msg id, dispatched)
        int segments = 0;
        void feed(const std::vector<uint8_t>& d, double now = 0.0) {
            conn.onReceive(d.data(), d.size(), [this](network::rpc::BitReader& r, bool dispatch) {
                rpcs.emplace_back(static_cast<uint16_t>(r.readBits(16)), dispatch);
            }, now);
        }
        std::vector<uint16_t> dispatched() const {
            std::vector<uint16_t> out;
            for (auto [id, d] : rpcs) if (d) out.push_back(id);
            return out;
        }
    };

    std::vector<uint8_t> segment() {
        const uint8_t bytes[3] = {1, 2, 3};
        return RpcConnection::buildSaveGameSegment(1, 0, 3, bytes, 3);
    }
}

// The 2026-10-05 live log: the host streamed the world snapshot as SaveGameSegments, each in its own
// ordered datagram. Only RPCs used to advance the window, so expected stayed behind, the next RPC was
// NAKed and set_member_ready was dropped. Every category-3 packet must consume its seqno.
TEST_CASE(ordered_window_advances_on_non_rpc_ordered_packets) {
    Rx rx;
    rx.conn.setWorldChunkCallback([&](const uint8_t*, size_t) { ++rx.segments; });
    rx.feed(datagram(1, {u16sub(ST::WantsToSendOrdered, 100)}));
    for (uint16_t s = 100; s < 143; ++s)
        rx.feed(datagram(static_cast<uint16_t>(s), {u16sub(ST::OrderedSeqno, s), segment()}));
    rx.feed(datagram(200, {u16sub(ST::OrderedSeqno, 143), rpc(14)}));
    CHECK_EQ(rx.segments, 43);
    CHECK(rx.dispatched() == std::vector<uint16_t>{14});
}

// After we NAK, the peer restarts its ordered channel with a new start; the window must follow it.
TEST_CASE(ordered_window_follows_a_restarted_channel) {
    Rx rx;
    rx.feed(datagram(1, {u16sub(ST::WantsToSendOrdered, 10)}));
    rx.feed(datagram(2, {u16sub(ST::OrderedSeqno, 50), rpc(1)}));        // far ahead: NAK, closed
    rx.feed(datagram(3, {u16sub(ST::OrderedSeqno, 10), rpc(2)}));        // channel closed: dropped
    rx.feed(datagram(4, {u16sub(ST::WantsToSendOrdered, 62929)}));
    rx.feed(datagram(5, {u16sub(ST::OrderedSeqno, 62929), rpc(3)}));
    rx.feed(datagram(6, {u16sub(ST::OrderedSeqno, 62930), rpc(4), rpc(5)}));
    CHECK(rx.dispatched() == (std::vector<uint16_t>{3, 4, 5}));
}

// A datagram ahead of the window is put aside and replayed after the one that fills the gap, which
// itself is delivered whole first (several RPCs share one OrderedSeqno).
TEST_CASE(ordered_window_replays_put_aside_datagrams_in_order) {
    Rx rx;
    rx.feed(datagram(1, {u16sub(ST::WantsToSendOrdered, 0)}));
    rx.feed(datagram(2, {u16sub(ST::OrderedSeqno, 1), rpc(20), rpc(21)}));
    rx.feed(datagram(3, {u16sub(ST::OrderedSeqno, 0), rpc(10), rpc(11)}));
    rx.feed(datagram(4, {u16sub(ST::OrderedSeqno, 0), rpc(10), rpc(11)})); // retransmit: dropped
    CHECK(rx.dispatched() == (std::vector<uint16_t>{10, 11, 20, 21}));
}

// Category 2 is deduplicated by ReliableId: a retransmitted SaveGameReceived is delivered once.
TEST_CASE(reliable_channel_drops_duplicate_ids) {
    Rx rx;
    int received = 0;
    rx.conn.setPacketCallback([&](ST t, const uint8_t*, size_t) { if (t == ST::SaveGameReceived) ++received; });
    rx.feed(datagram(1, {u16sub(ST::WantsToSendOrdered, 0)}));
    const auto sgr = RpcConnection::buildSaveGameReceived();
    rx.feed(datagram(2, {u16sub(ST::ReliableId, 7), sgr}));
    rx.feed(datagram(3, {u16sub(ST::ReliableId, 7), sgr}));
    rx.feed(datagram(4, {u16sub(ST::ReliableId, 8), sgr}));
    CHECK_EQ(received, 2);
}

// We send SaveGameReceived the way the original does: on the reliable channel, under a ReliableId.
TEST_CASE(save_game_received_goes_out_on_the_reliable_channel) {
    RpcConnection conn(1, false);
    conn.queueSubpacket(RpcConnection::buildSaveGameReceived());
    std::vector<std::vector<uint8_t>> sent;
    conn.update([&](const std::vector<uint8_t>& f) { sent.push_back(f); return true; }, 0.0);
    bool found = false;
    for (const auto& f : sent) // [flag][u16 pkt seq][0x01][u16 id][0x17]
        if (f.size() == 7 && f[3] == static_cast<uint8_t>(ST::ReliableId)
            && f[6] == static_cast<uint8_t>(ST::SaveGameReceived))
            found = true;
    CHECK(found);
}

// Far-behind ordered datagrams mean the peer moved to a channel we lost: after 6 s of them the
// original NAKs (6.0 s timeout) so the peer restarts it.
TEST_CASE(ordered_window_naks_a_lost_channel_after_six_seconds) {
    Rx rx;
    rx.feed(datagram(1, {u16sub(ST::WantsToSendOrdered, 1000)}), 0.0);
    std::vector<std::vector<uint8_t>> sent;
    auto send = [&](const std::vector<uint8_t>& f) { sent.push_back(f); return true; };
    rx.feed(datagram(2, {u16sub(ST::OrderedSeqno, 500), rpc(1)}), 1.0);
    rx.conn.update(send, 1.0);
    auto hasNak = [&] {
        for (const auto& f : sent)
            for (size_t i = 3; i + 2 < f.size(); ++i)
                if (f[i] == static_cast<uint8_t>(ST::CannotReceiveOrdered)) return true;
        return false;
    };
    CHECK(!hasNak());
    rx.feed(datagram(3, {u16sub(ST::OrderedSeqno, 501), rpc(2)}), 7.5);
    rx.conn.update(send, 7.5);
    CHECK(hasNak());
    CHECK(rx.dispatched().empty());
}

// Unsigned u16 compares: across the 65535 -> 0 wrap an in-order stream still flows.
TEST_CASE(ordered_window_crosses_the_u16_wrap_in_order) {
    Rx rx;
    rx.feed(datagram(1, {u16sub(ST::WantsToSendOrdered, 65534)}));
    rx.feed(datagram(2, {u16sub(ST::OrderedSeqno, 65534), rpc(1)}));
    rx.feed(datagram(3, {u16sub(ST::OrderedSeqno, 65535), rpc(2)}));
    rx.feed(datagram(4, {u16sub(ST::OrderedSeqno, 0), rpc(3)}));
    CHECK(rx.dispatched() == (std::vector<uint16_t>{1, 2, 3}));
}

// The peer NAKs our last ordered seqno: restart the channel as the original sender does
// announce a new start, then resend the unacked datagrams renumbered from it.
TEST_CASE(nak_of_our_last_seqno_restarts_the_ordered_channel) {
    RpcConnection conn(1, false);
    std::vector<std::vector<uint8_t>> sent;
    auto send = [&](const std::vector<uint8_t>& f) { sent.push_back(f); return true; };
    conn.queueRpc({0x33, 0x00});
    conn.update(send, 0.0);                       // WantsToSendOrdered(0) + ordered seqno 0
    sent.clear();
    const auto nak = datagram(9, {u16sub(ST::CannotReceiveOrdered, 0)});
    conn.onReceive(nak.data(), nak.size(), [](network::rpc::BitReader&, bool) {}, 1.0);
    conn.update(send, 1.0);
    size_t w = 0; // our ack of the NAK datagram goes first
    while (w < sent.size() && !(sent[w].size() >= 6 && sent[w][3] == static_cast<uint8_t>(ST::WantsToSendOrdered)))
        ++w;
    CHECK(w < sent.size());
    if (w >= sent.size()) return;
    const uint16_t start = static_cast<uint16_t>(sent[w][4] | (sent[w][5] << 8));
    bool resent = false;
    for (size_t i = w + 1; i < sent.size(); ++i)
        if (sent[i].size() >= 9 && sent[i][3] == static_cast<uint8_t>(ST::OrderedSeqno)
            && static_cast<uint16_t>(sent[i][4] | (sent[i][5] << 8)) == start
            && sent[i][6] == static_cast<uint8_t>(ST::RpcOrdered))
            resent = true;
    CHECK(resent);
}
