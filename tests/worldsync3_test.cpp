// Diesel 3.0 (x64) world-sync wire formats: UnitData blob (string table + Lua table + per-unit
// spawn transform), 13/26/31-bit unit refs with per-sender tag2, round-robin network ids and the
// transactional apply.
#include "test_main.hpp"
#include "diesel/network/UnitDataBlob.hpp"
#include "diesel/network/RpcCodec.hpp"
#include "diesel/network/RpcRegistry.hpp"
#include "diesel/network/UnitNetworkManager.h"
#include "diesel/network/SnapshotApply.hpp"
#include <cstring>
#include <vector>

using namespace network::rpc;
using namespace network::rpc::worldsync;

namespace {
    using Bytes = std::vector<uint8_t>;

    Bytes luaBytes(const LuaValue& v, LuaStringTable& st) {
        BitWriter w;
        writeLuaValue(w, v, st);
        return w.bytes();
    }

    void put32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
    void put64(Bytes& b, uint64_t v) { put32(b, uint32_t(v)); put32(b, uint32_t(v >> 32)); }
    void putF(Bytes& b, float f) { uint32_t u; std::memcpy(&u, &f, 4); put32(b, u); }

    UnitSnapshot unit3(uint64_t name, int32_t net, int32_t slot) {
        UnitSnapshot u;
        u.name_id = name; u.unit_id = name ^ 0xABCD; u.spawn_index = net; u.ext_id = slot;
        return u;
    }

    // restores the process-wide singletons to the 2.x defaults
    struct Restore2x {
        ~Restore2x() {
            RpcRegistry::instance().setWireProfile(false);
            RpcRegistry::instance().clear();
            auto& m = core::manager::UnitNetworkManager::instance();
            m.configure(false);
            m.clear();
        }
    };
}

// ---------------------------------------------------------------- Lua value stream

TEST_CASE(w3_lua_value_pinned_bytes_scalars_and_table) {
    LuaStringTable st;
    CHECK_EQ(luaBytes(LuaValue::number(0), st), (Bytes{3}));
    CHECK_EQ(luaBytes(LuaValue::number(100), st), (Bytes{4, 100}));
    CHECK_EQ(luaBytes(LuaValue::number(200), st), (Bytes{5, 200, 0}));   // > 127 needs i16 (type 4 is signed)
    CHECK_EQ(luaBytes(LuaValue::number(-2), st), (Bytes{4, 0xFE}));
    CHECK_EQ(luaBytes(LuaValue::number(1.5), st), (Bytes{2, 0x00, 0x00, 0xC0, 0x3F}));
    CHECK_EQ(luaBytes(LuaValue::boolean(true), st), (Bytes{6, 1}));
    CHECK_EQ(luaBytes(LuaValue::nil(), st), (Bytes{0}));
    LuaValue t = LuaValue::table();
    t.set(LuaValue::string("a"), LuaValue::number(1));
    // [7][i32 count=1][1][u16 string index 0][4][1]
    CHECK_EQ(luaBytes(t, st), (Bytes{7, 1, 0, 0, 0, 1, 0, 0, 4, 1}));
    CHECK_EQ(st.strings.size(), size_t(1));
}

TEST_CASE(w3_lua_value_roundtrip_nested_with_shared_strings) {
    LuaValue inner = LuaValue::table();
    inner.set(LuaValue::number(1), LuaValue::string("shared"));
    inner.set(LuaValue::number(2), LuaValue::boolean(false));
    LuaValue root = LuaValue::table();
    root.set(LuaValue::string("shared"), inner);
    root.set(LuaValue::string("pi"), LuaValue::number(3.5));
    root.set(LuaValue::string("neg"), LuaValue::number(-70000));
    LuaStringTable st;
    BitWriter w; writeLuaValue(w, root, st);
    CHECK_EQ(st.strings.size(), size_t(3));   // "shared" interned once
    BitReader r(w.bytes()); LuaValue back;
    CHECK(readLuaValue(r, st.strings, back));
    CHECK(back == root);
    CHECK(r.atEnd());
}

