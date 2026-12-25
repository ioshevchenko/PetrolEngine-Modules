#pragma once
#include "network/IP2PTransport.hpp"
#include <cstdint>
#include <functional>

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable: 4996)
#endif
#include <steam_api.h>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

namespace network::rpc {

    // Peer-to-peer datagram transport over the legacy ISteamNetworking P2P API (the same
    // family the the engine used on win32). One RPC message == one P2P packet, so
    // message boundaries are preserved by the datagram layer.
    class SteamP2PTransport : public IP2PTransport {
    public:
        SteamP2PTransport() = default;

        void setReceiveCallback(ReceiveCallback cb) override { m_recv = std::move(cb); }

        // While false (after leave/disconnect) incoming P2P session requests are refused, so a
        // peer that still thinks we're connected can't re-establish a session behind our back.
        void setAccepting(bool on) override { m_accepting = on; }

        // Sends one encoded message to a remote peer. Channel selects reliability.
        bool send(uint64_t remoteId, const uint8_t* data, size_t size, Channel ch) override;

        // Drains all queued incoming packets and dispatches them to the receive callback.
        // Call once per frame (alongside Steam::runCallbacks).
        void pump() override;

        // Close the Steam P2P session with a peer (on leave/disconnect) so a later re-join
        // establishes a fresh session instead of reusing a stale one.
        void closeSession(uint64_t remoteId) override;

    private:
        ReceiveCallback m_recv;
        bool m_accepting = false; // accept incoming P2P session requests (false after leave)

        STEAM_CALLBACK(SteamP2PTransport, OnP2PSessionRequest, P2PSessionRequest_t);
        STEAM_CALLBACK(SteamP2PTransport, OnP2PSessionConnectFail, P2PSessionConnectFail_t);
    };

}
