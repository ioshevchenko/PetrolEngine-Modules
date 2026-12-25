// Lua value stream corrections (type 4 signed, float-first number rule, userdata 9/10), 2.x blob
// string table + Lua table, and the client-spawn / AssignClientUnit / tag2 unit-ref handshake.
#include "test_main.hpp"
#include "diesel/network/UnitDataBlob.hpp"
#include "diesel/network/NetworkSpawn.hpp"
#include "diesel/network/UnitNetworkManager.h"
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

using namespace network::rpc;
using namespace network::rpc::worldsync;
using core::manager::UnitNetworkManager;

namespace {
    using Bytes = std::vector<uint8_t>;
    GameObject* UP(uintptr_t p) { return reinterpret_cast<GameObject*>(p); }

    Bytes enc(const LuaValue& v) {
        LuaStringTable st;
        BitWriter w;
        writeLuaValue(w, v, st);
        return w.bytes();
    }
    bool dec(const Bytes& b, LuaValue& out, size_t* consumed = nullptr) {
        BitReader r(b);
        const bool ok = readLuaValue(r, {}, out);
        if (consumed) *consumed = r.bytePos();
        return ok;
    }
    Bytes withClass(uint8_t type, uint32_t cls, Bytes tail) {
        Bytes b{type};
        for (int i = 0; i < 4; ++i) b.push_back(uint8_t(cls >> (8 * i)));
        b.insert(b.end(), tail.begin(), tail.end());
        return b;
    }
    Bytes f32s(std::initializer_list<float> fs) {
        Bytes b;
        for (float f : fs) { uint8_t t[4]; std::memcpy(t, &f, 4); b.insert(b.end(), t, t + 4); }
        return b;
    }
    Bytes le(uint64_t v, int n) { Bytes b; for (int i = 0; i < n; ++i) b.push_back(uint8_t(v >> (8 * i))); return b; }

    struct FreshMgr {
        UnitNetworkManager& m = UnitNetworkManager::instance();
        FreshMgr() { m.configure(false); m.clear(); }
        ~FreshMgr() { m.configure(false); m.clear(); }
    };
}

// ------------------------------------------------------------------ number / i8 rules

TEST_CASE(ud_type4_is_signed_i8_both_ways) {
    LuaValue v;
    CHECK(dec(Bytes{4, 0xFF}, v)); CHECK(v.kind == LuaValue::Kind::Number); CHECK_EQ(v.n, -1.0);
    CHECK(dec(Bytes{4, 0x80}, v)); CHECK_EQ(v.n, -128.0);
    CHECK(dec(Bytes{4, 0x7F}, v)); CHECK_EQ(v.n, 127.0);
    CHECK_EQ(enc(LuaValue::number(-1)), (Bytes{4, 0xFF}));
    CHECK_EQ(enc(LuaValue::number(-128)), (Bytes{4, 0x80}));
    CHECK_EQ(enc(LuaValue::number(127)), (Bytes{4, 0x7F}));
    for (int i = -128; i <= 127; ++i) {
        LuaValue back;
        CHECK(dec(enc(LuaValue::number(i)), back));
        CHECK_EQ(back.n, double(i));
    }
}

TEST_CASE(ud_number_type_thresholds_follow_native_float_first_rule) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    CHECK_EQ(enc(LuaValue::number(0.0)), (Bytes{3}));
    CHECK_EQ(enc(LuaValue::number(-0.0)), (Bytes{3}));            // f == 0 incl. -0
    CHECK_EQ(enc(LuaValue::number(nan)), (Bytes{3}));             // ucomiss NaN sets ZF
    CHECK_EQ(enc(LuaValue::number(127)), (Bytes{4, 127}));
    CHECK_EQ(enc(LuaValue::number(128)), (Bytes{5, 128, 0}));
    CHECK_EQ(enc(LuaValue::number(-128)), (Bytes{4, 0x80}));
    CHECK_EQ(enc(LuaValue::number(-129)), (Bytes{5, 0x7F, 0xFF}));
    CHECK_EQ(enc(LuaValue::number(32767)), (Bytes{5, 0xFF, 0x7F}));
    CHECK_EQ(enc(LuaValue::number(-32768)), (Bytes{5, 0x00, 0x80}));
    CHECK_EQ(enc(LuaValue::number(32768)), (Bytes{2, 0x00, 0x00, 0x00, 0x47}));
    CHECK_EQ(enc(LuaValue::number(-32769))[0], uint8_t(2));
    CHECK_EQ(enc(LuaValue::number(1.5)), (Bytes{2, 0x00, 0x00, 0xC0, 0x3F}));
    CHECK_EQ(enc(LuaValue::number(inf))[0], uint8_t(2));          // fmodf(inf,1) is NaN, not 0
    CHECK_EQ(enc(LuaValue::number(127.00000001)), (Bytes{4, 127}));   // converted to float32 first
    CHECK_EQ(enc(LuaValue::number(1e-44))[0], uint8_t(2));      // tiny non-zero stays non-zero
}

