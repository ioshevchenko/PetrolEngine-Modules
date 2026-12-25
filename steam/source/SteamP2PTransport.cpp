#include "SteamP2PTransport.hpp"
#include <cstdio>
#include <vector>

namespace network::rpc {

    // Single Steam P2P channel; reliability is expressed via the send type, not the channel.
    static constexpr int kSteamChannel = 0;

    bool SteamP2PTransport::send(uint64_t remoteId, const uint8_t* data, size_t size, Channel ch) {
        if (!SteamNetworking()) return false;

        // Unreliable -> fire-and-forget; Reliable/Ordered -> reliable (ordered per channel).
        const EP2PSend sendType = (ch == Channel::Unreliable)
            ? k_EP2PSendUnreliable
            : k_EP2PSendReliable;

        return SteamNetworking()->SendP2PPacket(
            CSteamID(static_cast<uint64>(remoteId)), data, static_cast<uint32>(size), sendType, kSteamChannel);
    }

    void SteamP2PTransport::pump() {
        if (!SteamNetworking()) return;

        uint32 msgSize = 0;
        std::vector<uint8_t> buffer;
        while (SteamNetworking()->IsP2PPacketAvailable(&msgSize, kSteamChannel)) {
            buffer.resize(msgSize);
            uint32 read = 0;
            CSteamID remote;
            if (!SteamNetworking()->ReadP2PPacket(
                    buffer.data(), msgSize, &read, &remote, kSteamChannel))
                continue;
            if (m_recv && read > 0)
                m_recv(remote.ConvertToUint64(), buffer.data(), read);
        }
    }

    void SteamP2PTransport::closeSession(uint64_t remoteId) {
        if (SteamNetworking())
            SteamNetworking()->CloseP2PSessionWithUser(CSteamID(static_cast<uint64>(remoteId)));
    }

    void SteamP2PTransport::OnP2PSessionRequest(P2PSessionRequest_t* cb) {
        if (!SteamNetworking()) return;
        std::printf("[rpc] OnP2PSessionRequest from %llu accepting=%d\n",
                    static_cast<unsigned long long>(cb->m_steamIDRemote.ConvertToUint64()),
                    m_accepting ? 1 : 0);
        // Only accept while we're in a session. After a leave/disconnect we refuse and close, so a
        // peer that hasn't timed us out yet can't silently re-open a session and resurrect the
        // connection (which kept us answering windistrib_p2p_ping forever).
        if (m_accepting)
            SteamNetworking()->AcceptP2PSessionWithUser(cb->m_steamIDRemote);
        else
            SteamNetworking()->CloseP2PSessionWithUser(cb->m_steamIDRemote);
    }

    void SteamP2PTransport::OnP2PSessionConnectFail(P2PSessionConnectFail_t* cb) {
        std::printf("[rpc] P2P session connect fail with %llu (error %u)\n",
                    static_cast<unsigned long long>(cb->m_steamIDRemote.ConvertToUint64()),
                    static_cast<unsigned>(cb->m_eP2PSessionError));
    }

}
