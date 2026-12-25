#include "test_main.hpp"
#include "diesel/network/RpcRegistry.hpp"
#include "diesel/network/RpcCodec.hpp"
#ifdef PETROL_ENABLE_DIESEL
#include "diesel/formats/RpcSettingsScriptData.hpp"
#include "diesel/formats/ScriptDataWriter.hpp"
#endif
#include <bit>

using namespace network::rpc;

static const RpcMessageDef* loadVectorMessage(const std::string& params) {
    const std::string xml = "<network><message name='vector_probe'>" + params + "</message></network>";
    auto& registry = RpcRegistry::instance();
    CHECK_EQ(registry.loadFromSettings({reinterpret_cast<const uint8_t*>(xml.data()), xml.size()}), size_t(1));
    return registry.byId(0);
}

TEST_CASE(vector_exact_has_native_raw_alignment_and_preserves_following_param) {
    const auto* def = loadVectorMessage("<param type='bool'/><param type='vector3' exact='true'/><param type='int' min='0' max='255'/>");
    CHECK(def); if (!def) return;
    BitWriter writer;
    encodeMessage(writer, *def, {RpcValue(true), RpcValue(core::math::Vector3(1.25f, -2.5f, .125f)), RpcValue(int32_t(127))});
    // Native6493C0 aligns after the bool, copies 3 IEEE float32 values, then resumes params.
    const std::vector<uint8_t> golden{0,0,1, 0,0,0xA0,0x3F, 0,0,0x20,0xC0, 0,0,0,0x3E, 127};
    CHECK(writer.bytes() == golden);
    BitReader reader(golden); uint16_t id; RpcArgs args;
    CHECK(decodeMessage(reader, RpcRegistry::instance(), id, args));
    CHECK_EQ(args.size(), size_t(3));
    if (args.size() == 3) {
        CHECK(args[0].asBool());
        CHECK_EQ(args[1].asVec3().x, 1.25f); CHECK_EQ(args[1].asVec3().y, -2.5f); CHECK_EQ(args[1].asVec3().z, .125f);
        CHECK_EQ(args[2].asInt(), 127);
    }
}

TEST_CASE(vector_custom_range_derives_native_width_and_ignores_bits_attribute) {
    const auto* def = loadVectorMessage("<param type='vector3' min='0' max='7' step='1' bits='29'/><param type='int' min='0' max='255'/>");
    CHECK(def); if (!def) return;
    CHECK_EQ(def->params[0].bits, 3);
    BitWriter writer;
    encodeMessage(writer, *def, {RpcValue(core::math::Vector3(2,3,4)), RpcValue(int32_t(119))});
    const std::vector<uint8_t> golden{0,0,0x1A,0xEF,0}; // 3*3bits, then8bits, no vector alignment
    CHECK(writer.bytes() == golden);
    BitReader reader(golden); uint16_t id; RpcArgs args;
    CHECK(decodeMessage(reader, RpcRegistry::instance(), id, args));
    if (args.size() == 2) { CHECK_EQ(args[0].asVec3().y, 3.f); CHECK_EQ(args[1].asInt(), 119); }
    else CHECK(false);
}

TEST_CASE(vector_step_zero_selects_raw_instead_of_rejecting_catalog) {
    const auto* def = loadVectorMessage("<param type='vector3' step='0'/>");
    CHECK(def); if (!def) return;
    BitWriter writer; encodeMessage(writer, *def, {RpcValue(core::math::Vector3(1,2,3))});
    const std::vector<uint8_t> golden{0,0, 0,0,0x80,0x3F, 0,0,0,0x40, 0,0,0x40,0x40};
    CHECK(writer.bytes() == golden);
}

TEST_CASE(vector_level_limit_selects_raw_at_two_billion) {
    const auto* def = loadVectorMessage("<param type='vector3' min='0' max='2000000000' step='1'/>");
    CHECK(def); if (!def) return;
    BitWriter writer; encodeMessage(writer, *def, {RpcValue(core::math::Vector3(1,2,3))});
    const std::vector<uint8_t> golden{0,0, 0,0,0x80,0x3F, 0,0,0,0x40, 0,0,0x40,0x40};
    CHECK(writer.bytes() == golden);
    CHECK_EQ(def->params[0].bits, 0);
}

TEST_CASE(vector_constant_range_consumes_zero_bits_and_preserves_next_bool) {
    const auto* def = loadVectorMessage("<param type='vector3' min='3' max='3' step='1'/><param type='bool'/>");
    CHECK(def); if (!def) return;
    BitWriter writer; encodeMessage(writer, *def, {RpcValue(core::math::Vector3(4,5,6)), RpcValue(true)});
    const std::vector<uint8_t> golden{0,0,1};
    CHECK(writer.bytes() == golden);
    BitReader reader(golden); uint16_t id; RpcArgs args;
    CHECK(decodeMessage(reader, RpcRegistry::instance(), id, args));
    if (args.size() == 2) { CHECK_EQ(args[0].asVec3().x, 3.f); CHECK(args[1].asBool()); }
    else CHECK(false);
}

