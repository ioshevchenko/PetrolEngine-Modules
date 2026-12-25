#pragma once
#include "RpcRegistry.hpp"
#include "RpcConnection.hpp"
#include "network/IP2PTransport.hpp"
#include "network/UdpP2PTransport.hpp"
#include "DeferredDispatch.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <string>
#include <unordered_map>
#include <vector>

namespace network::rpc {

    // Ties the message registry, the Steam P2P transport, and the per-peer reliable+ordered
    // connections together, and routes decoded messages to per-category receivers (the Lua
    // handler objects). sol2-free by design: the binding supplies receivers as std::function.
    class RpcManager {
    public:
        // (category, msgName, args, senderSteamId). The binding looks up the Lua handler for
        // `category` and calls its `msgName` method with args + the sender connection.
        using Receiver = std::function<void(const std::string& category,
                                            const std::string& msgName,
                                            const RpcArgs& args,
                                            uint64_t senderId)>;

        // Non-RPC ordered sub-packets (SpawnUnit/UnspawnUnit/...) decoded from a peer. The
        // application layer (with Scene access) handles unit spawn/despawn + UnitNetworkManager
        // registration. (type, payload-after-type-byte, size, senderSteamId).
        using PacketHandler = std::function<void(RpcConnection::SubType type,
                                                 const uint8_t* data, size_t size,
                                                 uint64_t senderId)>;

        // Decoded unit transform from a bit-packed GameObject/UnitPosition/Body packet. The application
        // moves the unit with this wire id (hasRot=false → keep current rotation).
        using TransformHandler = std::function<void(uint16_t unitId, float px, float py, float pz,
                                                    bool hasRot, float qx, float qy, float qz, float qw,
                                                    uint64_t senderId)>;
        using BodyHandler = std::function<void(const RpcConnection::BodyState&, uint64_t)>;
        void setBodyHandler(BodyHandler handler) { m_bodyHandler = std::move(handler); }

        // Raw SaveGameSegment (0x12) payload from a peer, after the type byte: late-join world
        // sync chunks. The application (Scene access lives above Network) feeds this through
        // network::rpc::worldsync::parseWorldChunk + a BlobReassembler and applies the finished
        // snapshot. (data, size, senderSteamId).
        using WorldChunkHandler = std::function<void(const uint8_t* data, size_t size, uint64_t senderId)>;

        // SteamVoice (0x19) payload after the type byte ([u16 len][bytes]); not routed to the
        // PacketHandler. (senderSteamId, data, size).
        using VoiceHandler = std::function<void(uint64_t senderId, const uint8_t* data, size_t size)>;
        void setVoiceHandler(VoiceHandler h) { m_voiceHandler = std::move(h); }

        static RpcManager& instance();

        // Inject a transport backend (default is UDP). Re-wires the receive
        // callback. Returns the raw pointer (for tests). Ownership stays in RpcManager.
        IP2PTransport* setTransport(std::unique_ptr<IP2PTransport> t);
        IP2PTransport* transport() { return m_transport.get(); }

        // IPv4 (UDP) transport. bindIp() lazily wraps the active transport in a CompositeP2PTransport
        // (Steam ids -> Steam, IPv4 tokens -> UDP) and (re)binds the UDP socket; port 0 = OS-assigned.
        // A failed rebind keeps the previous socket. ipTransport() is null until the first bindIp().
        bool bindIp(uint16_t port, const UdpP2PTransport::BindOptions& options = {});
        UdpP2PTransport* ipTransport() { return m_udp; }
        // Network:broadcast(port):rpc(...) — sends the RPC once per LAN broadcast target (unreliable,
        // standalone frame). Returns the number of successful sends (0 when no IPv4 socket is bound).
        size_t broadcastLan(const std::string& msgName, const RpcArgs& args, uint16_t port);

        void setReceiver(const std::string& category, Receiver r) {
            m_receivers[category] = std::move(r);
        }
        // ScriptEngine uses this before exec/shutdown destroys its Lua state. The send
        // callback owns Lua references too; keep connections alive across the state swap.
        void clearReceivers() {
            m_receivers.clear();
            m_sendCallback = {};
        }

