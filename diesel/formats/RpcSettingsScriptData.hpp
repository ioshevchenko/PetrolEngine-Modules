#pragma once

#include <cstdint>
#include <span>

namespace network::rpc {
    class RpcRegistry;
}

namespace diesel {
    void decodeRpcSettingsScriptData(network::rpc::RpcRegistry& reg, std::span<const uint8_t> bytes);
}
