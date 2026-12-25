#include "RpcManager.hpp"
#include "RpcCodec.hpp"
#include "network/CompositeP2PTransport.hpp"
#include "network/LanDiscovery.hpp"
#include "network/NetworkState.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <ranges>

namespace network::rpc {

    static double nowSeconds() {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        return static_cast<double>(ms) / 1000.0;
    }

    double RpcManager::now() const { return m_clock ? m_clock() : nowSeconds(); }

    RpcManager& RpcManager::instance() {
        static RpcManager manager;
        return manager;
    }

    RpcManager::RpcManager() {
        setTransport(nullptr);
    }

    IP2PTransport* RpcManager::setTransport(std::unique_ptr<IP2PTransport> t) {
        // An injected transport replaces the current backend and its socket.
        m_udp = nullptr;
        if (!t) {
            auto udp = std::make_unique<UdpP2PTransport>();
            m_udp = udp.get();
            t = std::move(udp);
        }
        m_transport = std::move(t);
        wireTransportReceive();
        return m_transport.get();
    }

    bool RpcManager::bindIp(uint16_t port, const UdpP2PTransport::BindOptions& options) {
        if (!m_udp) {
            auto udp = std::make_unique<UdpP2PTransport>();
            UdpP2PTransport* raw = udp.get();
            // The composite re-points the child callbacks at itself, so wire it up as the active transport.
            setTransport(std::make_unique<CompositeP2PTransport>(std::move(m_transport), std::move(udp)));
            m_udp = raw;
            m_transport->setAccepting(m_accepting);
        }
        return m_udp->bind(IPv4Endpoint{0, port}, options);
    }

    size_t RpcManager::broadcastLan(const std::string& msgName, const RpcArgs& args, uint16_t port) {
        if (!m_udp || !m_udp->isBound()) return 0;
        const auto id = RpcRegistry::instance().idOf(msgName);
        if (!id) return 0;
        const RpcMessageDef* def = RpcRegistry::instance().byId(*id);
        if (!def || args.size() != def->params.size()) return 0;
        BitWriter w;
        try { encodeMessage(w, *def, args); } catch (const std::exception&) { return 0; }
        // One standalone frame produced by a throw-away connection, identical for every target.
        std::vector<uint8_t> datagram;
        RpcConnection tmp(0, m_useCompression);
        tmp.queueRpc(w.bytes(), Channel::Unreliable);
        tmp.flushQueuedRpc([&](const std::vector<uint8_t>& frame) { datagram = frame; return true; });
        if (datagram.empty()) return 0;
        return LanDiscovery::sendToAll(LanDiscovery::localBroadcastTargets(port), datagram.data(), datagram.size(),
            [this](const IPv4Endpoint& to, const uint8_t* d, size_t n) {
                return m_udp->send(to.token(), d, n, Channel::Unreliable);
            });
    }

    void RpcManager::wireTransportReceive() {
        m_transport->setReceiveCallback(
            [this](uint64_t remoteId, const uint8_t* data, size_t size) {
                onPacket(remoteId, data, size);
            });
    }

    RpcConnection& RpcManager::connection(uint64_t remoteSteamId) {
        auto it = m_connections.find(remoteSteamId);
        if (it == m_connections.end()) {
            it = m_connections.emplace(remoteSteamId, RpcConnection(remoteSteamId, m_useCompression)).first;
            it->second.markCreated(now());
            it->second.markReceived(now()); // a fresh connection is not "silent since epoch"
            wireConnection(it->second, remoteSteamId);
        }
        return it->second;
    }

    double RpcManager::receiveSilentTime(uint64_t remoteSteamId) const {
        const auto it = m_connections.find(remoteSteamId);
        return it == m_connections.end() ? 0.0 : it->second.receiveSilentTime(now());
    }

    void RpcManager::removeConnection(uint64_t remoteSteamId) {
        m_dispatch.discardPeer(remoteSteamId);
        if (m_inPump) { m_removePending.push_back(remoteSteamId); return; }
        m_connections.erase(remoteSteamId);
        m_peerIds.erase(remoteSteamId);
        m_transport->closeSession(remoteSteamId);
    }