TEST_CASE(w3_lua_value_rejects_unknown_userdata_and_bad_index_and_deep_nesting) {
    const std::vector<std::string> strtab{"x"};
    { Bytes b{9, 1, 0, 0, 0}; BitReader r(b); LuaValue v; CHECK(!readLuaValue(r, strtab, v)); }    // factory object, unknown type id
    { Bytes b{10, 1, 0, 0, 0}; BitReader r(b); LuaValue v; CHECK(readLuaValue(r, strtab, v)); CHECK(v.kind == LuaValue::Kind::Nil); }   // unregistered handler class -> nil
    { Bytes b{1, 5, 0}; BitReader r(b); LuaValue v; CHECK(!readLuaValue(r, strtab, v)); }          // index out of range
    { Bytes b{8}; BitReader r(b); LuaValue v; CHECK(readLuaValue(r, strtab, v)); CHECK(v.kind == LuaValue::Kind::Nil); }  // unknown type = nil
    Bytes deep;
    for (int i = 0; i < 100; ++i) { deep.push_back(7); put32(deep, 1); deep.push_back(0); }
    BitReader r(deep); LuaValue v; CHECK(!readLuaValue(r, strtab, v));
}

// ---------------------------------------------------------------- 3.0 blob

TEST_CASE(w3_blob_pinned_bytes_minimal_unit) {
    UnitSnapshot u;
    u.name_id = 0x1122334455667788ull; u.unit_id = 0x99AABBCCDDEEFF00ull;
    u.flag0 = true; u.spawn_index = 5; u.ext_id = 1;
    u.spawn_pos = core::math::Vector3(1.f, 2.f, 3.f);
    u.spawn_rot = core::math::Quaternion(0.f, 0.f, 0.f, 1.f);
    const auto bytes = serializeBlob({u}, DIESEL_3X, LuaValue::table());

    Bytes e;
    put32(e, 64);            // string table offset = 4 + 4 + 51 (unit) + 5 (empty table)
    put32(e, 1);             // unit count
    put64(e, u.name_id); put64(e, u.unit_id);
    putF(e, 1.f); putF(e, 2.f); putF(e, 3.f);                 // desc+24 spawn position
    putF(e, 0.f); putF(e, 0.f); putF(e, 0.f); putF(e, 1.f);   // desc+36 spawn rotation
    // bits LSB first: flag0=1, flag1=0, netid raw 6 (13 b), slot raw 2 (26 b), 7+7+1 zero bits
    for (uint8_t b : Bytes{0x19, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00}) e.push_back(b);
    for (uint8_t b : Bytes{7, 0, 0, 0, 0}) e.push_back(b);    // empty Lua table
    put32(e, 0);                                              // empty string table
    CHECK_EQ(bytes, e);
}

TEST_CASE(w3_blob_roundtrip_string_table_lua_table_and_opaque_transform) {
    UnitSnapshot a = unit3(0x1111, 8190, 33554432);           // range extremes: 13 b / 26 b
    a.spawn_pos = core::math::Vector3(-1234.5f, 0.25f, 99999.f);
    a.spawn_rot = core::math::Quaternion(0.1f, 0.2f, 0.3f, 0.927f);
    a.state_mask = {true, false, true};
    UnitSnapshotElement el; el.flagA = true; el.mode = 1; el.position = {100.f, -50.f, 7.f};
    el.rotation = core::math::Quaternion(0.f, 0.f, 0.f, 1.f);
    a.elements.push_back(el);
    LuaValue tail = LuaValue::table();
    tail.set(LuaValue::string("enabled"), LuaValue::boolean(true));
    a.tail_value = tail;
    UnitSnapshot b = unit3(0x2222, -1, -1);
    LuaValue data = LuaValue::table();
    data.set(LuaValue::string("enabled"), LuaValue::number(12));         // shares the string
    data.set(LuaValue::string("mission"), LuaValue::string("enabled"));
    const auto bytes = serializeBlob({a, b}, DIESEL_3X, data);
    const auto got = deserializeBlob(bytes, DIESEL_3X);
    CHECK(got.has_value());
    if (!got) return;
    CHECK_EQ(got->units.size(), size_t(2));
    CHECK_EQ(got->units[0].spawn_index, 8190);
    CHECK_EQ(got->units[0].ext_id, 33554432);
    CHECK_EQ(got->units[0].name_id, uint64_t(0x1111));
    CHECK(got->units[0].spawn_pos.x == -1234.5f && got->units[0].spawn_pos.z == 99999.f);
    CHECK(got->units[0].spawn_rot.w == 0.927f);
    CHECK_EQ(got->units[0].state_mask.size(), size_t(3));
    CHECK_EQ(got->units[0].elements.size(), size_t(1));
    CHECK(got->units[0].tail_value && *got->units[0].tail_value == tail);
    CHECK(!got->units[1].tail_value);
    CHECK_EQ(got->units[1].spawn_index, -1);
    CHECK(got->lua_table && *got->lua_table == data);
    // "enabled" appears in the string table exactly once
    size_t hits = 0;
    const std::string needle("enabled");
    for (size_t i = 0; i + needle.size() <= bytes.size(); ++i)
        if (std::memcmp(bytes.data() + i, needle.data(), needle.size()) == 0) ++hits;
    CHECK_EQ(hits, size_t(1));
}