// ------------------------------------------------------------------ userdata (type 9)

TEST_CASE(ud_value_userdata_pinned_bytes_and_roundtrip_for_all_six_types) {
    struct C { uint32_t id; Bytes payload; };
    const C cases[] = {
        {kUdVector3, f32s({1.f, 2.f, 3.f})},
        {kUdRotation, f32s({0.f, 0.f, 0.f, 1.f})},
        {kUdPolar, f32s({5.f, 10.f, 20.f})},
        {kUdColor, f32s({1.f, .5f, .25f, 1.f})},
        {kUdIdstring, le(0x1122334455667788ull, 8)},
        {kUdSlotMask, le(0xDEADBEEFull, 4)},
    };
    const uint32_t ids[] = {0x02B4DAB5, 0x80A63668, 0xE266CFD6, 0x9CF6D6B8, 0xAE055CEA, 0x362752E8};
    for (size_t i = 0; i < 6; ++i) {
        Bytes payload = cases[i].payload;
        payload.resize(size_t(userdataPayloadSize(cases[i].id)));
        CHECK_EQ(cases[i].id, ids[i]);
        const Bytes expect = withClass(9, cases[i].id, payload);
        const LuaValue v = LuaValue::userdata(cases[i].id, payload);
        CHECK_EQ(enc(v), expect);
        LuaValue back; size_t used = 0;
        CHECK(dec(expect, back, &used));
        CHECK(back == v);
        CHECK_EQ(used, expect.size());
    }
    CHECK_EQ(userdataPayloadSize(kUdVector3), 12); CHECK_EQ(userdataPayloadSize(kUdRotation), 16);
    CHECK_EQ(userdataPayloadSize(kUdPolar), 12);   CHECK_EQ(userdataPayloadSize(kUdColor), 16);
    CHECK_EQ(userdataPayloadSize(kUdIdstring), 8); CHECK_EQ(userdataPayloadSize(kUdSlotMask), 8);
    // Vector3 exact bytes: 9, B5 DA B4 02, 1.0f 2.0f 3.0f
    CHECK_EQ(enc(LuaValue::userdata(kUdVector3, f32s({1.f, 2.f, 3.f}))),
             (Bytes{9, 0xB5, 0xDA, 0xB4, 0x02, 0, 0, 0x80, 0x3F, 0, 0, 0, 0x40, 0, 0, 0x40, 0x40}));
}

TEST_CASE(ud_unknown_type_id_and_truncated_payload_fail_visibly) {
    LuaValue v;
    CHECK(!dec(withClass(9, 0xDEADBEEF, Bytes(12, 0)), v));
    CHECK(!dec(withClass(9, kUdVector3, Bytes(11, 0)), v));
    CHECK(!dec(withClass(9, kUdIdstring, Bytes(4, 0)), v));
}

TEST_CASE(ud_userdata_inside_table_roundtrips_with_neighbours) {
    LuaValue t = LuaValue::table();
    t.set(LuaValue::number(1), LuaValue::userdata(kUdVector3, f32s({1.f, -2.f, 3.5f})));
    t.set(LuaValue::number(2), LuaValue::boolean(true));
    t.set(LuaValue::number(3), LuaValue::userdata(kUdIdstring, le(42, 8)));
    LuaValue back; CHECK(dec(enc(t), back)); CHECK(back == t);
}

// ------------------------------------------------------------------ GameObject handle (type 10)