    void RpcManager::setLoadingState(bool loading) {
        const bool outer = m_inPump;
        m_inPump = true;
        m_dispatch.setLoading(loading);
        m_inPump = outer;
        if (!outer) {
            if (m_resetPending) { m_resetPending = false; doReset(); }
            auto removals = std::move(m_removePending);
            m_removePending.clear();
            for (auto id : removals) removeConnection(id);
        }
    }

    // Every delivery out of a connection goes through m_dispatch so set_loading_state can hold it.
    // The raw pointers are only valid during onReceive, so the payload is copied for a held run.
    void RpcManager::wireConnection(RpcConnection& c, uint64_t id) {
        c.setBodyCallback([this, id](const RpcConnection::BodyState& body) {
            if (!m_dispatch.post([this, id, body] {
                if (canDeliver(id) && m_bodyHandler) m_bodyHandler(body, id);
            }, 128, id)) reset();
        });
        c.setPacketCallback([this, id](RpcConnection::SubType t, const uint8_t* d, size_t n) {
            if (t == RpcConnection::SubType::Forward) { receiveForward(id, d, n); return; }
            if (t == RpcConnection::SubType::SteamVoice) {
                if (!m_dispatch.post([this, id, bytes = n ? std::vector<uint8_t>(d, d + n) : std::vector<uint8_t>{}] {
                    if (canDeliver(id) && m_voiceHandler) m_voiceHandler(id, bytes.data(), bytes.size());
                }, n + 128, id)) reset();
                return;
            }
            if (!m_dispatch.post([this, id, t, bytes = n ? std::vector<uint8_t>(d, d + n) : std::vector<uint8_t>{}] {
                if (canDeliver(id) && m_packetHandler) m_packetHandler(t, bytes.data(), bytes.size(), id);
            }, n + 128, id)) reset();
        });
        c.setTransformCallback([this, id](uint16_t unitId, float px, float py, float pz,
                                          bool hasRot, float qx, float qy, float qz, float qw) {
            if (!m_dispatch.post([=, this] {
                if (canDeliver(id) && m_transformHandler) m_transformHandler(unitId, px, py, pz, hasRot, qx, qy, qz, qw, id);
            }, 128, id)) reset();
        });
        c.setWorldChunkCallback([this, id](const uint8_t* d, size_t n) {
            if (!m_dispatch.post([this, id, bytes = std::vector<uint8_t>(d, d + n)] {
                if (canDeliver(id) && m_worldChunkHandler) m_worldChunkHandler(bytes.data(), bytes.size(), id);
            }, n + 128, id)) reset();
        });
    }

    void RpcManager::receiveForward(uint64_t actualSender, const uint8_t* data, size_t size) {
        if (size < 4 || m_forwardDepth >= 8) return;
        const uint8_t to = data[0], from = data[1];
        const size_t length = data[2] | (static_cast<size_t>(data[3]) << 8);
        if (length != size - 4) return;
        const auto identity = m_peerIds.find(actualSender);
        const bool direct = identity != m_peerIds.end() && identity->second == from;
        const bool trustedRelay = network::NetworkState::instance().isClient() && actualSender == m_relayPeer;
        if (!direct && !trustedRelay) return;
        const auto findPeer = [&](uint8_t id) -> uint64_t {
            for (const auto& [remote, peer] : m_peerIds) if (peer == id) return remote;
            return 0;
        };
        if (m_localPeerId != 0 && to == m_localPeerId) {
            if (const auto sender = findPeer(from)) {
                ++m_forwardDepth;
                onPacket(sender, data + 4, length);
                --m_forwardDepth;
            }
        } else if (const auto target = findPeer(to); target && m_forwardingEnabled && network::NetworkState::instance().isServer()) {
            sendSubpacket(target, RpcConnection::buildForward(to, from, data + 4, static_cast<uint16_t>(length)));
        }
    }

    void RpcManager::setPacketHandler(PacketHandler h) {
        m_packetHandler = std::move(h);
        for (auto& [id, c] : m_connections) wireConnection(c, id);
    }

    void RpcManager::setTransformHandler(TransformHandler h) {
        m_transformHandler = std::move(h);
        for (auto& [id, c] : m_connections) wireConnection(c, id);
    }

    void RpcManager::setWorldChunkHandler(WorldChunkHandler h) {
        m_worldChunkHandler = std::move(h);
        for (auto& [id, c] : m_connections) wireConnection(c, id);
    }

