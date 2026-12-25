#include "test_main.hpp"
#include "diesel/network/RpcRegistry.hpp"
#include "diesel/network/RpcCodec.hpp"
#include <cmath>

// Pinned-byte tests for numeric RPC params (float ctor, int, rotation builder, raw
// float writer). Message id 0 -> first two bytes are 0.
using namespace network::rpc;

static const RpcMessageDef* load(const std::string& params) {
    const std::string xml = "<network><message name='numeric_probe'>" + params + "</message></network>";
    auto& reg = RpcRegistry::instance();
    CHECK_EQ(reg.loadFromSettings({reinterpret_cast<const uint8_t*>(xml.data()), xml.size()}), size_t(1));
    return reg.byId(0);
}
static std::vector<uint8_t> enc(const RpcMessageDef& d, const RpcArgs& a) {
    BitWriter w; encodeMessage(w, d, a); return w.bytes();
}
static RpcArgs dec(const std::vector<uint8_t>& b) {
    BitReader r(b); uint16_t id = 0; RpcArgs a;
    CHECK(decodeMessage(r, RpcRegistry::instance(), id, a));
    return a;
}

TEST_CASE(bare_float_is_25bit_quantized_pm100000_step_001) {
    const auto* d = load("<param type='float'/>"); CHECK(d); if (!d) return;
    CHECK_EQ(d->params[0].bits, 25);
    CHECK(enc(*d, {RpcValue(1.0f)}) == (std::vector<uint8_t>{0, 0, 0xE4, 0x96, 0x98, 0x00}));   // 10000100
    CHECK(enc(*d, {RpcValue(100000.f)}) == (std::vector<uint8_t>{0, 0, 0x00, 0x2D, 0x31, 0x01})); // 20000000
    CHECK(enc(*d, {RpcValue(-5e6f)}) == (std::vector<uint8_t>{0, 0, 0, 0, 0, 0}));               // clamped
    const auto a = dec({0, 0, 0xE4, 0x96, 0x98, 0x00});
    CHECK_EQ(a.size(), size_t(1));
    if (a.size() == 1) CHECK(std::fabs(a[0].asFloat() - 1.0f) < 0.011f);
}

TEST_CASE(real_reload_weapon_params_bare_int_then_bare_float) {
    const auto* d = load("<param type='unit'/><param type='int'/><param type='float'/>"); CHECK(d); if (!d) return;
    CHECK_EQ(d->params[1].bits, 27);
    BitWriter w; encodeMessage(w, *d, {RpcValue(UnitRef{0}), RpcValue(int32_t(1)), RpcValue(1.5f)});
    BitReader r(w.bytes()); r.readBits(16); r.readBits(14);
    CHECK_EQ(r.readBits(27), uint32_t((1 << 25) + 1));
    CHECK_EQ(r.readBits(25), uint32_t(10000150));
}

TEST_CASE(float_with_explicit_range_derives_bits_from_levels_and_ignores_bits_attr) {
    const auto* d = load("<param type='float' min='0' max='1' step='0.25' bits='30'/>"); CHECK(d); if (!d) return;
    CHECK_EQ(d->params[0].bits, 3); // levels=4 -> bit_width(4)
    const std::vector<uint8_t> g{0, 0, 2};
    CHECK(enc(*d, {RpcValue(0.5f)}) == g);
    const auto a = dec(g);
    if (a.size() == 1) CHECK_EQ(a[0].asFloat(), 0.5f); else CHECK(false);
}

TEST_CASE(float_partial_attributes_use_native_defaults) {
    const auto* d = load("<param type='float' min='0'/>"); CHECK(d); if (!d) return;
    // max default 100000, step default 0.01 -> 1e7 levels -> 24 bits
    CHECK_EQ(d->params[0].bits, 24);
}

TEST_CASE(raw_float_is_byte_aligned_in_both_directions) {
    const auto* d = load("<param type='bool'/><param type='float' exact='true'/><param type='int' min='0' max='255'/>");
    CHECK(d); if (!d) return;
    const std::vector<uint8_t> g{0, 0, 1, 0, 0, 0xA0, 0x3F, 127};
    CHECK(enc(*d, {RpcValue(true), RpcValue(1.25f), RpcValue(int32_t(127))}) == g);
    const auto a = dec(g);
    if (a.size() == 3) { CHECK(a[0].asBool()); CHECK_EQ(a[1].asFloat(), 1.25f); CHECK_EQ(a[2].asInt(), 127); }
    else CHECK(false);
}

TEST_CASE(float_step_zero_is_raw_aligned) {
    const auto* d = load("<param type='float' step='0'/>"); CHECK(d); if (!d) return;
    CHECK(enc(*d, {RpcValue(1.0f)}) == (std::vector<uint8_t>{0, 0, 0, 0, 0x80, 0x3F}));
}

TEST_CASE(bare_int_is_27bit_pm2_pow_25) {
    const auto* d = load("<param type='int'/><param type='int' bits='5'/>"); CHECK(d); if (!d) return;
    CHECK_EQ(d->params[0].bits, 27);
    CHECK_EQ(d->params[1].bits, 27); // bits attribute ignored by native
    const auto b = enc(*d, {RpcValue(int32_t(5)), RpcValue(int32_t(2000000000))});
    // 27 bits of 0x2000005 then 27 bits of clamp(max)-min = 0x4000000, LSB-first
    BitReader r(b); r.readBits(16);
    CHECK_EQ(r.readBits(27), uint32_t(0x2000005));
    CHECK_EQ(r.readBits(27), uint32_t(0x4000000));
    const auto a = dec(b);
    if (a.size() == 2) { CHECK_EQ(a[0].asInt(), 5); CHECK_EQ(a[1].asInt(), 33554432); } else CHECK(false);
}

TEST_CASE(int_with_only_max_uses_default_min) {
    const auto* d = load("<param type='int' max='0'/>"); CHECK(d); if (!d) return;
    CHECK_EQ(d->params[0].bits, 26); // bit_width(2^25)
}

TEST_CASE(rotation_default_26_bits_is_tag2_plus_3x8) {
    const auto* d = load("<param type='rotation'/>"); CHECK(d); if (!d) return;
    const std::vector<uint8_t> g{0, 0, 3, 2, 2, 2};
    CHECK(enc(*d, {RpcValue(core::math::Quaternion(0, 0, 0, 1))}) == g);
}

TEST_CASE(rotation_bits_attribute_selects_component_width) {
    // comp max = (1 << ((bits-2)/3)) - 1; bits=20 -> 6-bit components, step 1.44f/63.
    const auto* d = load("<param type='rotation' bits='20'/><param type='int' min='0' max='255'/>"); CHECK(d); if (!d) return;
    const std::vector<uint8_t> g{0, 0, 0x7F, 0xDF, 0x97, 0x00};
    CHECK(enc(*d, {RpcValue(core::math::Quaternion(0, 0, 0, 1)), RpcValue(int32_t(9))}) == g);
    const auto a = dec(g);
    if (a.size() == 2) {
        CHECK(std::fabs(a[0].asQuat().w - 1.0f) < 0.05f);
        CHECK_EQ(a[1].asInt(), 9);
    } else CHECK(false);
}