TEST_CASE(ud_unit_handle_subtags_pinned_bytes_and_roundtrip) {
    Bytes k0{0};
    for (uint8_t b : le(0x0102030405060708ull, 8)) k0.push_back(b);
    const Bytes sub0 = withClass(10, kHandleClassUnit, k0);
    CHECK_EQ(enc(LuaValue::unitByKey(0x0102030405060708ull)), sub0);
    CHECK_EQ(sub0[1], uint8_t(0x6F)); CHECK_EQ(sub0[4], uint8_t(0x1B));   // class id 0x1B630B6F LE
    const Bytes sub1 = withClass(10, kHandleClassUnit, Bytes{1, 0x78, 0x56, 0x34, 0x12});
    CHECK_EQ(enc(LuaValue::unitByWorldId(0x12345678)), sub1);
    Bytes t2{2};
    for (uint8_t b : le(7, 4)) t2.push_back(b);                          // ignored u32
    for (uint8_t b : le(0xAABBCCDDEEFF0011ull, 8)) t2.push_back(b);      // unit name idstring
    for (uint8_t b : f32s({1.f, 2.f, 3.f})) t2.push_back(b);             // Vector3 position
    const Bytes sub2 = withClass(10, kHandleClassUnit, t2);
    CHECK_EQ(enc(LuaValue::unitByName(0xAABBCCDDEEFF0011ull, 1.f, 2.f, 3.f, 7)), sub2);
    for (const auto& b : {sub0, sub1, sub2}) {
        LuaValue v; size_t used = 0;
        CHECK(dec(b, v, &used));
        CHECK(v.kind == LuaValue::Kind::Unit);
        CHECK_EQ(used, b.size());
        CHECK_EQ(enc(v), b);
    }
    LuaValue v; dec(sub0, v); CHECK_EQ(v.unitSub, uint8_t(0)); CHECK_EQ(v.unitKey, 0x0102030405060708ull);
    dec(sub1, v); CHECK_EQ(v.unitSub, uint8_t(1)); CHECK_EQ(v.unitWorldId, 0x12345678u);
    dec(sub2, v); CHECK_EQ(v.unitSub, uint8_t(2)); CHECK_EQ(v.unitKey, 0xAABBCCDDEEFF0011ull);
    CHECK_EQ(v.unitPos[2], 3.f);
}

TEST_CASE(ud_unknown_type10_class_is_nil_without_consuming_payload) {
    // [10][class 1][6 1]: the handler is unregistered -> nil, the next value starts right after the key.
    const Bytes b = withClass(10, 1, Bytes{6, 1});
    BitReader r(b); LuaValue v;
    CHECK(readLuaValue(r, {}, v));
    CHECK(v.kind == LuaValue::Kind::Nil);
    CHECK_EQ(r.bytePos(), size_t(5));
    LuaValue next; CHECK(readLuaValue(r, {}, next));
    CHECK(next.kind == LuaValue::Kind::Bool && next.b);
}

TEST_CASE(ud_unsupported_pairs_are_dropped_and_table_count_matches) {
    LuaValue t = LuaValue::table();
    t.set(LuaValue::string("fn"), LuaValue::unsupported());       // function value
    t.set(LuaValue::number(1), LuaValue::number(5));
    t.set(LuaValue::unsupported(), LuaValue::number(6));          // unsupported key
    t.set(LuaValue::nil(), LuaValue::number(7));                  // nil key cannot exist in Lua
    t.set(LuaValue::number(2), LuaValue::boolean(false));
    LuaStringTable st; BitWriter w; writeLuaValue(w, t, st);
    const Bytes b = w.bytes();
    CHECK_EQ(b[0], uint8_t(7));
    CHECK_EQ(b[1], uint8_t(2));                                   // count == pairs actually written
    CHECK(st.strings.empty());                                    // dropped pair interned nothing
    LuaValue back; CHECK(dec(b, back));
    CHECK_EQ(back.keys.size(), size_t(2));
    if (back.vals.size() == 2) {
        CHECK(back.vals[0] == LuaValue::number(5));
        CHECK(back.vals[1] == LuaValue::boolean(false));
    }
    CHECK_EQ(enc(LuaValue::unsupported()), (Bytes{0}));
}

// ------------------------------------------------------------------ 2.x blob with string table + Lua table

