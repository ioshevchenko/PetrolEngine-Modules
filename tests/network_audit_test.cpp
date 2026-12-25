#include "test_main.hpp"
#include "diesel/network/Quantization.hpp"
#include "diesel/network/RpcConnection.hpp"
#include "diesel/network/RpcRegistry.hpp"
#include "diesel/network/WorldStream.hpp"
#include "diesel/network/DeferredDispatch.hpp"
#include "diesel/network/RpcCodec.hpp"
#include "diesel/network/UnitDataBlob.hpp"
#include "diesel/network/UnitNetworkManager.h"
#include <cmath>
#include <limits>

using namespace network::rpc;

static std::vector<uint8_t> auditFrame(const std::vector<uint8_t>& sub) {
    std::vector<uint8_t> out{0, 42, 0};
    out.insert(out.end(), sub.begin(), sub.end());
    return out;
}

TEST_CASE(audit_body_layout_and_identity_rotation) {
    uint16_t id = 17;
    float x = 123, y = -456, z = 789;
    auto frame = auditFrame(RpcConnection::buildBodyPacket(&id, &x, &y, &z, 1));
    RpcConnection c(1, false);
    int calls = 0;
    c.setBodyCallback([&](const RpcConnection::BodyState& body) {
        ++calls;
        CHECK_EQ(body.unitId, id);
        CHECK_EQ(body.bodyIndex, 0);
        CHECK(std::fabs(body.position.x-x) < 1.1f && std::fabs(body.position.y-y) < 1.1f && std::fabs(body.position.z-z) < 1.1f);
        CHECK(std::fabs(body.rotation.x) < .01f && std::fabs(body.rotation.y) < .01f && std::fabs(body.rotation.z) < .01f && body.rotation.w > .99f);
        CHECK(std::fabs(body.linearVelocity.x) < .01f && std::fabs(body.angularVelocity.z) < .01f);
    });
    c.onReceive(frame.data(), frame.size(), [](BitReader&, bool) {});
    CHECK_EQ(calls, 1);
}

TEST_CASE(audit_empty_transform_packets_are_not_emitted) {
    CHECK(RpcConnection::buildBodyPacket(nullptr, nullptr, nullptr, nullptr, 0).empty());
    CHECK(RpcConnection::buildUnitPacket(nullptr, nullptr, nullptr, nullptr, 0).empty());
    CHECK(RpcConnection::buildUnitPositionPacket(nullptr, nullptr, nullptr, nullptr, 0).empty());
}

TEST_CASE(audit_truncated_packet_has_no_callback_or_ack) {
    RpcConnection c(1, false);
    int calls = 0;
    c.setPacketCallback([&](auto, const uint8_t*, size_t) { ++calls; });
    auto frame = auditFrame({static_cast<uint8_t>(RpcConnection::SubType::UnitSpawned), 1});
    c.onReceive(frame.data(), frame.size(), [](BitReader&, bool) {});
    CHECK_EQ(calls, 0);
    std::vector<std::vector<uint8_t>> sent;
    c.update([&](const auto& d) { sent.push_back(d); return true; }, 0);
    for (const auto& d : sent) {
        // The initial Wants handshake is allowed, an ACK for packet 42 is not.
        CHECK(!(d.size() >= 6 && d[3] == 0 && d[4] == 42 && d[5] == 0));
    }
}

TEST_CASE(audit_reassembly_rejects_short_chunks) {
    using namespace worldsync;
    BlobReassembler r;
    WorldChunk c{1, 0, 2, {7}};
    CHECK(!r.feed(c));
    c.data = {7, 8};
    auto complete = r.feed(c);
    CHECK(complete && *complete == c.data);
}

TEST_CASE(audit_dispatch_reset_clears_loading) {
    DeferredDispatch d;
    d.setLoading(true);
    d.clear();
    int calls = 0;
    d.post([&] { ++calls; });
    CHECK_EQ(calls, 1);
    CHECK(!d.loading());
}

