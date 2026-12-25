// Connection timeouts (conn+132), persistence, timeout sweep, throttle flag
// and qos measurements with an injected clock.
#include "test_main.hpp"
#include "FakeTransport.hpp"
#include "diesel/network/RpcManager.hpp"
#include "diesel/network/RpcConnection.hpp"

#include <cmath>
#include <memory>
#include <vector>

using namespace network::rpc;

namespace {
    double g_clock = 100.0;

    RpcManager& qosSetup(FakeTransport*& out) {
        auto& m = RpcManager::instance();
        m.setSendCallback({});
        m.reset(); m.clearReceivers();
        auto t = std::make_unique<FakeTransport>(); out = t.get();
        m.setTransport(std::move(t));
        m.setUseCompression(false);
        g_clock = 100.0;
        m.setClock([] { return g_clock; });
        m.update();
        return m;
    }
    void qosTeardown(RpcManager& m) {
        m.reset(); m.update();
        m.setClock({});
    }
    bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

    // [flag 0][u16 packet_seq][0x00 Acknowledge][u16 acked]
    std::vector<uint8_t> ackDatagram(uint16_t acked) {
        return {0, 0x34, 0x12, 0x00, static_cast<uint8_t>(acked & 0xFF), static_cast<uint8_t>(acked >> 8)};
    }
    // packet_seq of the LAST frame carrying an OrderedSeqno (0x02) sub-packet.
    bool lastOrderedFrameSeq(const FakeTransport& t, uint16_t& seq) {
        bool found = false;
        for (const auto& s : t.sent)
            if (s.data.size() >= 4 && s.data[0] == 0 && s.data[3] == 0x02) {
                seq = static_cast<uint16_t>(s.data[1] | (s.data[2] << 8));
                found = true;
            }
        return found;
    }
}

TEST_CASE(qos_default_timeout_is_3000_seconds) {
    FakeTransport* t; auto& m = qosSetup(t);
    m.handshake(111);
    const auto range = m.timeoutRange({111});
    CHECK_EQ(range.first, 3000.0);
    CHECK_EQ(range.second, 3000.0);
    qosTeardown(m);
}

TEST_CASE(qos_set_timeout_and_timeout_returns_min_and_max) {
    FakeTransport* t; auto& m = qosSetup(t);
    m.handshake(111); m.handshake(222);
    m.setTimeout(111, 10); m.setTimeout(222, 50);
    const auto range = m.timeoutRange({111, 222});
    CHECK_EQ(range.first, 10.0);
    CHECK_EQ(range.second, 50.0);
    CHECK_EQ(m.timeoutRange({222}).first, 50.0);
    // No connection among the addresses -> 0, 0.
    const auto none = m.timeoutRange({999});
    CHECK_EQ(none.first, 0.0); CHECK_EQ(none.second, 0.0);
    qosTeardown(m);
}

TEST_CASE(qos_set_timeout_find_or_creates_the_connection) {
    FakeTransport* t; auto& m = qosSetup(t);
    CHECK(!m.hasConnection(555));
    m.setTimeout(555, 7);
    CHECK(m.hasConnection(555));
    CHECK_EQ(m.timeoutRange({555}).first, 7.0);
    qosTeardown(m);
}

TEST_CASE(qos_reset_all_timeouts_sets_every_connection) {
    FakeTransport* t; auto& m = qosSetup(t);
    m.handshake(111); m.handshake(222);
    m.setTimeout(111, 10);
    m.resetAllTimeouts(42);
    const auto range = m.timeoutRange({111, 222});
    CHECK_EQ(range.first, 42.0); CHECK_EQ(range.second, 42.0);
    qosTeardown(m);
}

TEST_CASE(qos_sweep_removes_silent_non_persistent_connections) {
    FakeTransport* t; auto& m = qosSetup(t);
    m.handshake(111); m.handshake(222); m.handshake(333);
    m.setTimeout(111, 5); m.setTimeout(222, 5); m.setTimeout(333, 5);
    m.setConnectionPersistent(222, true);
    g_clock = 103; m.update();
    CHECK(m.hasConnection(111)); CHECK(m.hasConnection(222)); CHECK(m.hasConnection(333));
    // 333 hears from the peer, which resets its silence.
    g_clock = 106;
    const auto hello = ackDatagram(0);
    t->deliver(333, hello.data(), hello.size());
    g_clock = 110; m.update();
    CHECK(!m.hasConnection(111));   // silent 10 s > 5 s, not persistent -> removed
    CHECK(m.hasConnection(222));    // persistent -> kept
    CHECK(m.hasConnection(333));    // silent only 4 s
    qosTeardown(m);
}

TEST_CASE(qos_default_timeout_does_not_sweep_in_normal_time) {
    FakeTransport* t; auto& m = qosSetup(t);
    m.handshake(111);
    g_clock = 100 + 2999; m.update();
    CHECK(m.hasConnection(111));
    g_clock = 100 + 3001; m.update();
    CHECK(!m.hasConnection(111));
    qosTeardown(m);
}

TEST_CASE(qos_set_connection_persistent_is_find_only_and_readable) {
    FakeTransport* t; auto& m = qosSetup(t);
    m.setConnectionPersistent(777, true);
    CHECK(!m.hasConnection(777));
    m.handshake(111);
    CHECK(!m.connectionPersistent(111));
    m.setConnectionPersistent(111, true);
    CHECK(m.connectionPersistent(111));
    m.setConnectionPersistent(111, false);
    CHECK(!m.connectionPersistent(111));
    qosTeardown(m);
}