TEST_CASE(ud_blob_2x_carries_string_table_and_lua_table) {
    CHECK_EQ(serializeBlob({}, DIESEL_2X),
             (Bytes{9, 0, 0, 0,  0, 0, 0, 0,  0,  0, 0, 0, 0}));   // [strOff=9][count 0][nil][n=0]
    UnitSnapshot u;
    u.name_id = 11; u.unit_id = 22; u.spawn_index = 5; u.ext_id = 9;
    u.state_mask = {true, false};
    LuaValue data = LuaValue::table();
    data.set(LuaValue::string("name"), LuaValue::string("value"));
    data.set(LuaValue::string("pos"), LuaValue::userdata(kUdVector3, f32s({1.f, 2.f, 3.f})));
    data.set(LuaValue::number(1), LuaValue::number(-3));
    const auto bytes = serializeBlob({u, u}, DIESEL_2X, data);
    const auto got = deserializeBlob(bytes, DIESEL_2X);
    CHECK(got.has_value());
    if (!got) return;
    CHECK_EQ(got->units.size(), size_t(2));
    CHECK_EQ(got->units[1].name_id, uint64_t(11));
    CHECK_EQ(got->units[1].spawn_index, 5);
    CHECK(got->lua_table && *got->lua_table == data);
    // a corrupted string table offset is rejected
    Bytes bad = bytes; bad[0] = uint8_t(bad[0] + 1);
    CHECK(!deserializeBlob(bad, DIESEL_2X).has_value());
    // a count-only legacy blob is no longer valid
    CHECK(!deserializeBlob(Bytes{0, 0, 0, 0}, DIESEL_2X).has_value());
}

// ------------------------------------------------------------------ client spawn

namespace {
    struct Sent { uint64_t to; Bytes payload; };
    NetSpawnRequest clientReq(const char* sync, uint64_t server = 77) {
        NetSpawnRequest r;
        r.role = NetSpawnRole::Client; r.networkSync = sync; r.nameHash = 0xABCDEF0123456789ull;
        r.pos[0] = 1; r.pos[1] = 2; r.pos[2] = 3; r.rot[3] = 1;
        r.server = server;
        return r;
    }
    NetSpawnHooks hooks(uintptr_t& nextUnit, std::vector<Sent>& sent, std::vector<Bytes>* bcast = nullptr, int* spawns = nullptr) {
        NetSpawnHooks h;
        h.spawnLocal = [&nextUnit, spawns]() -> GameObject* { if (spawns) ++*spawns; return UP(nextUnit++); };
        h.send = [&sent](uint64_t to, Bytes p) { sent.push_back({to, std::move(p)}); };
        h.broadcast = [bcast](Bytes p) { if (bcast) bcast->push_back(std::move(p)); };
        return h;
    }
}

TEST_CASE(ud_client_spawn_sends_0A_with_local_id_and_registers_pending) {
    FreshMgr f; auto& m = f.m;
    uintptr_t next = 0x1000; std::vector<Sent> sent;
    const auto h = hooks(next, sent);
    GameObject* a = networkAwareSpawn(clientReq("client"), m, h);
    GameObject* b = networkAwareSpawn(clientReq("client"), m, h);
    CHECK(a == UP(0x1000)); CHECK(b == UP(0x1001));
    CHECK_EQ(sent.size(), size_t(2));
    if (sent.size() != 2) return;
    CHECK_EQ(sent[0].to, uint64_t(77));
    CHECK_EQ(sent[0].payload.size(), size_t(39));
    CHECK_EQ(sent[0].payload[0], uint8_t(0x0A));                  // ClientSpawnUnit, same body as SpawnUnit
    CHECK_EQ(sent[0].payload[37], uint8_t(0)); CHECK_EQ(sent[0].payload[38], uint8_t(0));   // local id 0 (post-increment)
    CHECK_EQ(sent[1].payload[37], uint8_t(1));                    // next spawn -> local id 1
    uint64_t hash; std::memcpy(&hash, sent[0].payload.data() + 1, 8);
    CHECK_EQ(hash, 0xABCDEF0123456789ull);
    CHECK(m.pendingByLocal(0) == a); CHECK(m.pendingByLocal(1) == b);
    CHECK(m.pendingLocalOf(b).value_or(99) == 1);
    CHECK_EQ(m.wireIdOf(a), UnitNetworkManager::kInvalidUnitId);  // network id stays -1
    CHECK_EQ(m.pendingCount(), size_t(2));
}