    static bool isPositionPacket(const std::vector<uint8_t>& payload) {
        if (payload.empty()) return false;
        switch (static_cast<RpcConnection::SubType>(payload[0])) {
            case RpcConnection::SubType::Body:
            case RpcConnection::SubType::Unit:
            case RpcConnection::SubType::UnitPosition:
                return true;
            default:
                return false;
        }
    }

    bool RpcManager::sendSubpacket(uint64_t remoteSteamId, std::vector<uint8_t> payload) {
        if (isPositionPacket(payload)) notePositionUpdate();
        connection(remoteSteamId).queueSubpacket(std::move(payload));
        return true;
    }

    void RpcManager::broadcastSubpacket(const std::vector<uint8_t>& payload) {
        if (isPositionPacket(payload)) notePositionUpdate();
        // Unit lifecycle packets go over Network's client list, not every connection. A host can
        // have a self RPC connection; echoing SpawnUnit there creates a second local unit without
        // extensions.
        for (const uint64_t id : m_clients) {
            const auto it = m_connections.find(id);
            if (it != m_connections.end()) it->second.queueSubpacket(payload);
        }
    }

    void RpcManager::setUseCompression(bool on) {
        m_useCompression = on;
        for (auto& [id, c] : m_connections) c.setUseCompression(on);
    }

    uint64_t RpcManager::handshake(uint64_t remoteSteamId) {
        if (network::NetworkState::instance().isClient() && !m_relayPeer) m_relayPeer = remoteSteamId;
        m_accepting = true; // initiating a session: admit peers again
        m_transport->setAccepting(true);
        connection(remoteSteamId);
        return remoteSteamId;
    }

    void RpcManager::setAccepting(bool on) {
        m_accepting = on;
        m_transport->setAccepting(on);
    }

    bool RpcManager::send(uint64_t remoteSteamId, const std::string& msgName, const RpcArgs& args) {
        const auto id = RpcRegistry::instance().idOf(msgName);
        if (!id) return false;
        const RpcMessageDef* def = RpcRegistry::instance().byId(*id);
        if (!def) return false;
        if (args.size() != def->params.size()) return false;

        BitWriter w;
        try { encodeMessage(w, *def, args); } catch (const std::exception&) { return false; }
        connection(remoteSteamId).queueRpc(w.bytes(), def->channel);
        return true;
    }

    bool RpcManager::broadcast(const std::string& msgName, const RpcArgs& args) {
        const auto id = RpcRegistry::instance().idOf(msgName);
        if (!id) return false;
        const RpcMessageDef* def = RpcRegistry::instance().byId(*id);
        if (!def) return false;
        if (args.size() != def->params.size()) return false;

        BitWriter w;
        try { encodeMessage(w, *def, args); } catch (const std::exception&) { return false; }
        const auto& body = w.bytes();
        for (auto& [rid, c] : m_connections) c.queueRpc(body, def->channel);
        return true;
    }

    void RpcManager::applyDeferred() {
        if (m_resetPending) { m_resetPending = false; doReset(); }
        auto removals = std::move(m_removePending);
        m_removePending.clear();
        for (auto id : removals) removeConnection(id);
    }

    void RpcManager::resetConnection(uint64_t remoteSteamId) {
        // Native first calls remove_client + remove_co_client, then finds the
        // connection by address and appends it to the pending-reset vector.
        removeClient(remoteSteamId);
        removeCoClient(remoteSteamId);
        if (!m_connections.contains(remoteSteamId)) return;
        m_dispatch.discardPeer(remoteSteamId);
        if (std::find(m_removePending.begin(), m_removePending.end(), remoteSteamId) == m_removePending.end())
            m_removePending.push_back(remoteSteamId);
    }

    void RpcManager::unbind() {
        if (m_udp) m_udp->closeSocket();
        m_serverAddress.reset();
        clearPeerLists();
        reset(); // accepting=false + destroy every connection (deferred while pumping/sending)
        if (!m_inPump) m_removePending.clear();
    }

    void RpcManager::setDisconnected() {
        m_serverAddress.reset();
        clearPeerLists();
    }

