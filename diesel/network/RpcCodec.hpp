#pragma once
#include "BitStream.hpp"
#include "RpcRegistry.hpp"
#include "RpcValue.hpp"

namespace network::rpc {

    // Schema-driven message encode/decode. No per-value type tags: each parameter is written/read
    // according to its ParamSpec. RPC body layout: [msg_id : u16 LE][params...].
    //
    // Quantization:
    // int : (clamp(v, min, max) - min) in def.bits bits
    // bool : 1 bit
    // float : exact/bitmask/non-quantized -> raw 32-bit byte-aligned; else round((v-min)/step) in def.bits bits
    // string/longstring/xuid/xnaddr : byte-aligned length prefix (u8; longstring u16) + raw bytes
    // vector3 : per-param range/step quantization, or raw 3 x f32 when exact/step 0
    // rotation : 2-bit largest-component tag + three quantized components
    // unit/object3d/body : tagged unit reference (network id / slot id / per-sender id), body adds an index
    // idstring64 : quantized integer id

    void encodeMessage(BitWriter& w, const RpcMessageDef& def, const RpcArgs& args);
    bool decodeMessage(BitReader& r, const RpcRegistry& reg, uint16_t& outId, RpcArgs& outArgs);

}