        // Drops the script-backed packet/world-chunk handlers. They capture a raw lua_State*
        // (see NetworkBinding::registerNetwork) and are re-installed by the next state's
        // registerNetwork(); clearing them closes the window where a queued packet could call
        // into a destroyed state. Connection callbacks read these members per call, so there is
        // nothing else to rewire.
        void clearScriptHandlers() {
            m_packetHandler = {};
            m_worldChunkHandler = {};
        }

        // Register the single handler for non-RPC sub-packets; wired onto every connection.
        void setPacketHandler(PacketHandler h);
        // Register the single handler for decoded unit transforms; wired onto every connection.
        void setTransformHandler(TransformHandler h);
        // Register the single handler for raw world-sync chunks (SaveGameSegment); wired onto
        // every connection, one per peer so multi-peer transfers stay independent.
        void setWorldChunkHandler(WorldChunkHandler h);

        // Packet compression toggle, mirroring Network:set_use_compression (default on).
        void setUseCompression(bool on);
        [[nodiscard]] bool useCompression() const { return m_useCompression; }

        // Opens (or returns) a reliable+ordered connection to a peer (by SteamID64).
        uint64_t handshake(uint64_t remoteSteamId);
        void removeConnection(uint64_t remoteSteamId);
        void setConnectionId(uint64_t remote, uint8_t id) {
            if (remote) m_peerIds[remote] = id; else m_localPeerId = id;
        }
        void setForwardingEnabled(bool enabled) { m_forwardingEnabled = enabled; }
        void dropUnreliable(uint64_t remote) {
            const auto it = m_connections.find(remote);
            if (it != m_connections.end()) it->second.dropUnreliable();
        }
        std::unordered_map<std::string, size_t> sendStatus(uint64_t remote) const {
            const auto it = m_connections.find(remote);
            return it == m_connections.end() ? std::unordered_map<std::string, size_t>{} : it->second.sendStatus();
        }

        // Whether we admit peers at all. While false (after leave/disconnect) onPacket refuses to
        // resurrect a connection for an unknown peer and tears down its Steam P2P session, so a
        // host that hasn't timed us out (still sending windistrib_p2p_ping keepalives) stops
        // getting responses and drops us. set_server/set_client/handshake turn it back on.
        void setAccepting(bool on);
        [[nodiscard]] bool accepting() const { return m_accepting; }
        // Network:reset_connection(rpc): resets exactly ONE connection. It is queued
        // (native pending-reset vector Network+128) and destroyed at the start of the next update, or
        // right after the current pump/send loop when called from inside one. Nothing else is touched.
        void resetConnection(uint64_t remoteSteamId);
        // Network:unbind(): full teardown - closes the UDP socket (if bound),
        // destroys every connection and forgets the server address. Receivers are kept.
        void unbind();
        // Network:set_disconnected(): only forgets the stored server address;
        // connections stay alive (BaseNetworkSession:prepare_to_close still drains queued RPCs).
        void setDisconnected();
        // Server address stored by Network:set_client(rpc) (native Network+296). Scene-sync chunks are
        // accepted only from this peer.
        void setServerAddress(uint64_t remote) { m_serverAddress = remote; }
        [[nodiscard]] std::optional<uint64_t> serverAddress() const { return m_serverAddress; }

        // Network:set_client_send_callback (native Network+200). update() calls cb(remote, false)
        // before flushing a connection and cb(remote, true) after.
        // ASSUMPTION: the native throttle (conn[12]) is not modelled, so every connection is "allowed".
        using SendCallback = std::function<void(uint64_t remote, bool post)>;
        void setSendCallback(SendCallback cb) { m_sendCallback = std::move(cb); }

        // ---- Client / co-client lists (native Network+232 / Network+264, entry = peer address) ----
        // add_client removes the address first, then find-or-creates the connection and
        // appends; add_co_client does the same into the co-client list. Removal erases
        // every entry for the address. The lists are independent (Lua calls remove_co_client before
        // add_client when it upgrades a co-client).
        void addClient(uint64_t address);
        void addCoClient(uint64_t address);
        void removeClient(uint64_t address);
        void removeCoClient(uint64_t address);
        [[nodiscard]] bool isClient(uint64_t address) const;
        [[nodiscard]] bool isCoClient(uint64_t address) const;
        [[nodiscard]] const std::vector<uint64_t>& clientList() const { return m_clients; }
        [[nodiscard]] const std::vector<uint64_t>& coClientList() const { return m_coClients; }
        void clearPeerLists();