    // ---- client / co-client lists + RPCCaller target sets (see RpcManager.hpp) ----
    namespace {
        void eraseAddress(std::vector<uint64_t>& list, uint64_t a) { std::erase(list, a); }
        bool hasAddress(const std::vector<uint64_t>& list, uint64_t a) {
            return std::find(list.begin(), list.end(), a) != list.end();
        }
    }

    void RpcManager::addClient(uint64_t address) {
        removeClient(address);
        connection(address); // native find-or-creates the connection 
        m_clients.push_back(address);
    }
    void RpcManager::addCoClient(uint64_t address) {
        removeCoClient(address);
        connection(address);
        m_coClients.push_back(address);
    }
    void RpcManager::removeClient(uint64_t address) {
        eraseAddress(m_clients, address);
        m_clientPositions.erase(address);
    }
    void RpcManager::removeCoClient(uint64_t address) { eraseAddress(m_coClients, address); }
    bool RpcManager::isClient(uint64_t address) const { return hasAddress(m_clients, address); }
    bool RpcManager::isCoClient(uint64_t address) const { return hasAddress(m_coClients, address); }
    void RpcManager::clearPeerLists() {
        m_clients.clear();
        m_coClients.clear();
        m_clientPositions.clear();
    }

    void RpcManager::setClientPosition(uint64_t address, float x, float y, float z) {
        if (!isClient(address)) return;
        m_clientPositions[address] = ClientPosition{x, y, z};
    }

    std::vector<uint64_t> RpcManager::clientsWithinDistance(float x, float y, float z,
                                                            float distance) const {
        if (!network::NetworkState::instance().isServer()) return {};
        std::vector<uint64_t> result;
        for (const uint64_t address : m_clients) {
            ClientPosition pos;
            if (const auto it = m_clientPositions.find(address); it != m_clientPositions.end())
                pos = it->second;
            const float dx = pos.x - x;
            const float dy = pos.y - y;
            const float dz = pos.z - z;
            if (std::sqrt(dx * dx + dy * dy + dz * dz) <= distance) result.push_back(address);
        }
        return result;
    }

    void RpcManager::notePositionUpdate() {
        m_positionUpdateTime = now();
    }

    float RpcManager::timeSincePositionAck() const {
        if (m_positionUpdateTime == 0.0) return 0.0f;
        return static_cast<float>(now() - m_positionUpdateTime);
    }

    std::vector<uint64_t> RpcManager::clientsTargets() const {
        return network::NetworkState::instance().isServer() ? m_clients : std::vector<uint64_t>{};
    }

    std::vector<uint64_t> RpcManager::serverTargets(uint64_t self) const {
        const auto& state = network::NetworkState::instance();
        if (state.isServer()) return {self};
        if (state.isClient() && m_serverAddress) return {*m_serverAddress};
        return {};
    }

    std::vector<uint64_t> RpcManager::allTargets(uint64_t self) const {
        const auto& state = network::NetworkState::instance();
        if (state.isClient()) return {};
        std::vector<uint64_t> out;
        if (state.isServer()) out = m_clients;
        out.push_back(self);
        return out;
    }

    std::vector<uint64_t> RpcManager::withoutAddress(std::vector<uint64_t> targets, uint64_t excluded) {
        std::erase(targets, excluded);
        return targets;
    }

    size_t RpcManager::sendToTargets(const std::vector<uint64_t>& targets, const std::string& msgName, const RpcArgs& args) {
        size_t sent = 0;
        for (const uint64_t target : targets) if (send(target, msgName, args)) ++sent;
        return sent;
    }

    uint64_t RpcManager::loopbackAddress() const {
        const uint16_t port = m_udp && m_udp->isBound() ? m_udp->localEndpoint().port : uint16_t{0};
        return IPv4Endpoint{0x7f000001u, port}.token();
    }

    // ---- timeouts / persistence / throttle flag / QoS ----
    void RpcManager::setTimeout(uint64_t remote, double seconds) { connection(remote).setTimeout(seconds, now()); }

    void RpcManager::resetAllTimeouts(double seconds) {
        const double t = now();
        for (auto& [id, c] : m_connections) c.setTimeout(seconds, t);
    }