TEST_CASE(audit_rpc_delivery_channels_have_distinct_frames) {
    RpcConnection c(1, false);
    c.queueRpc({0, 0}, Channel::Unreliable);
    c.queueRpc({0, 0}, Channel::Reliable);
    c.queueRpc({0, 0}, Channel::Ordered);
    std::vector<std::vector<uint8_t>> reliable, unreliable;
    c.update([&](const auto& d) { reliable.push_back(d); return true; }, 0,
             [&](const auto& d) { unreliable.push_back(d); return true; });
    CHECK_EQ(unreliable.size(), size_t(1));
    if (!unreliable.empty()) CHECK_EQ(unreliable[0][3], uint8_t(4));
    bool sawReliable = false, sawOrdered = false;
    for (const auto& d : reliable) {
        if (d.size() >= 7 && d[3] == 1 && d[6] == 5) sawReliable = true;
        if (d.size() >= 7 && d[3] == 2 && d[6] == 6) sawOrdered = true;
    }
    CHECK(sawReliable && sawOrdered);
    const auto before = unreliable.size();
    c.update([&](const auto&) { return true; }, 1,
             [&](const auto& d) { unreliable.push_back(d); return true; });
    CHECK_EQ(unreliable.size(), before);
}

TEST_CASE(audit_unknown_rpc_cannot_deliver_later_subpacket_or_ack) {
    RpcConnection c(1, false);
    int calls = 0;
    c.setPacketCallback([&](auto, const uint8_t*, size_t) { ++calls; });
    auto d = auditFrame({4, 255, 255, 24, 1, 0, 0, 0});
    c.onReceive(d.data(), d.size(), [](BitReader& r, bool) {
        uint16_t id; RpcArgs args;
        if (!decodeMessage(r, RpcRegistry::instance(), id, args)) r.fail();
    });
    CHECK_EQ(calls, 0);
    std::vector<std::vector<uint8_t>> out;
    c.update([&](const auto& f) { out.push_back(f); return true; }, 0);
    for (const auto& f : out) CHECK(f[3] != 0);
}

TEST_CASE(audit_strings_reject_wire_length_overflow) {
    RpcMessageDef def{};
    ParamSpec p; p.type = ParamType::String; def.params.push_back(p);
    BitWriter w;
    bool rejected = false;
    try { encodeMessage(w, def, {RpcValue(std::string(256, 'x'))}); }
    catch (const std::length_error&) { rejected = true; }
    CHECK(rejected);
}

TEST_CASE(audit_inflate_is_bounded_and_nonzero_flags_decode) {
    const std::vector<uint8_t> bytes(3000, 0);
    auto z = zlibDeflate(bytes);
    CHECK(!zlibInflate(z.data(), z.size(), 1755));
    CHECK(zlibInflate(z.data(), z.size(), 3000).has_value());
    auto sub = RpcConnection::buildUnitSpawned(123);
    auto raw = auditFrame(sub);
    z = zlibDeflate(raw.data() + 1, raw.size() - 1);
    z.insert(z.begin(), 2);
    RpcConnection c(1, false);
    int calls = 0;
    c.setPacketCallback([&](auto, const uint8_t*, size_t) { ++calls; });
    c.onReceive(z.data(), z.size(), [](BitReader&, bool) {});
    CHECK_EQ(calls, 1);
}

TEST_CASE(audit_snapshot_rejects_extra_bytes_and_count_overflow) {
    using namespace worldsync;
    auto blob = serializeBlob({});
    blob.push_back(0);
    CHECK(!deserializeBlob(blob));
    UnitSnapshot u; u.elements.resize(128);
    bool rejected = false;
    try { serializeBlob({u}); } catch (const std::length_error&) { rejected = true; }
    CHECK(rejected);
    CHECK_EQ(bits_needed(0xFFFFFFFFu), 32);
}

TEST_CASE(audit_registry_allocation_skips_client_ids) {
    auto& registry = core::manager::UnitNetworkManager::instance();
    registry.clear();
    // The registry never dereferences units: identity-only sentinels suffice here.
    int a, b, c;
    auto* first = reinterpret_cast<GameObject*>(&a);
    auto* second = reinterpret_cast<GameObject*>(&b);
    auto* third = reinterpret_cast<GameObject*>(&c);
    registry.clientRegister(first, 1);
    CHECK_EQ(registry.hostRegister(second), uint16_t(2));
    registry.clientRegister(third, 4095);
    CHECK_EQ(registry.wireIdOf(third), registry.kInvalidUnitId);
    registry.unregister(second);
    registry.clientRegister(third, 2);
    CHECK_EQ(registry.hostRegister(second), uint16_t(3));
    registry.clear();
}