TEST_CASE(ud_client_spawn_other_sync_modes_return_nil_or_stay_local) {
    FreshMgr f; auto& m = f.m;
    uintptr_t next = 0x2000; std::vector<Sent> sent; int spawns = 0;
    const auto h = hooks(next, sent, nullptr, &spawns);
    CHECK(networkAwareSpawn(clientReq("spawn"), m, h) == nullptr);    // only "client" allowed on a client
    CHECK(networkAwareSpawn(clientReq("bodies"), m, h) == nullptr);
    CHECK(networkAwareSpawn(clientReq("unit"), m, h) == nullptr);
    CHECK_EQ(spawns, 0); CHECK(sent.empty());
    CHECK(networkAwareSpawn(clientReq("none"), m, h) == UP(0x2000));  // none/husk/save: plain local spawn
    CHECK(networkAwareSpawn(clientReq("husk"), m, h) == UP(0x2001));
    CHECK(networkAwareSpawn(clientReq("save"), m, h) == UP(0x2002));
    NetSpawnRequest none = clientReq("client"); none.role = NetSpawnRole::None;
    CHECK(networkAwareSpawn(none, m, h) == UP(0x2003));
    CHECK(sent.empty()); CHECK_EQ(m.pendingCount(), size_t(0));
}

TEST_CASE(ud_assign_client_unit_from_server_sets_id_and_clears_pending) {
    FreshMgr f; auto& m = f.m;
    uintptr_t next = 0x3000; std::vector<Sent> sent;
    GameObject* u = networkAwareSpawn(clientReq("client"), m, hooks(next, sent));
    const Bytes pkt = RpcConnection::buildAssignClientUnitId(/*local*/ 0, /*net*/ 300);
    CHECK_EQ(pkt, (Bytes{0x0B, 0x00, 0x00, 0x2C, 0x01}));          // [u16 client local id][u16 net id]
    // not from the stored server -> ignored
    CHECK(!handleAssignClientUnit(m, true, 77, 88, pkt.data() + 1, 4));
    CHECK(m.pendingByLocal(0) == u); CHECK_EQ(m.wireIdOf(u), UnitNetworkManager::kInvalidUnitId);
    // not a client -> ignored
    CHECK(!handleAssignClientUnit(m, false, 77, 77, pkt.data() + 1, 4));
    CHECK(m.pendingByLocal(0) == u);
    // no stored server -> ignored
    CHECK(!handleAssignClientUnit(m, true, std::nullopt, 77, pkt.data() + 1, 4));
    // short payload -> ignored
    CHECK(!handleAssignClientUnit(m, true, 77, 77, pkt.data() + 1, 3));
    // from the server
    CHECK(handleAssignClientUnit(m, true, 77, 77, pkt.data() + 1, 4));
    CHECK_EQ(m.wireIdOf(u), uint16_t(300));
    CHECK(m.byWireId(300) == u);
    CHECK(m.isOwned(u));
    CHECK(m.pendingByLocal(0) == nullptr);
    CHECK_EQ(m.pendingCount(), size_t(0));
    CHECK(!handleAssignClientUnit(m, true, 77, 77, pkt.data() + 1, 4));   // already erased
}

// ------------------------------------------------------------------ host side

namespace {
    Bytes clientSpawnPacket(uint16_t local) {
        return RpcConnection::buildSpawnUnit(0x1111222233334444ull, 0x3F800000, 0, 0, 0, 0, 0, 0x3F800000, local,
                                             RpcConnection::SubType::ClientSpawnUnit);
    }
    ClientSpawnHooks hostHooks(uintptr_t& next, std::vector<Sent>& sent) {
        ClientSpawnHooks h;
        h.spawnLocal = [&next](uint64_t, const float*, const float*) -> GameObject* { return UP(next++); };
        h.send = [&sent](uint64_t to, Bytes p) { sent.push_back({to, std::move(p)}); };
        return h;
    }
}

