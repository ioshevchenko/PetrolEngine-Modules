#pragma once

#include "RpcRegistry.hpp"

namespace network::rpc::settings {
    void computeBits(ParamSpec& param);
    ParamType parseType(const std::string& type);
    Channel channelOf(const std::string& delivery);
    uint8_t directionOf(const std::string& check);
}