TEST_CASE(audit_body_reference_preserves_catalog_tag_and_body_index) {
    auto& reg = RpcRegistry::instance(); reg.clear();
    RpcMessageDef def{}; def.name = "body_ref";
    ParamSpec p; p.type = ParamType::Body; def.params.push_back(p);
    reg.add(def); def.id = 0;
    BitWriter w;
    encodeMessage(w, def, {RpcValue(UnitRef{123, 1, 7, true})});
    BitReader r(w.bytes()); uint16_t id; RpcArgs args;
    CHECK(decodeMessage(r, reg, id, args));
    CHECK_EQ(args.size(), size_t(1));
    if (!args.empty()) {
        CHECK_EQ(args[0].asUnitRef().tag, uint8_t(1));
        CHECK_EQ(args[0].asUnitRef().id, 123);
        CHECK_EQ(args[0].asUnitRef().bodyIndex, 7);
        CHECK(args[0].asUnitRef().body);
    }
    reg.clear();
}

TEST_CASE(audit_deferred_queue_enforces_bounds_and_discards_peer) {
    DeferredDispatch d; d.setLoading(true);
    int first = 0, second = 0;
    CHECK(d.post([&] { ++first; }, 128, 1));
    CHECK(d.post([&] { ++second; }, 128, 2));
    d.discardPeer(1);
    CHECK(!d.post([] {}, 16 * 1024 * 1024, 3));
    d.setLoading(false);
    CHECK_EQ(first, 0); CHECK_EQ(second, 1);
}

TEST_CASE(audit_registry_rejects_unknown_types_and_invalid_widths) {
    auto& reg = RpcRegistry::instance();
    for (const std::string xml : {
        "<network><message name='bad'><param type='typo'/></message></network>",
        "<network><message name='bad'><param type='int' bits='33'/></message></network>",
        "<network><message name='bad'><param type='float' min='0' max='1' step='-1'/></message></network>"}) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(xml.data());
        CHECK_EQ(reg.loadFromSettings({bytes, xml.size()}), size_t(0));
        CHECK(!reg.loaded());
    }
}

TEST_CASE(audit_send_status_uses_delivery_names) {
    RpcConnection c(1, false);
    c.queueRpc({0, 0}, Channel::Unreliable);
    c.queueRpc({0, 0}, Channel::Reliable);
    c.queueRpc({0, 0}, Channel::Ordered);
    auto status = c.sendStatus();
    CHECK_EQ(status["unreliable"], size_t(1));
    CHECK_EQ(status["reliable"], size_t(1));
    CHECK_EQ(status["ordered"], size_t(1));
    c.dropUnreliable(); status = c.sendStatus(); CHECK_EQ(status["unreliable"], size_t(0));
}

TEST_CASE(ida_snapshot_wire_id_is_12bit_field_not_global_slot_id) {
    using namespace worldsync;
    UnitSnapshot snapshot;
    snapshot.spawn_index = 17;
    snapshot.ext_id = 90000;
    auto bytes = serializeBlob({snapshot});
    auto decoded = deserializeBlob(bytes);
    CHECK(decoded.has_value()); if (!decoded) return;
    int identity;
    auto* unit = reinterpret_cast<GameObject*>(&identity);
    auto& registry = core::manager::UnitNetworkManager::instance(); registry.clear();
    const auto id = decoded->units[0].networkId();
    if (id >= 0 && id <= registry.kMaxUnitId) registry.clientRegister(unit, static_cast<uint16_t>(id));
    CHECK_EQ(registry.byWireId(17), unit);
    CHECK_EQ(decoded->units[0].ext_id, 90000);
    registry.clear();
}

TEST_CASE(ida_body_position_has_semantic_100000_clamp) {
    uint16_t id = 1;
    float x = 120000, y = 0, z = 0;
    auto bytes = auditFrame(RpcConnection::buildBodyPacket(&id, &x, &y, &z, 1));
    RpcConnection connection(1, false);
    int calls = 0;
    connection.setBodyCallback([&](const auto& body) { ++calls; CHECK_EQ(body.position.x, 100000.f); });
    connection.onReceive(bytes.data(), bytes.size(), [](BitReader&, bool) {});
    CHECK_EQ(calls, 1);
}

TEST_CASE(ida_rotation_writer_preserves_native_input_and_float_rounding) {
    RpcMessageDef def{}; def.id = 0;
    ParamSpec param; param.type = ParamType::Rotation; def.params.push_back(param);
    BitWriter writer;
    encodeMessage(writer, def, {RpcValue(core::math::Quaternion(.3f, .4f, 0.f, .8f))});
    BitReader r(writer.bytes());
    r.readBits(16);
    CHECK_EQ(r.readBits(2), uint32_t(3));
    // Does not normalize; pinned interpolation outputs. Step is the per-param
    // value 1.44f/255 (z=0 -> 128; the old dumped 0.00564706 gave 127).
    CHECK_EQ(r.readBits(8), uint32_t(181));
    CHECK_EQ(r.readBits(8), uint32_t(198));
    CHECK_EQ(r.readBits(8), uint32_t(128));
}

