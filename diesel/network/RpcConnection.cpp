#include "RpcConnection.hpp"
#include "RpcRegistry.hpp"
#include "Quantization.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace network::rpc {

    // -------------------------------------------------------------------------- //
    // Wire-type reference (the reader) //
    // A tagged union: //
    // tag 0 → [unit_id: W bits] //
    // tag 1 → [global GameObject slot/key id: W bits] //
    // tag 2 → [world_object_index: W bits] //
    // Tag width = q.type_tag_bits bits. //
    static void readWireTypeRef(BitReader& r, const SyncQuantization& q) {
        const uint64_t tag = q.type_tag_base + r.readBits(q.type_tag_bits);
        if (tag == 0) {
            r.readBits(q.unit_id_bits);
        } else if (tag == 1) {
            r.readBits(q.idstr64_bits);
        } else if (tag == 2) {
            r.readBits(q.world_obj_bits);
        }
    }

    // Value-returning decoders (for delivering transforms to the app). Mirror the reader (pos)
    // and the reader (quaternion: implicit largest component = sqrt(1 - Σ others²)).
    static float readPosFloatV(BitReader& r, const SyncQuantization& q) {
        return static_cast<float>(
            (static_cast<double>(q.pos_float_base) + r.readBits(q.pos_float_bits)) * q.pos_float_step
            + q.pos_float_min);
    }
    static void readQuatV(BitReader& r, const SyncQuantization& q, float out[4]) {
        const int largest = static_cast<int>(r.readBits(q.rot_tag_bits)) & 3;
        double sum = 0.0;
        for (int i = 0; i < 4; ++i) {
            if (i == largest) continue;
            out[i] = static_cast<float>(static_cast<double>(r.readBits(q.rot_comp_bits)) * q.rot_comp_step
                                        + q.rot_comp_min);
            sum += static_cast<double>(out[i]) * out[i];
        }
        out[largest] = static_cast<float>(std::sqrt((std::max)(0.0, 1.0 - sum)));
    }

    // -------------------------------------------------------------------------- //

    static void putU16(std::vector<uint8_t>& v, uint16_t x) {
        v.push_back(static_cast<uint8_t>(x & 0xFF));
        v.push_back(static_cast<uint8_t>(x >> 8));
    }

    std::vector<uint8_t> RpcConnection::frame(const std::vector<uint8_t>& inner) const {
        std::vector<uint8_t> out;
        if (m_useCompression) {
            auto z = zlibDeflate(inner);
            if (!z.empty() && z.size() < inner.size()) {
                out.reserve(z.size() + 1);
                out.push_back(1);
                out.insert(out.end(), z.begin(), z.end());
                return out;
            }
        }
        out.reserve(inner.size() + 1);
        out.push_back(0);
        out.insert(out.end(), inner.begin(), inner.end());
        return out;
    }

    // m_pendingRpc holds full *inner* ordered sub-packets (each begins with its SubType byte);
    // update/flush wrap them as [0x02 OrderedSeqno][u16 seqno] + inner. An RPC's inner is
    // [0x06 RpcOrdered][u16 msg_id][params]; a spawn/despawn inner is its built sub-packet.
    void RpcConnection::queueRpc(std::vector<uint8_t> body, Channel channel) {
        std::vector<uint8_t> inner;
        inner.reserve(body.size() + 1);
        inner.push_back(static_cast<uint8_t>(channel == Channel::Unreliable ? SubType::RpcUnreliable
                                            : channel == Channel::Reliable ? SubType::RpcReliable
                                            : SubType::RpcOrdered));
        inner.insert(inner.end(), body.begin(), body.end());
        if (channel == Channel::Unreliable) m_pendingUnreliable.push_back(std::move(inner));
        else if (channel == Channel::Reliable) m_pendingReliable.push_back(std::move(inner));
        else m_pendingRpc.push_back(std::move(inner));
    }

    // Queue a pre-built sub-packet (e.g. buildSpawnUnit/buildUnspawnUnit — already carries its
    // type byte) onto the same ordered channel, preserving order relative to queued RPCs so a
    // SpawnUnit is delivered before any RPC that references the new unit.
    void RpcConnection::queueSubpacket(std::vector<uint8_t> payload) {
        if (payload.empty()) return;
        if (!payload.empty() && categoryOf(payload[0]) == 2)
            m_pendingReliable.push_back(std::move(payload));
        else
            m_pendingRpc.push_back(std::move(payload));
    }

    int RpcConnection::categoryOf(uint8_t type) {
        switch (static_cast<SubType>(type)) {
            case SubType::DebugString:
            case SubType::RpcOrdered:
            case SubType::SpawnUnit:
            case SubType::UnspawnUnit:
            case SubType::ClientSpawnUnit:
            case SubType::AssignClientUnitId:
            case SubType::SaveGameSegment:
            case SubType::ClientUnspawnUnit:
            case SubType::SpawnUnitOnClient:
            case SubType::SteamVoice:
            case SubType::UnspawnUnitFreeAssets:
            case SubType::ClientUnspawnUnitFreeAssets:
                return 3;
            case SubType::RpcReliable:
            case SubType::SaveGameReceived:
            case SubType::UnitSpawned:
                return 2;
            case SubType::WantsToSendOrdered:
            case SubType::CannotReceiveOrdered:
                return 1;
            default:
                return 0;
        }
    }

    std::unordered_map<std::string, size_t> RpcConnection::sendStatus() const {
        std::unordered_map<std::string, size_t> counts;
        auto count = [&](const std::vector<uint8_t>& bytes) {
            size_t off = 0;
            if (bytes.size() >= 3 && (bytes[0] == 1 || bytes[0] == 2)) off = 3;
            if (bytes.size() <= off) return;
            const int category = categoryOf(bytes[off]);
            ++counts[category == 3 ? "ordered" : category == 2 ? "reliable" : "unreliable"];
        };
        for (const auto& p : m_pendingRpc) count(p);
        for (const auto& p : m_pendingReliable) count(p);
        for (const auto& p : m_pendingUnreliable) count(p);
        for (const auto& p : m_unacked) count(p.frame);
        return counts;
    }

    // Timed-out predicate: reliable/ordered data still waiting past timeout + start, or nothing
    // received from the peer for longer than the timeout.
    bool RpcConnection::timedOut(double now) const {
        const bool queued = !m_unacked.empty() || !m_pendingRpc.empty() || !m_pendingReliable.empty();
        if (now > m_timeout + m_timeoutStart && queued) return true;
        return receiveSilentTime(now) > m_timeout;
    }

    void RpcConnection::noteBytes(std::deque<std::pair<double, size_t>>& q, double now, size_t n) {
        q.emplace_back(now, n);
        while (!q.empty() && q.front().first <= now - kRateWindowSeconds) q.pop_front();
    }

    // bytes over the sliding window -> kbit/s (native t+184 / t+224 are bytes/s, scaled by 0.008).
    // The span is the window length, shortened (floor 1 s) while the connection is younger than it.
    double RpcConnection::rateKbps(const std::deque<std::pair<double, size_t>>& q, double now) const {
        size_t bytes = 0;
        for (const auto& [t, n] : q) if (t > now - kRateWindowSeconds) bytes += n;
        const double span = std::clamp(now - m_createdAt, 1.0, kRateWindowSeconds);
        return static_cast<double>(bytes) * 8.0 / 1000.0 / span;
    }

    RpcConnection::QosStats RpcConnection::qosStats(double now) const {
        QosStats q;
        q.downKbps = rateKbps(m_recvSamples, now);
        q.upKbps = rateKbps(m_sentSamples, now);
        q.pingMs = m_srttMs < 0.0 ? 0.0 : m_srttMs;
        q.packetLoss = m_reliableSent == 0 ? 0.0
            : 100.0 * static_cast<double>(m_reliableResent) / static_cast<double>(m_reliableSent);
        q.fps = 0.0; // ASSUMPTION: native t+304 source unknown; the manager overlays the engine fps
        q.unacknowledged = m_unacked.size();
        q.pending = m_pendingRpc.size() + m_pendingReliable.size() + m_pendingUnreliable.size();
        return q;
    }

    void RpcConnection::flushQueuedRpc(const SendFn& send) {
        while (!m_pendingUnreliable.empty()) {
            auto sub = std::move(m_pendingUnreliable.front());
            m_pendingUnreliable.pop_front();
            sendFramed(send, std::move(sub), false, 0.0);
        }
        while (!m_pendingReliable.empty()) {
            std::vector<uint8_t> sub;
            sub.push_back(static_cast<uint8_t>(SubType::ReliableId));
            putU16(sub, m_outReliableId++);
            sub.insert(sub.end(), m_pendingReliable.front().begin(), m_pendingReliable.front().end());
            m_pendingReliable.pop_front();
            sendFramed(send, std::move(sub), true, 0.0);
        }
        while (!m_pendingRpc.empty()) {
            std::vector<uint8_t> inner = std::move(m_pendingRpc.front());
            m_pendingRpc.pop_front();
            std::vector<uint8_t> sub;
            sub.push_back(static_cast<uint8_t>(SubType::OrderedSeqno));
            putU16(sub, m_outOrderedSeqno++);
            sub.insert(sub.end(), inner.begin(), inner.end());
            static constexpr double kDontCare = 0.0;
            sendFramed(send, std::move(sub), true, kDontCare);
        }
    }

    void RpcConnection::sendFramed(const SendFn& send, std::vector<uint8_t> inner, bool reliable, double now) {
        std::vector<uint8_t> withSeq;
        const uint16_t pktSeq = m_outPacketSeq++;
        putU16(withSeq, pktSeq);
        withSeq.insert(withSeq.end(), inner.begin(), inner.end());
        const auto framed = frame(withSeq);
        const double stamp = now > 0.0 ? now : m_lastNow; // flush paths pass no clock
        noteBytes(m_sentSamples, stamp, framed.size());
        send(framed);
        if (reliable) {
            ++m_reliableSent;
            m_unacked.push_back({pktSeq, std::move(inner), now, now > 0.0});
        }
    }

    // ======================================================================== //
    // Phase 3 — build methods for byte-copied sub-packet types //
    // ======================================================================== //

    static void appendType(std::vector<uint8_t>& out, RpcConnection::SubType t) {
        out.push_back(static_cast<uint8_t>(t));
    }

    std::vector<uint8_t> RpcConnection::buildDebugString(const std::string& s) {
        const auto len = static_cast<uint8_t>(std::min<size_t>(s.size(), 255));
        std::vector<uint8_t> out;
        appendType(out, SubType::DebugString);
        out.push_back(len);
        out.insert(out.end(), s.data(), s.data() + len);
        return out;
    }

    static void putU32(std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    }
    static void putU64(std::vector<uint8_t>& out, uint64_t v) {
        for (int i = 0; i < 8; ++i) { out.push_back(static_cast<uint8_t>(v & 0xFF)); v >>= 8; }
    }

    std::vector<uint8_t> RpcConnection::buildSpawnUnit(
        uint64_t nameHash, uint32_t a, uint32_t b, uint32_t c,
        uint32_t d, uint32_t e, uint32_t f, uint32_t g, uint16_t unitId, SubType type)
    {
        std::vector<uint8_t> out;
        appendType(out, type);
        putU64(out, nameHash);
        putU32(out, a); putU32(out, b); putU32(out, c);
        putU32(out, d); putU32(out, e); putU32(out, f); putU32(out, g);
        putU16(out, unitId);
        return out;
    }

    std::vector<uint8_t> RpcConnection::buildUnspawnUnit(uint16_t unitId) {
        std::vector<uint8_t> out;
        appendType(out, SubType::UnspawnUnit);
        putU16(out, unitId);
        return out;
    }

    std::vector<uint8_t> RpcConnection::buildAssignClientUnitId(uint16_t clientLocalId, uint16_t netId) {
        std::vector<uint8_t> out;
        appendType(out, SubType::AssignClientUnitId);
        putU16(out, clientLocalId);
        putU16(out, netId);
        return out;
    }

    std::vector<uint8_t> RpcConnection::buildUnitSpawned(uint32_t unitId) {
        std::vector<uint8_t> out;
        appendType(out, SubType::UnitSpawned);
        out.push_back(static_cast<uint8_t>(unitId & 0xFF));
        out.push_back(static_cast<uint8_t>((unitId >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>((unitId >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((unitId >> 24) & 0xFF));
        return out;
    }

    std::vector<uint8_t> RpcConnection::buildSaveGameReceived() {
        std::vector<uint8_t> out;
        appendType(out, SubType::SaveGameReceived);
        return out;
    }

    std::vector<uint8_t> RpcConnection::buildSteamVoice(const void* data, uint16_t len) {
        std::vector<uint8_t> out;
        appendType(out, SubType::SteamVoice);
        putU16(out, len);
        const auto* bytes = static_cast<const uint8_t*>(data);
        out.insert(out.end(), bytes, bytes + len);
        return out;
    }

    std::vector<uint8_t> RpcConnection::buildForward(uint8_t toPeer, uint8_t fromPeer,
                                                      const void* data, uint16_t len)
    {
        std::vector<uint8_t> out;
        appendType(out, SubType::Forward);
        out.push_back(toPeer);
        out.push_back(fromPeer);
        putU16(out, len);
        const auto* bytes = static_cast<const uint8_t*>(data);
        out.insert(out.end(), bytes, bytes + len);
        return out;
    }

    std::vector<uint8_t> RpcConnection::buildSaveGameSegment(
        uint16_t segId, uint16_t segIdx, uint32_t segSize,
        const void* data, uint32_t dataLen)
    {
        std::vector<uint8_t> out;
        appendType(out, SubType::SaveGameSegment);
        putU16(out, segId);
        putU16(out, segIdx);
        out.push_back(static_cast<uint8_t>(segSize & 0xFF));
        out.push_back(static_cast<uint8_t>((segSize >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>((segSize >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((segSize >> 24) & 0xFF));
        const auto* bytes = static_cast<const uint8_t*>(data);
        out.insert(out.end(), bytes, bytes + dataLen);
        return out;
    }

    // ======================================================================== //
    // Phase 3 — bit-packed types with quantization (write side) //
    // ======================================================================== //

    // Write a quantized position float: (v - min) / step → bits
    static void writePositionFloat(BitWriter& w, float v, const SyncQuantization& q) {
        if (q.pos_float_bits <= 0) return;
        v = std::clamp(v, -100000.f, 100000.f); // Body/GameObject semantic clamp before descriptor clamp
        w.writeBits(quantizeFloat32(v, q.pos_float_min, q.pos_float_max, q.pos_float_step,
                                   static_cast<int64_t>(q.pos_float_base), q.pos_float_bits), q.pos_float_bits);
    }

    static void writeRotation(BitWriter& w, const SyncQuantization& q) {
        // Identity's implicit largest component is w; explicit zero is a quantized value.
        w.writeBits(3, q.rot_tag_bits);
        const auto zero = quantizeFloat32(0, q.rot_comp_min, q.rot_comp_max, q.rot_comp_step, 0, q.rot_comp_bits);
        for (int i = 0; i < 3; ++i)
            w.writeBits(zero, q.rot_comp_bits);
    }

    // Write count as (value - base) in `bits` bits. When bits == 0 the count is implicit
    // (always `base`) and nothing is written — must match reader's readBits(0) → 0.
    static void writeCount(BitWriter& w, int value, int base, int bits) {
        if (bits <= 0) return;         // implicit count (always = base)
        const int delta = value - base;
        w.writeBits(static_cast<uint32_t>(std::max(0, delta)), bits);
    }
    static void writeUnitId(BitWriter& w, uint16_t uid, int base, int bits) {
        if (bits <= 0) return;         // implicit unit_id (always = base)
        const int delta = static_cast<int>(uid) - base;
        w.writeBits(static_cast<uint32_t>(std::max(0, delta)), bits);
    }

    std::vector<uint8_t> RpcConnection::buildBodyPacket(
        const uint16_t* unitIds, const float* posX, const float* posY, const float* posZ,
        int count)
    {
        const auto& q = RpcRegistry::instance().sync;
        if (count <= 0 || !unitIds || !posX || !posY || !posZ) return {};
        BitWriter w;
        const int n = std::min(count, q.body_cnt_max);
        writeCount(w, n, q.body_cnt_base, q.body_cnt_bits);
        for (int i = 0; i < n; ++i) {
            writeUnitId(w, unitIds[i], q.unit_id_base, q.unit_id_bits);
            writeCount(w, 1, q.body_subcnt_base, q.body_subcnt_bits);
            writeCount(w, 0, q.unit_extra_base, q.unit_extra_bits); // root body
            writePositionFloat(w, posX[i], q);
            writePositionFloat(w, posY[i], q);
            writePositionFloat(w, posZ[i], q);
            writeRotation(w, q);
            const auto linearZero = static_cast<uint32_t>(std::llround(-q.body_velA_min / q.body_velA_step) - q.body_velA_base);
            const auto angularZero = static_cast<uint32_t>(std::llround(-q.body_velB_min / q.body_velB_step) - q.body_velB_base);
            for (int k = 0; k < 3; ++k) w.writeBits(linearZero, q.body_velA_bits);
            for (int k = 0; k < 3; ++k) w.writeBits(angularZero, q.body_velB_bits);
        }
        auto raw = w.bytes();
        std::vector<uint8_t> out;
        appendType(out, SubType::Body);
        out.insert(out.end(), raw.begin(), raw.end());
        return out;
    }

    std::vector<uint8_t> RpcConnection::buildUnitPacket(
        const uint16_t* unitIds,
        const float* posX, const float* posY, const float* posZ,
        int count)
    {
        const auto& q = RpcRegistry::instance().sync;
        if (count <= 0 || !unitIds || !posX || !posY || !posZ) return {};
        BitWriter w;
        const int n = std::min(count, q.unit_cnt_max);
        writeCount(w, n, q.unit_cnt_base, q.unit_cnt_bits);
        for (int i = 0; i < n; ++i) {
            writeUnitId(w, unitIds[i], q.unit_id_base, q.unit_id_bits);
            writePositionFloat(w, posX[i], q);
            writePositionFloat(w, posY[i], q);
            writePositionFloat(w, posZ[i], q);
            writeRotation(w, q);
        }
        auto raw = w.bytes();
        std::vector<uint8_t> out;
        appendType(out, SubType::Unit);
        out.insert(out.end(), raw.begin(), raw.end());
        return out;
    }

    std::vector<uint8_t> RpcConnection::buildUnitPositionPacket(
        const uint16_t* unitIds,
        const float* posX, const float* posY, const float* posZ,
        int count)
    {
        const auto& q = RpcRegistry::instance().sync;
        if (count <= 0 || !unitIds || !posX || !posY || !posZ) return {};
        BitWriter w;
        const int n = std::min(count, q.pos_cnt_max);
        writeCount(w, n, q.pos_cnt_base, q.pos_cnt_bits);
        for (int i = 0; i < n; ++i) {
            writeUnitId(w, unitIds[i], q.unit_id_base, q.unit_id_bits);
            writePositionFloat(w, posX[i], q);
            writePositionFloat(w, posY[i], q);
            writePositionFloat(w, posZ[i], q);
        }
        auto raw = w.bytes();
        std::vector<uint8_t> out;
        appendType(out, SubType::UnitPosition);
        out.insert(out.end(), raw.begin(), raw.end());
        return out;
    }

    // ======================================================================== //

    void RpcConnection::update(const SendFn& send, double now, const SendFn& sendUnreliable) {
        if (now > 0.0) m_lastNow = now;
        while (!m_pendingUnreliable.empty()) {
            auto sub = std::move(m_pendingUnreliable.front());
            m_pendingUnreliable.pop_front();
            sendFramed(sendUnreliable ? sendUnreliable : send, std::move(sub), false, now);
        }
        // 0) Send pending ACKs — host needs them to establish the ordered channel.
        if (!m_pendingAcks.empty()) {
            std::vector<uint8_t> sub;
            for (uint16_t ack : m_pendingAcks) {
                sub.push_back(static_cast<uint8_t>(SubType::Acknowledge));
                putU16(sub, ack);
            }
            m_pendingAcks.clear();
            // ACKs are fire-and-forget (the engine never retransmits or acknowledges an Acknowledge):
            // sending them as non-reliable keeps them out of m_unacked, which would otherwise grow
            // forever because the peer never acks our ack-only datagrams.
            sendFramed(send, std::move(sub), false, now);
        }

        // 1) Handshake: announce our ordered channel start seqno. Sent NON-reliable at the app
        // layer (i.e. NOT placed in m_unacked for retransmit): the transport already sends every
        // frame over Steam's reliable+ordered P2P channel, so delivery is guaranteed once anyway.
        // App-level retransmits of WantsToSendOrdered are actively harmful — unlike ordered RPCs
        // (which the peer dedups by seqno), the peer RE-APPLIES each WantsToSendOrdered, resetting
        // its receive window's expected seqno back to `start`. During the slow initial P2P session
        // setup our 0.5s retransmit fired ~12 times, repeatedly resetting the host's window so it
        // stuck at expected=1 and NAK'd (CannotReceiveOrdered) everything past it. Send it once.
        if (!m_handshakeSent) {
            m_handshakeSent = true;
            std::printf("[rpc] SEND WantsToSendOrdered start=%u pktseq=%u to %llu\n",
                        m_outOrderedStart, m_outPacketSeq, (unsigned long long)m_remoteId);
            std::vector<uint8_t> sub;
            sub.push_back(static_cast<uint8_t>(SubType::WantsToSendOrdered));
            putU16(sub, m_outOrderedStart);
            sendFramed(send, std::move(sub), false, now);
        }

        // 2) Retransmit (before anything new, so a restarted channel's renumbered datagrams keep
        // their place ahead of fresh ones) reliable sub-packets the peer hasn't acked in time. The Steam
        // reliable channel normally delivers in order, but a transient P2P session hiccup can drop
        // the early ordered packets (WantsToSendOrdered / first RPCs), leaving the peer's receive
        // window stuck so it NAKs every later seqno. Resending recovers the channel; the receiver
        // dedups ordered packets by seqno, so duplicates are harmless. Re-frame with a fresh
        // packet_seq (the peer's ack of that seq clears the entry); entries are dropped on ack or
        // when the connection is reset, so a genuinely dead peer stops getting them at teardown.
        static constexpr double kRetransmitInterval = 0.5; // seconds
        for (auto& u : m_unacked) {
            if (now - u.sentAt < kRetransmitInterval) continue;
            std::vector<uint8_t> withSeq;
            const uint16_t pktSeq = m_outPacketSeq++;
            putU16(withSeq, pktSeq);
            withSeq.insert(withSeq.end(), u.frame.begin(), u.frame.end());
            const auto framed = frame(withSeq);
            noteBytes(m_sentSamples, now, framed.size());
            ++m_reliableSent; ++m_reliableResent; // a resend: loss estimate (acks that never came)
            send(framed);
            // Diagnostics: what's stuck unacked. Decode the inner ordered seqno + RPC msg_id;
            // for WantsToSendOrdered (0x15) the u16 after the type byte is the announced start.
            const uint8_t itype = u.frame.empty() ? 0xFF : u.frame[0];
            uint16_t oseq = 0xFFFF, mid = 0xFFFF;
            if (itype == static_cast<uint8_t>(SubType::OrderedSeqno) && u.frame.size() >= 3) {
                oseq = static_cast<uint16_t>(u.frame[1] | (u.frame[2] << 8));
                if (u.frame.size() >= 6 && u.frame[3] == static_cast<uint8_t>(SubType::RpcOrdered))
                    mid = static_cast<uint16_t>(u.frame[4] | (u.frame[5] << 8));
            } else if (itype == static_cast<uint8_t>(SubType::WantsToSendOrdered) && u.frame.size() >= 3) {
                oseq = static_cast<uint16_t>(u.frame[1] | (u.frame[2] << 8)); // announced start
            }
            std::printf("[rpc] RETX oseq=%u inner=0x%02x msg_id=%u pkt %u->%u\n",
                        oseq, itype, mid, u.packetSeq, pktSeq);
            u.packetSeq = pktSeq;
            u.sentAt = now;
            u.timed = now > 0.0; // an ack of the resend is timed from the resend, not the first send
        }

        // 3) Flush queued ordered sub-packets (RPCs + spawn/despawn): [0x02 seqno] + inner.
        while (!m_pendingRpc.empty()) {
            std::vector<uint8_t> inner = std::move(m_pendingRpc.front());
            m_pendingRpc.pop_front();
            const uint16_t seq = m_outOrderedSeqno;
            // Diagnostics: which ordered seqno carries which sub-packet/RPC msg_id.
            const uint8_t itype = inner.empty() ? 0xFF : inner[0];
            uint16_t mid = 0xFFFF;
            if (itype == static_cast<uint8_t>(SubType::RpcOrdered) && inner.size() >= 3)
                mid = static_cast<uint16_t>(inner[1] | (inner[2] << 8));
            std::printf("[rpc] SEND ordered seqno=%u inner=0x%02x msg_id=%u pktseq=%u to %llu\n",
                        seq, itype, mid, m_outPacketSeq, (unsigned long long)m_remoteId);
            std::vector<uint8_t> sub;
            sub.push_back(static_cast<uint8_t>(SubType::OrderedSeqno));
            putU16(sub, m_outOrderedSeqno++);
            sub.insert(sub.end(), inner.begin(), inner.end());
            sendFramed(send, std::move(sub), true, now);
        }

        // 3b) Reliable channel (category 2, e.g. SaveGameReceived): [0x01 ReliableId][packet], one
        // id per datagram (the sender builds ReliableId instead of OrderedSeqno
        // for its reliable channel). Retransmitted like ordered ones until acked.
        while (!m_pendingReliable.empty()) {
            std::vector<uint8_t> sub;
            sub.push_back(static_cast<uint8_t>(SubType::ReliableId));
            putU16(sub, m_outReliableId++);
            sub.insert(sub.end(), m_pendingReliable.front().begin(), m_pendingReliable.front().end());
            m_pendingReliable.pop_front();
            sendFramed(send, std::move(sub), true, now);
        }

        // 4) Pending NAKs (CannotReceiveOrdered) — говорим пиру, что его seqno вне окна
        if (!m_pendingNaks.empty()) {
            std::vector<uint8_t> sub;
            for (uint16_t s : m_pendingNaks) {
                sub.push_back(static_cast<uint8_t>(SubType::CannotReceiveOrdered));
                putU16(sub, s);
            }
            m_pendingNaks.clear();
            sendFramed(send, std::move(sub), false, now);
        }

    }

    // WantsToSendOrdered on the receiving side: the peer (re)starts its
    // ordered channel at `start`. Unless the window already expects exactly `start` and was reset
    // less than 30 s ago, a fresh window is built at `start` (in the Drop state until the next
    // OrderedSeqno, put-aside datagrams discarded), the reliable dedup is rebuilt empty and the
    // channel opened. Either way the stale timer is cleared. The peer restarts this way after we
    // NAK it, with a new start, so ignoring repeats left us expecting a seqno that never came.
    void RpcConnection::onWantsToSendOrdered(uint16_t start, double now) {
        if (!(now - m_orderedResetAt >= 30.0) && m_haveOrderedBaseline && start == m_inOrderedSeqno) {
            m_staleSince = -1.0;
            return;
        }
        std::printf("[rpc] WantsToSendOrdered start=%u (was expecting %u) from %llu\n",
                    start, m_inOrderedSeqno, (unsigned long long)m_remoteId);
        m_inOrderedSeqno = start;
        m_haveOrderedBaseline = true;
        m_orderedBuffer.clear();
        m_orderedState = OrderedState::Drop;
        std::fill(std::begin(m_reliableBits), std::end(m_reliableBits), 0u);
        m_reliableWord = 0;
        m_reliableBase = 0;
        m_reliableDup = false;
        m_orderedOpen = true;
        m_orderedResetAt = now;
        m_staleSince = -1.0;
    }

    void RpcConnection::restartOrderedChannel(double now) {
        // The original's start: an LCG (x 0x19660D + 0x3C6EF35F) seeded once from the clock, scaled
        // to 16 bits. Any fresh start serves; this keeps its shape.
        if (m_restartRng == 0) m_restartRng = static_cast<uint32_t>(now) + static_cast<uint32_t>(m_remoteId);
        m_restartRng = m_restartRng * 0x19660Du + 0x3C6EF35Fu;
        const auto start = static_cast<uint16_t>(m_restartRng >> 16);
        m_outOrderedStart = start;
        m_outOrderedSeqno = start;
        for (auto& u : m_unacked) // in send order, as the sender's ring is
            if (u.frame.size() >= 3 && u.frame[0] == static_cast<uint8_t>(SubType::OrderedSeqno)) {
                u.frame[1] = static_cast<uint8_t>(m_outOrderedSeqno & 0xFF);
                u.frame[2] = static_cast<uint8_t>(m_outOrderedSeqno >> 8);
                ++m_outOrderedSeqno;
                u.sentAt = -1.0e9; // resend right after the new announcement
            }
        m_handshakeSent = false;
        std::printf("[rpc] ordered channel restarted at %u (next %u) for %llu\n",
                    start, m_outOrderedSeqno, (unsigned long long)m_remoteId);
    }

    bool RpcConnection::markReliableSeen(uint16_t id) {
        auto distance = [&] {
            const int d = static_cast<int>(id) - m_reliableBase;
            return id < m_reliableBase ? d + 0x10000 : d;
        };
        while (distance() >= 800) {
            m_reliableBits[m_reliableWord] = 0;
            m_reliableWord = (m_reliableWord + 1) % 25;
            m_reliableBase = (m_reliableBase + 32) % 0x10000;
        }
        const int d = distance();
        uint32_t& word = m_reliableBits[(m_reliableWord + d / 32) % 25];
        const uint32_t bit = 1u << (d % 32);
        const bool seen = (word & bit) != 0;
        word |= bit;
        return seen;
    }

    void RpcConnection::nakAndClose(uint16_t seqno) {
        std::printf("[rpc] ordered seqno=%u expected=%u -> nak, channel closed\n", seqno, m_inOrderedSeqno);
        m_pendingNaks.push_back(seqno);
        m_orderedOpen = false;
    }

    void RpcConnection::onReceive(const uint8_t* data, size_t size, const DecodeFn& decode, double now) {
        if (size < 1 || size > 65536) return;
        if (now > 0.0) m_lastNow = now;
        noteBytes(m_recvSamples, now > 0.0 ? now : m_lastNow, size);
        std::vector<uint8_t> payload;
        if (data[0] != 0) {
            auto inf = zlibInflate(data + 1, size - 1, 1755);
            if (!inf) return;
            payload = std::move(*inf);
        } else {
            payload.assign(data + 1, data + size);
        }
        if (payload.size() < 2) return;
        const uint16_t packetSeq = static_cast<uint16_t>(payload[0]) |
                                   (static_cast<uint16_t>(payload[1]) << 8);
        const uint8_t* body = payload.data() + 2;
        // Validate every sub-packet before changing sequence state or invoking application code.
        // A rejected ordered frame must still be deliverable when a valid retransmit arrives.
        BitReader check(body, payload.size() - 2);
        while (!check.atEnd() && !check.overflow()) {
            check.alignToByte();
            if (check.atEnd()) break;
            const uint8_t type = static_cast<uint8_t>(check.readBits(8));
            switch (static_cast<SubType>(type)) {
                case SubType::Acknowledge:
                case SubType::ReliableId:
                case SubType::OrderedSeqno:
                case SubType::WantsToSendOrdered:
                case SubType::CannotReceiveOrdered:
                    check.readBits(16); break;
                case SubType::ConnControl0F:
                case SubType::ConnControl10:
                    break;
                default:
                    if (!parseSubpacket(check, body, type, false, decode)) return;
            }
        }
        if (check.overflow()) return;
        BitReader r(body, payload.size() - 2);

        // Mirror the engine's per-sub-packet requiresAck virtual (vtable slot 6): every type returns
        // 1 except Acknowledge. A datagram is acknowledged only if it carries something other than
        // acks; acking ack-only datagrams creates a perpetual ack-of-ack loop.
        bool needAck = false;

        while (true) {
            r.alignToByte();
            if (r.atEnd() || r.overflow()) break;
            const size_t off = r.bytePos(); // offset of the type byte within body
            const uint8_t type = static_cast<uint8_t>(r.readBits(8));
            if (static_cast<SubType>(type) != SubType::Acknowledge) needAck = true;
            switch (static_cast<SubType>(type)) {
                case SubType::Acknowledge: {
                    const uint16_t ackedSeq = static_cast<uint16_t>(r.readBits(16));
                    // The engine removes the acknowledged packet from each channel's retransmit queue.
                    // RTT sample: only for a datagram whose send was timed (the ack names its packet_seq,
                    // and a resend got a fresh seq, so the sample is never ambiguous).
                    for (const auto& u : m_unacked) {
                        if (u.packetSeq != ackedSeq || !u.timed || now <= 0.0 || now < u.sentAt) continue;
                        const double sample = (now - u.sentAt) * 1000.0;
                        m_srttMs = m_srttMs < 0.0 ? sample : 0.875 * m_srttMs + 0.125 * sample;
                    }
                    std::erase_if(m_unacked,
                                  [ackedSeq](const Unacked& u) { return u.packetSeq == ackedSeq; });
                    break;
                }
                case SubType::ReliableId:
                    m_reliableDup = markReliableSeen(static_cast<uint16_t>(r.readBits(16)));
                    break;
                case SubType::OrderedSeqno: {
                    // The receive window; unsigned u16 comparisons.
                    // It sets the state every following category-3 packet obeys, until the next one.
                    const uint16_t seqno = static_cast<uint16_t>(r.readBits(16));
                    if (!m_haveOrderedBaseline) { // the peer never announced its start (not the original)
                        m_inOrderedSeqno = seqno;
                        m_haveOrderedBaseline = true;
                    }
                    const uint16_t expected = m_inOrderedSeqno;
                    if (seqno == expected) {
                        m_orderedState = OrderedState::Deliver;
                        ++m_inOrderedSeqno;
                        m_staleSince = -1.0;
                    } else if (seqno > expected) {
                        if (seqno - expected > 3) { // too far ahead: NAK, stop, no ack
                            nakAndClose(seqno);
                            drainOrderedBuffer(decode);
                            return;
                        }
                        std::printf("[rpc] ordered seqno=%u expected=%u -> buffer\n", seqno, expected);
                        m_orderedState = OrderedState::Buffer;
                        m_bufferSeqno = seqno;
                        m_orderedBuffer[seqno].data.clear(); // a retransmit replaces what we kept
                        m_staleSince = -1.0;
                    } else {
                        // Behind: dropped. Within 3 of expected it is a retransmit we already have;
                        // further back the peer is on a channel we lost, so NAK it after 6 s and it
                        // restarts (the dispatcher's own wrap: + 0xFFFF).
                        m_orderedState = OrderedState::Drop;
                        if (m_staleSince < 0.0) m_staleSince = now;
                        int behind = static_cast<int>(expected) - seqno;
                        if (expected < seqno) behind += 0xFFFF;
                        std::printf("[rpc] ordered seqno=%u expected=%u -> dup/stale\n", seqno, expected);
                        if (behind > 3 && now - m_staleSince > 6.0) {
                            nakAndClose(seqno);
                            drainOrderedBuffer(decode);
                            return;
                        }
                    }
                    break;
                }
                case SubType::WantsToSendOrdered:
                    onWantsToSendOrdered(static_cast<uint16_t>(r.readBits(16)), now);
                    break;
                case SubType::CannotReceiveOrdered: {
                    const uint16_t seqno = static_cast<uint16_t>(r.readBits(16));
                    if (m_cannotRecvLogged < 8 || (m_cannotRecvLogged & 0x3F) == 0)
                        std::printf("[rpc] CannotReceiveOrdered seqno=%u (our next ordered=%u) from %llu\n",
                                    seqno, m_outOrderedSeqno,
                                    (unsigned long long)m_remoteId);
                    ++m_cannotRecvLogged;
                    if (static_cast<int>(seqno) == static_cast<int>(m_outOrderedSeqno) - 1)
                        restartOrderedChannel(now);
                    break;
                }
                case SubType::ConnControl0F:
                case SubType::ConnControl10:
                    break;
                default: {
                    const int cat = categoryOf(type);
                    bool deliver = true;
                    bool putAside = false;
                    if (cat == 2) {
                        deliver = m_orderedOpen && !m_reliableDup;
                    } else if (cat == 3) {
                        if (!m_orderedOpen || m_orderedState == OrderedState::Drop) deliver = false;
                        else if (m_orderedState == OrderedState::Buffer) { deliver = false; putAside = true; }
                    }
                    if (!parseSubpacket(r, body, type, deliver, decode)) {
                        // The rest of the datagram is dropped, unacked.
                        std::printf("[rpc] unknown sub-packet type 0x%02x from %llu, datagram dropped\n",
                                    type, (unsigned long long)m_remoteId);
                        return;
                    }
                    if (putAside) {
                        r.alignToByte();
                        auto& kept = m_orderedBuffer[m_bufferSeqno].data;
                        kept.insert(kept.end(), body + off, body + r.bytePos());
                    }
                    break;
                }
            }
        }

        drainOrderedBuffer(decode);
        if (needAck) m_pendingAcks.push_back(packetSeq);
    }

    bool RpcConnection::parseSubpacket(BitReader& r, const uint8_t* base, uint8_t type, bool deliver,
                                       const DecodeFn& decode) {
        const size_t payloadOff = r.bytePos(); // first byte after the type byte
        switch (static_cast<SubType>(type)) {
            case SubType::RpcUnreliable:
            case SubType::RpcReliable:
            case SubType::RpcOrdered:
                decode(r, deliver);
                return !r.overflow();

            // DebugStringPacket: [u8 length][raw bytes]
            case SubType::DebugString: {
                const uint8_t slen = static_cast<uint8_t>(r.readBits(8));
                for (uint8_t i = 0; i < slen && !r.overflow(); ++i)
                    r.readBits(8);
                break;
            }

            // SpawnUnit family: [u64 idstring][3×f32 pos][4×f32 rot][u16 unit_id], raw bytes.
            case SubType::SpawnUnit:
            case SubType::ClientSpawnUnit:
            case SubType::SpawnUnitOnClient: {
                r.readBits(32); r.readBits(32); // unit name hash (Idstring64)
                for (int i = 0; i < 3; ++i) r.readBits(32);
                for (int i = 0; i < 4; ++i) r.readBits(32);
                r.readBits(16);
                break;
            }

            // UnspawnUnit: [u16 unit_id]
            case SubType::UnspawnUnit:
            case SubType::UnspawnUnitFreeAssets:
                r.readBits(16);
                break;

            // BodyPacket — bit-packed. Per unit: subcount bodies, each
            // [body_idx][3× pos][quaternion][3× velA][3× velB].
            case SubType::Body: {
                const auto& q = RpcRegistry::instance().sync;
                const int n = q.body_cnt_base + static_cast<int>(r.readBits(q.body_cnt_bits));
                for (int i = 0; i < n && !r.overflow(); ++i) {
                    const auto unitId = static_cast<uint16_t>(
                        q.unit_id_base + static_cast<int>(r.readBits(q.unit_id_bits)));
                    const int sub = q.body_subcnt_base + static_cast<int>(r.readBits(q.body_subcnt_bits));
                    for (int b = 0; b < sub && !r.overflow(); ++b) {
                        const int bodyIndex = q.unit_extra_base + static_cast<int>(r.readBits(q.unit_extra_bits));
                        const float px = readPosFloatV(r, q);
                        const float py = readPosFloatV(r, q);
                        const float pz = readPosFloatV(r, q);
                        float quat[4]; readQuatV(r, q, quat);
                        float linear[3], angular[3];
                        for (float& value : linear)
                            value = (q.body_velA_base + r.readBits(q.body_velA_bits)) * q.body_velA_step + q.body_velA_min;
                        for (float& value : angular)
                            value = (q.body_velB_base + r.readBits(q.body_velB_bits)) * q.body_velB_step + q.body_velB_min;
                        if (deliver && !r.overflow() && m_bodyCallback)
                            m_bodyCallback({unitId, bodyIndex, {px, py, pz}, {linear[0], linear[1], linear[2]},
                                            {angular[0], angular[1], angular[2]}, {quat[0], quat[1], quat[2], quat[3]}});
                    }
                }
                break;
            }

            // AssignClientUnitIdPacket: [u16 client_local_id][u16 net_id]
            case SubType::AssignClientUnitId:
                r.readBits(16);
                r.readBits(16);
                break;

            // UnitPacket — bit-packed: [count][per entry: unit_id + 3× pos + quat]
            case SubType::Unit: {
                const auto& q = RpcRegistry::instance().sync;
                const int n = q.unit_cnt_base + static_cast<int>(r.readBits(q.unit_cnt_bits));
                for (int i = 0; i < n && !r.overflow(); ++i) {
                    const auto unitId = static_cast<uint16_t>(
                        q.unit_id_base + static_cast<int>(r.readBits(q.unit_id_bits)));
                    const float px = readPosFloatV(r, q);
                    const float py = readPosFloatV(r, q);
                    const float pz = readPosFloatV(r, q);
                    float quat[4]; readQuatV(r, q, quat);
                    if (deliver && !r.overflow() && m_transformCallback)
                        m_transformCallback(unitId, px, py, pz, true,
                                            quat[0], quat[1], quat[2], quat[3]);
                }
                break;
            }

            // ClientTablePacket / ServerTablePacket: [u16 table_id][unit-ref][schema-driven row].
            // Without the runtime row schema the packet boundary is unknown. Reject rather
            // than consuming and acknowledging subsequent packets as part of this row.
            case SubType::ClientTable:
            case SubType::ServerTable: {
                const auto& q = RpcRegistry::instance().sync;
                r.readBits(16);
                readWireTypeRef(r, q);
                return false;
            }

            // UnitPositionPacket — bit-packed: [count][per entry: unit_id + 3× quantized float]
            case SubType::UnitPosition: {
                const auto& q = RpcRegistry::instance().sync;
                const int n = q.pos_cnt_base + static_cast<int>(r.readBits(q.pos_cnt_bits));
                for (int i = 0; i < n && !r.overflow(); ++i) {
                    const auto unitId = static_cast<uint16_t>(
                        q.unit_id_base + static_cast<int>(r.readBits(q.unit_id_bits)));
                    const float px = readPosFloatV(r, q);
                    const float py = readPosFloatV(r, q);
                    const float pz = readPosFloatV(r, q);
                    if (deliver && !r.overflow() && m_transformCallback)
                        m_transformCallback(unitId, px, py, pz, false, 0, 0, 0, 1); // position only
                }
                break;
            }

            // SaveGameSegmentPacket: [u16 transfer_id][u16 chunk_idx][u32 total_size][data], the
            // data being min(1070, total_size - chunk_idx·1070) bytes — not
            // the rest of the datagram, which may carry more packets after it.
            case SubType::SaveGameSegment: {
                const size_t start = r.bytePos();
                r.readBits(16);
                const auto idx = static_cast<int16_t>(r.readBits(16));
                const uint32_t total = r.readBits(32);
                if (idx < 0 || total == 0 || static_cast<uint64_t>(idx) * 1070 >= total) return false;
                int64_t len = static_cast<int64_t>(total) - 1070 * static_cast<int64_t>(idx);
                len = std::clamp<int64_t>(len, 0, 1070);
                for (int64_t i = 0; i < len && !r.overflow(); ++i)
                    r.readBits(8);
                const size_t end = r.bytePos();
                if (deliver && !r.overflow() && m_worldChunkCallback && end > start)
                    m_worldChunkCallback(base + start, end - start);
                break;
            }

            // ClientUnspawnUnit: bit-packed unit-ref
            case SubType::ClientUnspawnUnit:
            case SubType::ClientUnspawnUnitFreeAssets: {
                const auto& q = RpcRegistry::instance().sync;
                readWireTypeRef(r, q);
                break;
            }

            // SaveGameReceivedPacket — zero payload
            case SubType::SaveGameReceived:
                break;

            // UnitSpawnedPacket: [u32 unit_id]
            case SubType::UnitSpawned:
                r.readBits(32);
                break;

            // SteamVoicePacket (2.x): [u16 len][raw bytes]
            case SubType::SteamVoice: {
                const uint16_t vlen = static_cast<uint16_t>(r.readBits(16));
                for (uint16_t i = 0; i < vlen && !r.overflow(); ++i)
                    r.readBits(8);
                break;
            }

            // ForwardPacket: [u8 to_peer][u8 from_peer][u16 len][datagram]
            case SubType::Forward: {
                r.readBits(8);
                r.readBits(8);
                const uint16_t flen = static_cast<uint16_t>(r.readBits(16));
                for (uint16_t i = 0; i < flen && !r.overflow(); ++i)
                    r.readBits(8);
                break;
            }

            default:
                return false;
        }

        if (r.overflow()) return false;
        // Non-RPC sub-packet: hand its payload (after the type byte) to the application.
        if (deliver && type >= 0x07 && type <= 0x1C && m_packetCallback) {
            r.alignToByte();
            const size_t endOff = r.bytePos();
            const uint8_t* raw = endOff > payloadOff ? base + payloadOff : nullptr;
            m_packetCallback(static_cast<SubType>(type), raw, endOff - payloadOff);
        }
        return true;
    }

    void RpcConnection::drainOrderedBuffer(const DecodeFn& decode) {
        bool released = true;
        while (released) {
            released = false;
            for (auto it = m_orderedBuffer.begin(); it != m_orderedBuffer.end();) {
                const uint16_t seqno = it->first;
                if (seqno == m_inOrderedSeqno) {
                    const std::vector<uint8_t> kept = std::move(it->second.data);
                    m_orderedBuffer.erase(it);
                    ++m_inOrderedSeqno;
                    std::printf("[rpc] ordered seqno=%u released from buffer\n", seqno);
                    BitReader br(kept);
                    while (true) {
                        br.alignToByte();
                        if (br.atEnd() || br.overflow()) break;
                        const uint8_t t = static_cast<uint8_t>(br.readBits(8));
                        if (!parseSubpacket(br, kept.data(), t, true, decode)) break;
                    }
                    released = true;
                    break; // the buffer changed: scan again from the start, as the original does
                }
                // The original's distance, with its + 0xFFFF wrap.
                int ahead = static_cast<int>(seqno) - m_inOrderedSeqno;
                if (seqno < m_inOrderedSeqno) ahead += 0xFFFF;
                if (ahead > 3) it = m_orderedBuffer.erase(it);
                else ++it;
            }
        }
    }

}