TEST_CASE(qos_throttling_disabled_flag_is_stored) {
    FakeTransport* t; auto& m = qosSetup(t);
    CHECK(!m.throttlingDisabled(111));
    m.setThrottlingDisabled(111, true);          // find-or-create like the native setter
    CHECK(m.hasConnection(111));
    CHECK(m.throttlingDisabled(111));
    m.setThrottlingDisabled(111, false);
    CHECK(!m.throttlingDisabled(111));
    qosTeardown(m);
}

TEST_CASE(qos_ping_is_rtt_of_reliable_send_and_ack) {
    FakeTransport* t; auto& m = qosSetup(t);
    m.handshake(111);
    CHECK_EQ(m.qos(111).pingMs, 0.0);            // no sample yet
    m.sendSubpacket(111, RpcConnection::buildDebugString("hi")); // ordered (category 3)
    CHECK_EQ(m.qos(111).pending, size_t(1));
    g_clock = 200.0; m.update();
    uint16_t seq = 0;
    CHECK(lastOrderedFrameSeq(*t, seq));
    CHECK_EQ(m.qos(111).unacknowledged, size_t(1));
    CHECK_EQ(m.qos(111).pending, size_t(0));
    g_clock = 200.080;
    const auto ack = ackDatagram(seq);
    t->deliver(111, ack.data(), ack.size());
    const auto q = m.qos(111);
    CHECK(near(q.pingMs, 80.0, 0.5));
    CHECK_EQ(q.unacknowledged, size_t(0));
    CHECK(near(m.pingMs(111), 80.0, 0.5));
    // A second sample is smoothed (srtt = 7/8 srtt + 1/8 sample).
    m.sendSubpacket(111, RpcConnection::buildDebugString("again"));
    g_clock = 201.0; m.update();
    uint16_t seq2 = 0;
    CHECK(lastOrderedFrameSeq(*t, seq2));
    CHECK(seq2 != seq);
    g_clock = 201.160;
    const auto ack2 = ackDatagram(seq2);
    t->deliver(111, ack2.data(), ack2.size());
    CHECK(near(m.qos(111).pingMs, 0.875 * 80.0 + 0.125 * 160.0, 0.5));
    qosTeardown(m);
}

TEST_CASE(qos_resent_datagram_counts_as_packet_loss_and_ack_of_resend_times_from_resend) {
    FakeTransport* t; auto& m = qosSetup(t);
    m.handshake(111);
    m.sendSubpacket(111, RpcConnection::buildDebugString("x"));
    g_clock = 300.0; m.update();
    CHECK_EQ(m.qos(111).packetLoss, 0.0);
    g_clock = 300.6; m.update();                 // > 0.5 s without ack -> resend with a fresh packet_seq
    const auto q = m.qos(111);
    CHECK(q.packetLoss > 0.0 && q.packetLoss <= 100.0);
    CHECK_EQ(q.unacknowledged, size_t(1));
    uint16_t last = 0;
    CHECK(lastOrderedFrameSeq(*t, last));
    g_clock = 300.65;
    const auto ack = ackDatagram(last);
    t->deliver(111, ack.data(), ack.size());
    CHECK(near(m.qos(111).pingMs, 50.0, 0.5));   // measured from the resend, not the first send
    qosTeardown(m);
}

TEST_CASE(qos_kbps_counters_use_a_sliding_window) {
    FakeTransport* t; auto& m = qosSetup(t);
    g_clock = 400.0;
    m.handshake(111);
    std::vector<uint8_t> junk(1250, 0);          // 10 kbit received
    t->deliver(111, junk.data(), junk.size());
    m.sendSubpacket(111, RpcConnection::buildDebugString("hello world"));
    m.update();
    auto q = m.qos(111);
    CHECK(near(q.downKbps, 10.0, 0.01));
    CHECK(q.upKbps > 0.0);
    // Inside the window the rate persists.
    g_clock = 402.0;
    q = m.qos(111);
    CHECK(q.downKbps > 0.0);
    // Past the window everything has slid out.
    g_clock = 400.0 + RpcConnection::kRateWindowSeconds + 1.0;
    q = m.qos(111);
    CHECK_EQ(q.downKbps, 0.0);
    CHECK_EQ(q.upKbps, 0.0);
    qosTeardown(m);
}

TEST_CASE(qos_table_fields_sane_for_unknown_and_known_peer) {
    FakeTransport* t; auto& m = qosSetup(t);
    auto q = m.qos(999);                          // unknown peer: all zero
    CHECK_EQ(q.pingMs, 0.0); CHECK_EQ(q.downKbps, 0.0); CHECK_EQ(q.upKbps, 0.0);
    CHECK_EQ(q.packetLoss, 0.0); CHECK_EQ(q.fps, 0.0);
    CHECK_EQ(q.unacknowledged, size_t(0)); CHECK_EQ(q.pending, size_t(0));
    CHECK(!m.hasConnection(999));                 // qos does not create connections here
    m.handshake(111);
    q = m.qos(111);
    CHECK(q.pingMs >= 0.0 && q.downKbps >= 0.0 && q.upKbps >= 0.0);
    CHECK(q.packetLoss >= 0.0 && q.packetLoss <= 100.0);
    CHECK(q.window > 0);
    m.setFpsProvider([] { return 60.0; });
    CHECK_EQ(m.qos(111).fps, 60.0);
    m.setFpsProvider({});
    qosTeardown(m);
}