    std::pair<double, double> RpcManager::timeoutRange(const std::vector<uint64_t>& remotes) const {
        bool any = false;
        double lo = 0.0, hi = 0.0;
        for (const uint64_t remote : remotes) {
            const auto it = m_connections.find(remote);
            if (it == m_connections.end()) continue;
            const double v = it->second.timeoutSeconds();
            lo = any ? (std::min)(lo, v) : v;
            hi = any ? (std::max)(hi, v) : v;
            any = true;
        }
        return {lo, hi};
    }

    void RpcManager::setConnectionPersistent(uint64_t remote, bool persistent) {
        const auto it = m_connections.find(remote); // native: find only
        if (it != m_connections.end()) it->second.setPersistent(persistent);
    }

    bool RpcManager::connectionPersistent(uint64_t remote) const {
        const auto it = m_connections.find(remote);
        return it != m_connections.end() && it->second.persistent();
    }

    void RpcManager::setThrottlingDisabled(uint64_t remote, bool disabled) {
        connection(remote).setThrottlingDisabled(disabled);
    }

    bool RpcManager::throttlingDisabled(uint64_t remote) const {
        const auto it = m_connections.find(remote);
        return it != m_connections.end() && it->second.throttlingDisabled();
    }

    RpcConnection::QosStats RpcManager::qos(uint64_t remote) const {
        const auto it = m_connections.find(remote);
        if (it == m_connections.end()) return {};
        auto stats = it->second.qosStats(now());
        if (m_fpsProvider) stats.fps = m_fpsProvider();
        return stats;
    }

    // Removes every non-persistent connection whose timeout elapsed. Goes through the deferred
    // removeConnection path (callers hold m_inPump).
    // ASSUMPTION: no Lua notification is fired and the client lists are left alone; Lua notices
    // through its own receive_silent_time checks / missing connection.
    void RpcManager::sweepTimeouts(double now) {
        std::vector<uint64_t> expired;
        for (const auto& [id, c] : m_connections)
            if (!c.persistent() && c.timedOut(now) &&
                std::find(m_removePending.begin(), m_removePending.end(), id) == m_removePending.end())
                expired.push_back(id);
        for (const uint64_t id : expired) {
            std::printf("[rpc] connection %llu timed out, removing\n", static_cast<unsigned long long>(id));
            removeConnection(id);
        }
    }

    void RpcManager::update() {
        applyDeferred(); // queued Network:reset_connection requests
        // pump dispatches received RPCs into Lua, which may reentrantly call reset; defer the
        // structural clear until we're back out (see m_inPump in the header).
        m_inPump = true;
        m_transport->pump();
        m_inPump = false;
        applyDeferred();

        const double now = this->now();
        // Native loading update takes the reduced path,
        // without Lua send callbacks. Asset reads pump this path mid-init/exec.
        // Copy the callback only outside loading: it may replace/clear the member.
        const SendCallback callback = loadingState() ? SendCallback{} : m_sendCallback;
        const auto queuedForRemoval = [this](uint64_t id) {
            return std::find(m_removePending.begin(), m_removePending.end(), id) != m_removePending.end();
        };
        std::vector<uint64_t> ids;
        ids.reserve(m_connections.size());
        for (const auto& [rid, c] : m_connections) ids.push_back(rid);
        // The callback may send RPCs (creating connections), reset connections or the whole session.
        // Structural removal is deferred while m_inPump is set, so iterating a snapshot of ids and
        // re-finding each connection keeps every access valid.
        m_inPump = true;
        for (const uint64_t remote : ids) {
            if (m_resetPending) break;
            if (!m_connections.contains(remote) || queuedForRemoval(remote)) continue;
            if (callback) callback(remote, false);
            const auto it = m_connections.find(remote);
            if (it == m_connections.end()) continue;
            RpcConnection::SendFn sendFn = [this, remote](const std::vector<uint8_t>& frame) {
                return m_transport->send(remote, frame.data(), frame.size(), Channel::Reliable);
            };
            RpcConnection::SendFn unreliableFn = [this, remote](const std::vector<uint8_t>& frame) {
                return m_transport->send(remote, frame.data(), frame.size(), Channel::Unreliable);
            };
            it->second.update(sendFn, now, unreliableFn);
            if (callback) callback(remote, true);
        }
        sweepTimeouts(now); // last step of Network::update
        m_inPump = false;
        applyDeferred();
    }