TEST_CASE(ud_host_client_spawn_broadcasts_assigns_registers_peer_ref) {
    FreshMgr f; auto& m = f.m;
    uintptr_t next = 0x4000; std::vector<Sent> sent;
    const Bytes pkt = clientSpawnPacket(5);
    ClientSpawnRequest req;
    req.isServer = true; req.senderIsClient = true; req.sender = 10; req.peers = {10, 20, 30};
    req.data = pkt.data() + 1; req.size = pkt.size() - 1;
    GameObject* u = handleClientSpawnUnit(req, m, hostHooks(next, sent));
    CHECK(u == UP(0x4000));
    if (!u) return;
    const uint16_t id = m.wireIdOf(u);
    CHECK(id != UnitNetworkManager::kInvalidUnitId);
    CHECK(m.byWireId(id) == u);
    CHECK(m.ownerOf(u).value_or(0) == 10);
    CHECK(m.byPeerRef(10, 5) == u);                                // tag2 resolution (sender, local id)
    CHECK(m.byPeerRef(20, 5) == nullptr);                          // per-sender namespace
    std::vector<uint64_t> spawnTo; std::vector<Bytes> toSender;
    for (const auto& s : sent) {
        if (s.payload[0] == 0x07) { spawnTo.push_back(s.to); CHECK_EQ(uint16_t(s.payload[37] | (s.payload[38] << 8)), id); }
        else if (s.to == 10) toSender.push_back(s.payload);
    }
    CHECK((spawnTo == std::vector<uint64_t>{20, 30}));             // SpawnUnit to everyone except the sender
    CHECK_EQ(toSender.size(), size_t(2));
    if (toSender.size() != 2) return;
    CHECK_EQ(toSender[0], (Bytes{0x0B, 5, 0, uint8_t(id & 0xFF), uint8_t(id >> 8)}));   // AssignClientUnit first
    CHECK_EQ(toSender[1], (Bytes{0x18, 5, 0, 0, 0}));                                    // then UnitSpawned(local id)
}

TEST_CASE(ud_host_client_spawn_requires_server_role_client_list_and_full_payload) {
    FreshMgr f; auto& m = f.m;
    uintptr_t next = 0x5000; std::vector<Sent> sent;
    const Bytes pkt = clientSpawnPacket(1);
    ClientSpawnRequest req;
    req.sender = 10; req.peers = {10}; req.data = pkt.data() + 1; req.size = pkt.size() - 1;
    req.isServer = false; req.senderIsClient = true;
    CHECK(handleClientSpawnUnit(req, m, hostHooks(next, sent)) == nullptr);
    req.isServer = true; req.senderIsClient = false;
    CHECK(handleClientSpawnUnit(req, m, hostHooks(next, sent)) == nullptr);
    req.senderIsClient = true; req.size = 37;
    CHECK(handleClientSpawnUnit(req, m, hostHooks(next, sent)) == nullptr);
    CHECK(sent.empty()); CHECK_EQ(next, uintptr_t(0x5000));
}

// ------------------------------------------------------------------ encoder

TEST_CASE(ud_unit_ref_encoder_tag_selection) {
    FreshMgr f; auto& m = f.m;
    CHECK_EQ(encodeUnitRef(m, nullptr).id, -1); CHECK_EQ(encodeUnitRef(m, nullptr).tag, uint8_t(0));
    GameObject* net = UP(0x10); GameObject* slot = UP(0x20); GameObject* pend = UP(0x30); GameObject* none = UP(0x40); GameObject* all3 = UP(0x50);
    m.clientRegister(net, 12);
    m.registerSlot(slot, 77);
    m.registerPending(3, pend);
    auto r = encodeUnitRef(m, net);  CHECK_EQ(r.tag, uint8_t(0)); CHECK_EQ(r.id, 12);
    r = encodeUnitRef(m, slot);      CHECK_EQ(r.tag, uint8_t(1)); CHECK_EQ(r.id, 77);
    r = encodeUnitRef(m, pend);      CHECK_EQ(r.tag, uint8_t(2)); CHECK_EQ(r.id, 3);       // pending local id
    r = encodeUnitRef(m, none);      CHECK_EQ(r.tag, uint8_t(0)); CHECK_EQ(r.id, -1);      // unknown -> tag0 -1
    m.clientRegister(all3, 9); m.registerSlot(all3, 8); m.registerPending(4, all3);
    r = encodeUnitRef(m, all3);      CHECK_EQ(r.tag, uint8_t(0)); CHECK_EQ(r.id, 9);       // net id wins
    m.unregister(all3);
    CHECK_EQ(encodeUnitRef(m, all3).id, -1);
}

TEST_CASE(ud_pending_unit_becomes_tag0_after_assign) {
    FreshMgr f; auto& m = f.m;
    uintptr_t next = 0x6000; std::vector<Sent> sent;
    GameObject* u = networkAwareSpawn(clientReq("client"), m, hooks(next, sent));
    CHECK_EQ(encodeUnitRef(m, u).tag, uint8_t(2));
    const Bytes pkt = RpcConnection::buildAssignClientUnitId(0, 41);
    CHECK(handleAssignClientUnit(m, true, 77, 77, pkt.data() + 1, 4));
    CHECK_EQ(encodeUnitRef(m, u).tag, uint8_t(0)); CHECK_EQ(encodeUnitRef(m, u).id, 41);
}