        // RPCCaller target sets (the address list a returned caller holds; rpc:name(args) goes to
        // each). `self` is the local address (native: 127.0.0.1:port, see loopbackAddress()).
        // clients(): server role -> client list only (co-clients excluded), else empty.
        // server(): disconnected -> empty, server -> self, client -> stored server address.
        // all(): client -> empty, server -> client list + self, disconnected -> self.
        [[nodiscard]] std::vector<uint64_t> clientsTargets() const;
        [[nodiscard]] std::vector<uint64_t> serverTargets(uint64_t self) const;
        [[nodiscard]] std::vector<uint64_t> allTargets(uint64_t self) const;
        // clients_except / all_except: the base set minus the given address.
        [[nodiscard]] static std::vector<uint64_t> withoutAddress(std::vector<uint64_t> targets, uint64_t excluded);
        // Queue `msgName` to every address in `targets` (find-or-create connection). Returns the number queued.
        size_t sendToTargets(const std::vector<uint64_t>& targets, const std::string& msgName, const RpcArgs& args);
        // 127.0.0.1:<bound UDP port> (port 0 when no IPv4 socket is bound).
        [[nodiscard]] uint64_t loopbackAddress() const;

        // Drop every peer connection (on leave/disconnect): stops retransmits and makes onPacket
        // ignore stale datagrams from a host that hasn't timed us out yet.
        void reset();
        [[nodiscard]] bool hasConnection(uint64_t remoteSteamId) const {
            return m_connections.count(remoteSteamId) != 0;
        }
        // SteamID64s of all current peer connections — backs Network:clients() enumeration
        // (num_peers / ip_at_index) used by BaseNetworkSession:_has_client.
        [[nodiscard]] std::vector<uint64_t> connectionIds() const {
            std::vector<uint64_t> ids;
            ids.reserve(m_connections.size());
            for (const auto& kv : m_connections) ids.push_back(kv.first);
            return ids;
        }

        // Queues a named message for ordered delivery to one peer / all peers.
        bool send(uint64_t remoteSteamId, const std::string& msgName, const RpcArgs& args);
        bool broadcast(const std::string& msgName, const RpcArgs& args);

        // Queues a pre-built sub-packet (e.g. RpcConnection::buildSpawnUnit) for ordered
        // delivery to one peer / registered clients.
        bool sendSubpacket(uint64_t remoteSteamId, std::vector<uint8_t> payload);
        void broadcastSubpacket(const std::vector<uint8_t>& payload);

        // Pump incoming packets and tick connections (handshake/flush/retransmit). Once per frame.
        void update();


        // ---- Clock seam (tests inject a fake clock; default steady_clock seconds) ----
        using Clock = std::function<double()>;
        void setClock(Clock c) { m_clock = std::move(c); }
        [[nodiscard]] double now() const;

        // ---- Timeouts / persistence / throttle flag / QoS (T2 batch 4) ----
        // set_timeout: find-or-create, timeout = seconds, start = now.
        void setTimeout(uint64_t remote, double seconds);
        // reset_all_timeouts: same for every connection.
        void resetAllTimeouts(double seconds);
        // timeout(rpc): {min, max} of the timeouts of the listed addresses that have a
        // connection; {0, 0} when none.
        [[nodiscard]] std::pair<double, double> timeoutRange(const std::vector<uint64_t>& remotes) const;
        // set_connection_persistent: FIND-only; persistent connections are never swept.
        void setConnectionPersistent(uint64_t remote, bool persistent);
        [[nodiscard]] bool connectionPersistent(uint64_t remote) const;
        // set_throttling_disabled: find-or-create, stores the flag. NO EFFECT yet: the
        // native per-frame send budget (conn[12]+28 < +316) is not modelled.
        void setThrottlingDisabled(uint64_t remote, bool disabled);
        [[nodiscard]] bool throttlingDisabled(uint64_t remote) const;
        // qos(rpc): measurements of one connection (zeros for an unknown peer).
        [[nodiscard]] RpcConnection::QosStats qos(uint64_t remote) const;
        [[nodiscard]] double pingMs(uint64_t remote) const { return qos(remote).pingMs; }
        // Hook for qos().fps (engine frame rate); unset -> 0.
        void setFpsProvider(std::function<double()> f) { m_fpsProvider = std::move(f); }