    void RpcManager::reset() {
        // The accepting flag is just a bool — safe to flip immediately so further datagrams in the
        // current pump are refused. The structural teardown is deferred if we're mid-dispatch.
        m_accepting = false;
        m_transport->setAccepting(false);
        if (m_inPump) { m_resetPending = true; return; }
        doReset();
    }

    void RpcManager::doReset() {
        // Flush queued RPCs (e.g. set_peer_left) before tearing down, so the remote peer
        // is notified that we're leaving. Without this, the host (original the reference client) keeps the
        // player visible until the P2P keepalive times out.
        for (auto& [rid, c] : m_connections) {
            uint64_t remote = rid;
            RpcConnection::SendFn sendFn = [this, remote](const std::vector<uint8_t>& frame) {
                return m_transport->send(remote, frame.data(), frame.size(), Channel::Reliable);
            };
            c.flushQueuedRpc(sendFn);
        }
        m_dispatch.clear(); // messages held during loading belonged to the session being torn down
        // Do NOT call closeSession here — CloseP2PSessionWithUser would abort pending
        // SendP2PPacket transmissions, dropping the set_peer_left we just flushed above.
        // Instead, let onPacket close the session on the next incoming keepalive packet
        // (it already does so when m_accepting == false). This gives Steam time to deliver
        // our pending outgoing packets before the P2P session is torn down.
        m_connections.clear();
        m_peerIds.clear();
        m_localPeerId = 0;
        m_relayPeer = 0;
    }

    void RpcManager::onPacket(uint64_t remoteId, const uint8_t* data, size_t size) {
        if (std::find(m_removePending.begin(), m_removePending.end(), remoteId) != m_removePending.end()) return;
        // After a leave/disconnect we no longer admit peers. Drop every incoming datagram and tear
        // down its Steam P2P session so the sender's keepalive fails and it drops us — otherwise
        // we'd keep answering windistrib_p2p_ping forever and the host would never see us leave.
        // This also avoids resurrecting a connection (onPacket used to get-or-create one) or
        // re-dispatching onto a connection that a mid-pump leave has queued for teardown.
        if (!m_accepting) {
            m_transport->closeSession(remoteId);
            return;
        }
        RpcConnection& c = connection(remoteId);
        const double now = this->now();
        c.markReceived(now); // any datagram, keepalives included, resets the silence
        // Decode one RPC ([u16 msg_id][params]) from the reader; dispatch only if not a dup.
        RpcConnection::DecodeFn decodeFn = [this, remoteId](BitReader& r, bool dispatch) {
            const size_t start = r.bytePos();
            uint16_t msgId = 0;
            RpcArgs args;
            if (!decodeMessage(r, RpcRegistry::instance(), msgId, args)) { r.fail(); return; }
            const auto* def = RpcRegistry::instance().byId(msgId);
            if (!def) { std::printf("[rpc] UNKNOWN msgId=%u from %llu\n", msgId, (unsigned long long)remoteId); return; }
            std::printf("[rpc] RECV '%s' from %llu dispatch=%d\n", def->name.c_str(), (unsigned long long)remoteId, dispatch ? 1 : 0);
            if (!dispatch) return; // retransmitted ordered RPC already handled — decoded, not re-run
            // No category in the dump → deliver to every receiver; only the matching handler runs.
            const size_t weight = r.bytePos() - start + args.size() * sizeof(RpcValue) + 128;
            if (!m_dispatch.post([this, remoteId, name = def->name, receiver = def->receiver,
                             direction = def->direction, args = std::move(args)] {
                const auto& state = network::NetworkState::instance();
                if (!canDeliver(remoteId)) return;
                if ((direction == 1 && !state.isServer()) || (direction == 2 && !state.isClient())) return;
                // A receiver can unregister itself or reset the session while it runs.
                std::vector<std::pair<std::string, Receiver>> targets;
                if (!receiver.empty()) {
                    const auto it = m_receivers.find(receiver);
                    if (it != m_receivers.end()) targets.push_back(*it);
                } else {
                    for (const auto& entry : m_receivers) targets.push_back(entry);
                }
                for (auto& [category, recv] : targets) {
                    if (!canDeliver(remoteId)) break;
                    if (recv) recv(category, name, args, remoteId);
                }
            }, weight, remoteId)) reset();
        };
        c.onReceive(data, size, decodeFn, now);
    }

}
