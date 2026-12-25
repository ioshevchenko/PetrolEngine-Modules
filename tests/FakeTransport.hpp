#pragma once
#include "network/IP2PTransport.hpp"
#include <cstdint>
#include <vector>

// Steam-free IP2PTransport for tests: records outgoing frames and lets a test inject
// incoming bytes into the receive callback.
struct FakeTransport : network::rpc::IP2PTransport {
    struct Sent { uint64_t remoteId; std::vector<uint8_t> data; network::rpc::Channel ch; };

    std::vector<Sent> sent;
    bool accepting = false;
    ReceiveCallback recv;

    void setReceiveCallback(ReceiveCallback cb) override { recv = std::move(cb); }
    void setAccepting(bool on) override { accepting = on; }
    bool send(uint64_t remoteId, const uint8_t* data, size_t size, network::rpc::Channel ch) override {
        sent.push_back(Sent{remoteId, std::vector<uint8_t>(data, data + size), ch});
        return true;
    }
    void pump() override {}
    void closeSession(uint64_t) override {}

    // Test helper: simulate a packet arriving from `from`.
    void deliver(uint64_t from, const uint8_t* data, size_t size) {
        if (recv) recv(from, data, size);
    }
};