        // Network:receive_silent_time(rpc): seconds since the last datagram from this peer, 0 for
        // an unknown peer (the original find-or-creates the connection, which reads as fresh).
        [[nodiscard]] double receiveSilentTime(uint64_t remoteSteamId) const;

        // Network:set_client_position(rpc, pos): stores a server-side position for one address in
        // the client list. Clients without a stored position read as (0, 0, 0).
        void setClientPosition(uint64_t address, float x, float y, float z);
        // Network:clients_within_distance(pos, distance): server only; returns the addresses of
        // client-list entries whose stored position is within `distance` of (x, y, z).
        [[nodiscard]] std::vector<uint64_t> clientsWithinDistance(float x, float y, float z,
                                                                  float distance) const;

        // Network:set_connection_nr_limit(value): stores the value for the network layer.
        void setConnectionNrLimit(int limit) { m_connectionNrLimit = limit; }
        [[nodiscard]] int connectionNrLimit() const { return m_connectionNrLimit; }

        // Network:time_since_position_ack(): time since the last position update packet was
        // queued, or 0 while no position update has been sent yet.
        void notePositionUpdate();
        [[nodiscard]] float timeSincePositionAck() const;

        // Network:set_loading_state(bool): while true, connections keep acking/resending but RPCs,
        // sub-packets, transforms and world chunks are held and delivered in order afterwards.
        void setLoadingState(bool loading);
        [[nodiscard]] bool loadingState() const { return m_dispatch.loading(); }

    private:
        RpcManager();

        RpcConnection& connection(uint64_t remoteSteamId); // get-or-create
        void wireConnection(RpcConnection& c, uint64_t id); // forward sub-packets/transforms to handlers
        void onPacket(uint64_t remoteId, const uint8_t* data, size_t size);
        void doReset(); // actually close sessions + clear connections
        void applyDeferred(); // pending full reset + queued per-connection removals
        void wireTransportReceive();

        std::unique_ptr<IP2PTransport> m_transport;
        UdpP2PTransport* m_udp = nullptr; // owned by the composite held in m_transport
        std::unordered_map<std::string, Receiver> m_receivers;
        PacketHandler m_packetHandler;
        TransformHandler m_transformHandler;
        BodyHandler m_bodyHandler;
        WorldChunkHandler m_worldChunkHandler;
        VoiceHandler m_voiceHandler;
        std::unordered_map<uint64_t, RpcConnection> m_connections;
        bool m_useCompression = true;
        bool m_accepting = false; // admit/keep peer connections (false after leave/disconnect)
        // A received RPC is dispatched to Lua from inside a connection's onReceive; a handler may
        // synchronously call leave/disconnect → reset, which would clear m_connections and free
        // the very RpcConnection still executing. While m_inPump is set we defer the structural
        // clear (m_resetPending) and apply it after pump returns, so `this` stays alive.
        bool m_inPump = false;
        bool m_resetPending = false;
        std::vector<uint64_t> m_removePending;
        std::optional<uint64_t> m_serverAddress;
        std::vector<uint64_t> m_clients;
        std::vector<uint64_t> m_coClients;
        struct ClientPosition { float x = 0.0f, y = 0.0f, z = 0.0f; };
        std::unordered_map<uint64_t, ClientPosition> m_clientPositions;
        int m_connectionNrLimit = 0;
        double m_positionUpdateTime = 0.0;
        SendCallback m_sendCallback;
        std::unordered_map<uint64_t, uint8_t> m_peerIds;
        uint8_t m_localPeerId = 0;
        uint64_t m_relayPeer = 0;
        bool m_forwardingEnabled = true;
        unsigned m_forwardDepth = 0;
        void receiveForward(uint64_t actualSender, const uint8_t* data, size_t size);
        bool canDeliver(uint64_t peer) const {
            return m_accepting && !m_resetPending && m_connections.contains(peer) &&
                   std::find(m_removePending.begin(), m_removePending.end(), peer) == m_removePending.end();
        }
        DeferredDispatch m_dispatch;
        Clock m_clock;
        std::function<double()> m_fpsProvider;
        void sweepTimeouts(double now);
    };

}