TEST_CASE(vector_bare_defaults_are_descriptor_local) {
    auto& registry = RpcRegistry::instance();
    const auto* def = loadVectorMessage("<param type='vector3'/>");
    CHECK(def); if (!def) return;
    const auto originalSync = registry.sync;
    registry.sync.vec3_bits = 3; registry.sync.vec3_min = 0; registry.sync.vec3_scale = 1;
    BitWriter writer; encodeMessage(writer, *def, {RpcValue(core::math::Vector3(0,0,0))});
    CHECK_EQ(def->params[0].bits, 25);
    BitReader r(writer.bytes()); r.readBits(16);
    CHECK_EQ(r.readBits(25), uint32_t(10000000));
    CHECK_EQ(r.readBits(25), uint32_t(10000000));
    CHECK_EQ(r.readBits(25), uint32_t(10000000));
    CHECK(!r.overflow());
    registry.sync = originalSync;
}

TEST_CASE(vector_quantized_decode_uses_native_float32_multiply_then_add) {
    const auto* def = loadVectorMessage("<param type='vector3'/>");
    CHECK(def); if (!def) return;
    BitWriter wire; wire.writeBits(0,16);
    wire.writeBits(10000001,25); wire.writeBits(10000000,25); wire.writeBits(10000002,25);
    BitReader reader(wire.bytes()); uint16_t id; RpcArgs args;
    CHECK(decodeMessage(reader, RpcRegistry::instance(), id, args));
    if (args.size() == 1) {
        CHECK_EQ(args[0].asVec3().x, .0078125f);
        CHECK_EQ(args[0].asVec3().y, 0.f);
        CHECK_EQ(args[0].asVec3().z, .015625f);
    } else CHECK(false);
}

TEST_CASE(vector_level_limit_remains_quantized_immediately_below_boundary) {
    const auto* def = loadVectorMessage("<param type='vector3' min='0' max='1999999872' step='1'/>");
    CHECK(def); if (!def) return;
    CHECK_EQ(def->params[0].bits, 31);
    BitWriter writer; encodeMessage(writer, *def, {RpcValue(core::math::Vector3(0,1,2))});
    BitReader reader(writer.bytes()); reader.readBits(16);
    CHECK_EQ(reader.readBits(31), uint32_t(0));
    CHECK_EQ(reader.readBits(31), uint32_t(1));
    CHECK_EQ(reader.readBits(31), uint32_t(2));
    CHECK(!reader.overflow());
}

TEST_CASE(vector_raw_truncation_is_a_decode_error) {
    const auto* def = loadVectorMessage("<param type='vector3' exact='true'/>");
    CHECK(def); if (!def) return;
    std::vector<uint8_t> shortWire(13,0); // u16 id +11 bytes, one byte short of raw Vector3
    BitReader reader(shortWire); uint16_t id; RpcArgs args;
    CHECK(!decodeMessage(reader, RpcRegistry::instance(), id, args));
    CHECK(reader.overflow());
}

#ifdef PETROL_ENABLE_DIESEL
template <class T> static std::shared_ptr<core::package::ScriptDataValue> vectorSD(T value) {
    auto result = std::make_shared<core::package::ScriptDataValue>(); result->v = std::move(value); return result;
}

TEST_CASE(vector_scriptdata_and_xml_construct_the_same_per_param_formats) {
    using namespace core::package;
    for (bool exact : {false, true}) {
        const auto* xmlDef = loadVectorMessage(std::string("<param type='vector3' min='0' max='7' step='1' exact='") + (exact ? "true" : "false") + "'/>");
        CHECK(xmlDef); if (!xmlDef) return;
        BitWriter xml; encodeMessage(xml, *xmlDef, {RpcValue(core::math::Vector3(2,3,4))});
        SDTable param; param.meta = "param";
        param.entries = {{"type",vectorSD(std::string("vector3"))}, {"min",vectorSD(0.f)},
            {"max",vectorSD(7.f)}, {"step",vectorSD(1.f)}, {"exact",vectorSD(exact)}};
        SDTable message; message.meta = "message";
        message.entries = {{"name",vectorSD(std::string("vector_probe"))}, {"1",vectorSD(param)}};
        SDTable root; root.meta = "network"; root.entries = {{"1",vectorSD(message)}};
        ScriptDataValue value; value.v = root;
        const auto bytes = serializeScriptData(value);
        auto& registry = RpcRegistry::instance();
        CHECK_EQ(registry.loadFromSettings(bytes, diesel::decodeRpcSettingsScriptData), size_t(1));
        const auto* def = registry.byId(0); CHECK(def); if (!def) return;
        CHECK_EQ(def->params[0].bits, exact ? 0 : 3);
        BitWriter binary; encodeMessage(binary, *def, {RpcValue(core::math::Vector3(2,3,4))});
        CHECK(binary.bytes() == xml.bytes());
    }
}

#endif