TEST_CASE(w3_blob_without_save_table_writes_nil_like_native) {
    const auto bytes = serializeBlob({}, DIESEL_3X);
    // [offset=4+4+1][count 0][nil][empty string table]
    CHECK_EQ(bytes, (Bytes{9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
    const auto got = deserializeBlob(bytes, DIESEL_3X);
    CHECK(got && got->lua_table && got->lua_table->kind == LuaValue::Kind::Nil);
}

TEST_CASE(w3_blob_opaque_spawn_bytes_survive_unchanged) {
    // desc+24 (12 B) and desc+36 (16 B) round-trip bit-exactly, including non-finite patterns.
    UnitSnapshot u = unit3(1, 3, 4);
    const uint32_t patterns[7] = {0x7FC12345u, 0xFF800000u, 0x80000000u, 0x00000001u, 0x7F7FFFFFu, 0xDEADBEEFu, 0x3F800000u};
    float f[7]; std::memcpy(f, patterns, sizeof f);
    u.spawn_pos = core::math::Vector3(f[0], f[1], f[2]);
    u.spawn_rot = core::math::Quaternion(f[3], f[4], f[5], f[6]);
    const auto got = deserializeBlob(serializeBlob({u}, DIESEL_3X), DIESEL_3X);
    CHECK(got && got->units.size() == 1);
    if (!got || got->units.size() != 1) return;
    float back[7] = {got->units[0].spawn_pos.x, got->units[0].spawn_pos.y, got->units[0].spawn_pos.z,
                     got->units[0].spawn_rot.x, got->units[0].spawn_rot.y, got->units[0].spawn_rot.z,
                     got->units[0].spawn_rot.w};
    CHECK(std::memcmp(back, patterns, sizeof back) == 0);
}

TEST_CASE(w3_blob_rejects_bad_offsets_and_truncation) {
    const auto good = serializeBlob({unit3(1, 1, 1)}, DIESEL_3X);
    CHECK(deserializeBlob(good, DIESEL_3X).has_value());
    auto bad = good; bad[0] = 0xFF; bad[1] = 0xFF;                      // offset beyond the buffer
    CHECK(!deserializeBlob(bad, DIESEL_3X).has_value());
    auto cut = good; cut.resize(cut.size() - 6);                        // truncated string table / table
    CHECK(!deserializeBlob(cut, DIESEL_3X).has_value());
    CHECK(!deserializeBlob(Bytes{1, 2}, DIESEL_3X).has_value());
}

TEST_CASE(w3_profile_values_and_2x_blob_unchanged) {
    CHECK_EQ(bits_needed(DIESEL_3X.spawnIndexMax - DIESEL_3X.spawnIndexMin), 13);
    CHECK_EQ(bits_needed(DIESEL_3X.extIdMax - DIESEL_3X.extIdMin), 26);
    CHECK(DIESEL_3X.v3Layout && !DIESEL_2X.v3Layout);
    CHECK_EQ(DIESEL_3X.maxAllocatedNetworkId, 8189);
    CHECK_EQ(DIESEL_2X.maxAllocatedNetworkId, 4094);
    CHECK_EQ(bits_needed(DIESEL_2X.spawnIndexMax - DIESEL_2X.spawnIndexMin), 12);
    CHECK_EQ(serializeBlob({}), (Bytes{9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));   // 2.x: [strOff][count][nil][n=0]
}

// ---------------------------------------------------------------- 3.0 unit references

static RpcMessageDef unitMsg(RpcRegistry& reg) {
    reg.clear();
    RpcMessageDef def{}; def.name = "unit_ref_msg";
    ParamSpec p; p.type = ParamType::Unit; def.params.push_back(p);
    reg.add(def); def.id = 0;
    return def;
}

TEST_CASE(w3_unit_ref_widths_13_26_31_pinned_bits) {
    Restore2x restore;
    auto& reg = RpcRegistry::instance();
    reg.setWireProfile(true);
    const auto def = unitMsg(reg);
    {   // tag0, id 8190 -> raw 8191 in 13 bits
        BitWriter w; encodeMessage(w, def, {RpcValue(UnitRef{8190, 0})});
        BitReader r(w.bytes());
        CHECK_EQ(r.readBits(16), 0u);
        CHECK_EQ(r.readBits(2), 0u);
        CHECK_EQ(r.readBits(13), 8191u);
    }
    {   // tag1, slot 33554432 -> raw 33554433 in 26 bits
        BitWriter w; encodeMessage(w, def, {RpcValue(UnitRef{33554432, 1})});
        BitReader r(w.bytes());
        CHECK_EQ(r.readBits(16), 0u);
        CHECK_EQ(r.readBits(2), 1u);
        CHECK_EQ(r.readBits(26), 33554433u);
    }
    {   // tag2, per-sender id 1999999999 in 31 bits
        BitWriter w; encodeMessage(w, def, {RpcValue(UnitRef{1999999999, 2})});
        BitReader r(w.bytes());
        CHECK_EQ(r.readBits(16), 0u);
        CHECK_EQ(r.readBits(2), 2u);
        CHECK_EQ(r.readBits(31), 1999999999u);
    }
    for (const UnitRef in : {UnitRef{8190, 0}, UnitRef{33554432, 1}, UnitRef{1999999999, 2}, UnitRef{4095, 0}}) {
        BitWriter w; encodeMessage(w, def, {RpcValue(in)});
        BitReader r(w.bytes()); uint16_t id; RpcArgs args;
        CHECK(decodeMessage(r, reg, id, args));
        CHECK_EQ(args.size(), size_t(1));
        if (args.size() == 1) {
            CHECK_EQ(args[0].asUnitRef().id, in.id);
            CHECK_EQ(args[0].asUnitRef().tag, in.tag);
        }
    }
}

TEST_CASE(w3_unit_ref_2x_profile_keeps_12_and_21_bits) {
    Restore2x restore;
    auto& reg = RpcRegistry::instance();
    reg.setWireProfile(true);
    reg.setWireProfile(false);
    const auto def = unitMsg(reg);
    BitWriter a; encodeMessage(a, def, {RpcValue(UnitRef{4094, 0})});
    BitReader ra(a.bytes()); ra.readBits(16);
    CHECK_EQ(ra.readBits(2), 0u); CHECK_EQ(ra.readBits(12), 4095u);
    BitWriter b; encodeMessage(b, def, {RpcValue(UnitRef{1048576, 1})});
    BitReader rb(b.bytes()); rb.readBits(16);
    CHECK_EQ(rb.readBits(2), 1u); CHECK_EQ(rb.readBits(21), 1048577u);
    CHECK_EQ(reg.sync.world_obj_bits, 31);
}

TEST_CASE(w3_loadFromSettings_keeps_selected_wire_profile) {
    Restore2x restore;
    auto& reg = RpcRegistry::instance();
    reg.setWireProfile(true);
    reg.loadFromSettings({});            // invalid/empty settings reset the catalog, not the dialect
    CHECK_EQ(reg.sync.unit_id_bits, 13);
    CHECK_EQ(reg.sync.idstr64_bits, 26);
}

TEST_CASE(w3_tag2_resolves_per_sender) {
    Restore2x restore;
    auto& m = core::manager::UnitNetworkManager::instance(); m.clear();
    int x, y;
    auto* a = reinterpret_cast<GameObject*>(&x);
    auto* b = reinterpret_cast<GameObject*>(&y);
    m.registerPeerRef(100, 5, a);
    m.registerPeerRef(200, 5, b);
    CHECK_EQ(m.byPeerRef(100, 5), a);
    CHECK_EQ(m.byPeerRef(200, 5), b);       // same id, other sender -> other unit
    CHECK_EQ(m.byPeerRef(300, 5), nullptr); // unknown sender
    CHECK_EQ(m.byPeerRef(100, 6), nullptr);
    m.unregister(a);
    CHECK_EQ(m.byPeerRef(100, 5), nullptr);
    CHECK_EQ(m.byPeerRef(200, 5), b);
    m.clear();
    CHECK_EQ(m.byPeerRef(200, 5), nullptr);
}

// ---------------------------------------------------------------- network id allocator

TEST_CASE(w3_network_ids_round_robin_no_immediate_reuse) {
    Restore2x restore;
    auto& m = core::manager::UnitNetworkManager::instance(); m.clear(); m.configure(true);
    std::vector<int> objs(8200);
    auto U = [&](size_t i) { return reinterpret_cast<GameObject*>(&objs[i]); };
    CHECK_EQ(m.hostRegister(U(0)), uint16_t(1));
    CHECK_EQ(m.hostRegister(U(1)), uint16_t(2));
    CHECK_EQ(m.hostRegister(U(2)), uint16_t(3));
    m.unregister(U(1));                              // frees id 2
    CHECK_EQ(m.hostRegister(U(3)), uint16_t(4));     // 2.x LIFO would give 2 back right away
    CHECK_EQ(m.maxWireId(), uint16_t(8190));
}

TEST_CASE(w3_network_ids_wrap_at_0x1ffe_and_cap_8189) {
    Restore2x restore;
    auto& m = core::manager::UnitNetworkManager::instance(); m.clear(); m.configure(true);
    std::vector<int> objs(8300);
    auto U = [&](size_t i) { return reinterpret_cast<GameObject*>(&objs[i]); };
    for (uint16_t id = 1; id <= 8189; ++id) CHECK_EQ(m.hostRegister(U(id)), id);
    CHECK_EQ(m.hostRegister(U(8190)), uint16_t(0));                 // (8189+1) % 0x1FFE wraps to 0
    CHECK_EQ(m.hostRegister(U(8191)), m.kInvalidUnitId);            // exhausted; 8190 is never allocated
    m.unregister(U(7));
    CHECK_EQ(m.hostRegister(U(8192)), uint16_t(7));                 // wrapped scan finds the freed id
    // clients may still register wire ids up to the 13-bit range maximum 8190
    m.clientRegister(U(8193), 8190);
    CHECK_EQ(m.byWireId(8190), U(8193));
    m.clientRegister(U(8194), 8191);
    CHECK_EQ(m.wireIdOf(U(8194)), m.kInvalidUnitId);
}

TEST_CASE(w3_network_ids_2x_unchanged_cap_4094_and_immediate_reuse) {
    Restore2x restore;
    auto& m = core::manager::UnitNetworkManager::instance(); m.clear(); m.configure(false);
    int a, b, c, d;
    auto* A = reinterpret_cast<GameObject*>(&a); auto* B = reinterpret_cast<GameObject*>(&b);
    auto* C = reinterpret_cast<GameObject*>(&c); auto* D = reinterpret_cast<GameObject*>(&d);
    CHECK_EQ(m.hostRegister(A), uint16_t(1));
    CHECK_EQ(m.hostRegister(B), uint16_t(2));
    m.unregister(B);
    CHECK_EQ(m.hostRegister(C), uint16_t(2));       // LIFO reuse under 2.x
    m.clientRegister(D, 4095);
    CHECK_EQ(m.wireIdOf(D), m.kInvalidUnitId);      // 2.x cap
    CHECK_EQ(m.maxWireId(), uint16_t(4094));
}

// ---------------------------------------------------------------- transactional apply

TEST_CASE(w3_apply_purges_first_spawns_then_postinits_inside_counter) {
    Restore2x restore;
    auto& m = core::manager::UnitNetworkManager::instance(); m.clear(); m.configure(true);
    std::vector<std::string> log;
    std::vector<int> objs(4);
    std::vector<bool> counterSeen;
    std::vector<core::math::Vector3> spawnedAt;
    core::SnapshotApplyHooks hooks;
    hooks.purge = [&] { log.push_back("purge"); counterSeen.push_back(m.applyInProgress()); };
    int next = 0;
    hooks.spawn = [&](const UnitSnapshot& s) {
        log.push_back("spawn" + std::to_string(s.name_id));
        counterSeen.push_back(m.applyInProgress());
        spawnedAt.push_back(s.spawn_pos);
        return reinterpret_cast<GameObject*>(&objs[next++]);
    };
    hooks.postInit = [&](GameObject&, const UnitSnapshot& s) {
        log.push_back("init" + std::to_string(s.name_id));
        counterSeen.push_back(m.applyInProgress());
    };
    UnitSnapshot a = unit3(1, 10, 100); a.spawn_pos = core::math::Vector3(5.f, 6.f, 7.f);
    UnitSnapshot b = unit3(2, 11, 101); b.spawn_pos = core::math::Vector3(-1.f, 0.f, 3.f);
    CHECK_EQ(m.applyDepth(), 0);
    CHECK(core::applySnapshotTransaction({a, b}, hooks));
    CHECK_EQ(m.applyDepth(), 0);
    CHECK(!m.applyInProgress());
    CHECK_EQ(log, (std::vector<std::string>{"purge", "spawn1", "spawn2", "init1", "init2"}));
    for (bool seen : counterSeen) CHECK(seen);
    CHECK_EQ(counterSeen.size(), size_t(5));
    CHECK(spawnedAt[0].x == 5.f && spawnedAt[1].z == 3.f);
    // ids and slots were registered for the spawned units
    CHECK_EQ(m.byWireId(10), reinterpret_cast<GameObject*>(&objs[0]));
    CHECK_EQ(m.bySlotId(101), reinterpret_cast<GameObject*>(&objs[1]));
}

TEST_CASE(w3_apply_counter_restored_when_a_hook_throws_and_bad_records_reported) {
    Restore2x restore;
    auto& m = core::manager::UnitNetworkManager::instance(); m.clear(); m.configure(true);
    core::SnapshotApplyHooks hooks;
    hooks.spawn = [](const UnitSnapshot&) -> GameObject* { throw std::runtime_error("boom"); };
    bool threw = false;
    try { core::applySnapshotTransaction({unit3(1, 1, 1)}, hooks); } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);
    CHECK_EQ(m.applyDepth(), 0);
    // out-of-range id and failed spawn -> incomplete, remaining records still applied
    int o; int spawned = 0;
    hooks.spawn = [&](const UnitSnapshot&) -> GameObject* { ++spawned; return reinterpret_cast<GameObject*>(&o); };
    CHECK(!core::applySnapshotTransaction({unit3(1, 9000, 1), unit3(2, 3, 2)}, hooks));
    CHECK_EQ(spawned, 1);
}

TEST_CASE(w3_spawn_transform_3x_uses_desc_fields_2x_falls_back_to_first_dynamic_body) {
    UnitSnapshot u = unit3(1, 1, 1);
    u.spawn_pos = core::math::Vector3(10.f, 20.f, 30.f);
    u.spawn_rot = core::math::Quaternion(0.f, 0.f, 1.f, 0.f);
    UnitSnapshotElement keyframed; keyframed.flagA = true; keyframed.mode = 0;
    UnitSnapshotElement dyn; dyn.flagA = true; dyn.mode = 1;
    dyn.position = core::math::Vector3(100.f, 200.f, 300.f);
    dyn.rotation = core::math::Quaternion(0.f, 1.f, 0.f, 0.f);
    u.elements = {keyframed, dyn};
    auto t3 = core::snapshotSpawnTransform(u, DIESEL_3X);
    CHECK(t3.first.x == 10.f && t3.first.z == 30.f && t3.second.z == 1.f);
    auto t2 = core::snapshotSpawnTransform(u, DIESEL_2X);
    CHECK(t2.first.x == 100.f && t2.first.y == 200.f && t2.second.y == 1.f);
    UnitSnapshot none = unit3(2, 1, 1);
    auto t2b = core::snapshotSpawnTransform(none, DIESEL_2X);
    CHECK(t2b.first.x == 0.f && t2b.second.w == 1.f);
}

TEST_CASE(w3_purge_selects_networked_unit_types_only) {
    // x64 predicate: unit_data network_sync != 0 (none) is collected for deletion.
    CHECK(core::unitSyncIsNetworked("sync"));
    CHECK(core::unitSyncIsNetworked("spawn"));
    CHECK(!core::unitSyncIsNetworked("none"));
    CHECK(!core::unitSyncIsNetworked(""));
}