// ------------------------------------------------------------------ server spawn + apply counter

TEST_CASE(ud_server_spawn_broadcasts_unless_snapshot_apply_in_progress) {
    FreshMgr f; auto& m = f.m;
    uintptr_t next = 0x7000; std::vector<Sent> sent; std::vector<Bytes> bcast;
    NetSpawnRequest r; r.role = NetSpawnRole::Server; r.networkSync = "spawn"; r.nameHash = 9;
    GameObject* a = networkAwareSpawn(r, m, hooks(next, sent, &bcast));
    CHECK(a == UP(0x7000));
    const uint16_t unitIdA = m.wireIdOf(a);
    CHECK(unitIdA != UnitNetworkManager::kInvalidUnitId);
    CHECK_EQ(bcast.size(), size_t(1));
    if (bcast.size() == 1) {
        CHECK_EQ(bcast[0][0], uint8_t(0x07)); CHECK_EQ(uint16_t(bcast[0][37] | (bcast[0][38] << 8)), unitIdA);
    }
    CHECK(!m.isOwned(a));                                          // only sync "client" joins the owned set
    m.beginApply();
    GameObject* b = networkAwareSpawn(r, m, hooks(next, sent, &bcast));
    m.endApply();
    CHECK(b != nullptr);
    CHECK(m.wireIdOf(b) != UnitNetworkManager::kInvalidUnitId);   // still registered ...
    CHECK_EQ(bcast.size(), size_t(1));                             // ... but no SpawnUnit while applying
    r.networkSync = "client";
    GameObject* c = networkAwareSpawn(r, m, hooks(next, sent, &bcast));
    CHECK(m.isOwned(c)); CHECK_EQ(bcast.size(), size_t(2));
    r.networkSync = "husk";
    GameObject* d = networkAwareSpawn(r, m, hooks(next, sent, &bcast));
    CHECK(d != nullptr); CHECK_EQ(m.wireIdOf(d), UnitNetworkManager::kInvalidUnitId);   // local only
    CHECK_EQ(bcast.size(), size_t(2));
}

// ------------------------------------------------------------------ unregister

TEST_CASE(ud_unregister_and_detach_erase_pending_peer_ref_and_all_maps) {
    FreshMgr f; auto& m = f.m;
    GameObject* u = UP(0x80); GameObject* v = UP(0x90);
    m.hostRegister(u); m.setOwner(u, 5); m.takeOwnership(u); m.registerPending(2, u); m.registerPeerRef(5, 2, u);
    m.registerPending(3, v); m.registerPeerRef(6, 1, v);
    m.unregister(u);
    CHECK(m.pendingByLocal(2) == nullptr); CHECK(!m.pendingLocalOf(u).has_value());
    CHECK(m.byPeerRef(5, 2) == nullptr); CHECK(!m.ownerOf(u).has_value()); CHECK(!m.isOwned(u));
    CHECK_EQ(m.wireIdOf(u), UnitNetworkManager::kInvalidUnitId);
    CHECK(m.pendingByLocal(3) == v); CHECK(m.byPeerRef(6, 1) == v);   // other units untouched
    m.detach(v);
    CHECK(m.pendingByLocal(3) == nullptr); CHECK(m.byPeerRef(6, 1) == nullptr);
    m.registerPending(7, v);
    m.nextLocalSpawnId();
    m.clear();
    CHECK_EQ(m.pendingCount(), size_t(0));
    CHECK_EQ(m.nextLocalSpawnId(), uint16_t(0));                      // counter restarts with the session
}

TEST_CASE(ud_local_spawn_counter_is_post_increment_and_wraps) {
    FreshMgr f; auto& m = f.m;
    CHECK_EQ(m.nextLocalSpawnId(), uint16_t(0));
    CHECK_EQ(m.nextLocalSpawnId(), uint16_t(1));
    for (int i = 2; i < 65536; ++i) m.nextLocalSpawnId();
    CHECK_EQ(m.nextLocalSpawnId(), uint16_t(0));
}