TEST_CASE(ida_unit_zero_is_valid_and_not_a_nil_reference) {
    auto& registry = core::manager::UnitNetworkManager::instance(); registry.clear();
    int identity; auto* unit = reinterpret_cast<GameObject*>(&identity);
    registry.clientRegister(unit, 0);
    CHECK_EQ(registry.byWireId(0), unit);
    RpcMessageDef def{}; ParamSpec p; p.type = ParamType::Unit; def.params.push_back(p);
    BitWriter w; encodeMessage(w, def, {RpcValue(UnitRef{0})});
    BitReader r(w.bytes()); r.readBits(16);
    CHECK_EQ(r.readBits(2), uint32_t(0));
    CHECK_EQ(r.readBits(12), uint32_t(1)); // native id0 = raw1 with base−1; raw0 is nil
    registry.clear();
}

TEST_CASE(ida_quaternion_float32_add_half_precedes_truncation) {
    // Rotation descriptors are per-param now (global rot_* no longer feed the codec), so pin the
    // shared float32 quantizer directly: ADDSS rounds 0x3EFFFFFF + 0.5f to 1.0f before CVTTSS2SI;
    // double llround would give 0.
    CHECK_EQ(quantizeFloat32(std::nextafter(.5f, 0.f), 0.f, 1.f, 1.f, 0, 1), uint32_t(1));
}

TEST_CASE(invalid_omitted_quaternion_component_is_rejected) {
    RpcMessageDef def{}; ParamSpec p; p.type = ParamType::Rotation; def.params.push_back(p);
    BitWriter w; bool rejected = false;
    try { encodeMessage(w, def, {RpcValue(core::math::Quaternion((std::numeric_limits<float>::quiet_NaN)(), 0, 0, 1))}); }
    catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
}

TEST_CASE(ida_nil_body_keeps_body_index_minus_one) {
    RpcMessageDef def{}; ParamSpec p; p.type = ParamType::Body; def.params.push_back(p);
    for (const auto value : {RpcValue(), RpcValue(UnitRef{})}) {
        BitWriter w; encodeMessage(w, def, {value});
        BitReader r(w.bytes()); r.readBits(16);
        CHECK_EQ(r.readBits(2), uint32_t(0));
        CHECK_EQ(r.readBits(12), uint32_t(0));
        CHECK_EQ(r.readBits(10), uint32_t(0)); // native index−1 relative to base−1
    }
}

TEST_CASE(ida_tag1_resolves_global_slot_separately_from_network_id) {
    auto& registry = core::manager::UnitNetworkManager::instance(); registry.clear();
    int networkObject, globalObject;
    auto* network = reinterpret_cast<GameObject*>(&networkObject);
    auto* global = reinterpret_cast<GameObject*>(&globalObject);
    registry.clientRegister(network, 17);
    registry.registerSlot(global, 90000);
    auto& reg = RpcRegistry::instance(); reg.clear();
    RpcMessageDef def{}; ParamSpec p; p.type = ParamType::Unit; def.params.push_back(p); reg.add(def);
    BitWriter w; encodeMessage(w, def, {RpcValue(UnitRef{90000, 1})});
    BitReader r(w.bytes()); uint16_t id; RpcArgs args;
    CHECK(decodeMessage(r, reg, id, args));
    CHECK_EQ(args.size(), size_t(1));
    if (!args.empty()) {
        CHECK_EQ(args[0].asUnitRef().tag, uint8_t(1));
        CHECK_EQ(registry.bySlotId(args[0].asUnitRef().id), global);
    }
    CHECK_EQ(registry.byWireId(17), network);
    registry.unregister(global);
    CHECK_EQ(registry.bySlotId(90000), nullptr);
    reg.clear(); registry.clear();
}

TEST_CASE(snapshot_slot_fallback_preserves_imported_global_identity) {
    auto& registry = core::manager::UnitNetworkManager::instance(); registry.clear();
    int importedObject, localObject;
    auto* imported = reinterpret_cast<GameObject*>(&importedObject);
    auto* local = reinterpret_cast<GameObject*>(&localObject);
    registry.registerSlot(imported, 42);
    const auto fallback = registry.ensureSlot(local, 42);
    CHECK(fallback >= 0 && fallback != 42);
    CHECK_EQ(registry.bySlotId(42), imported);
    CHECK_EQ(registry.bySlotId(fallback), local);
    CHECK_EQ(registry.ensureSlot(local, 17), fallback); // stable across repeated snapshots
    registry.clear();
}
