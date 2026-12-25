#include "test_main.hpp"
#include "diesel/network/WorldSyncCodec.hpp"
#include "diesel/network/WorldSyncProfile.hpp"
#include "core/Math/Quaternion.hpp"
#include <cmath>

using namespace network::rpc::worldsync;

TEST_CASE(bits_needed_basic) {
    CHECK_EQ(bits_needed(0), 1);
    CHECK_EQ(bits_needed(1), 1);
    CHECK_EQ(bits_needed(3), 2);
    CHECK_EQ(bits_needed(127), 7);
    CHECK_EQ(bits_needed(2000), 11);
    CHECK_EQ(bits_needed(200000), 18);
    CHECK_EQ(bits_needed(1048576), 21);
}

TEST_CASE(quantrange_derived) {
    CHECK_EQ(POS.irange(), 200000u);
    CHECK_EQ(POS.nbits(), 18);
    CHECK_EQ(ROT1.nbits(), 11);
    CHECK_EQ(ROT2.nbits(), 10);
}

TEST_CASE(profile_matches_hardcoded_ranges) {
    CHECK_EQ(DIESEL_2X.pos.nbits(), 18);
    CHECK_EQ(DIESEL_2X.linvel.nbits(), 11);
    CHECK_EQ(DIESEL_2X.angvel.nbits(), 10);
    CHECK_EQ(DIESEL_2X.quatComp.irange(), 255u);
    CHECK_EQ(bits_needed(DIESEL_2X.spawnIndexMax - DIESEL_2X.spawnIndexMin), 12);
    CHECK_EQ(bits_needed(DIESEL_2X.extIdMax - DIESEL_2X.extIdMin), 21);
    // ranges are byte-for-byte the current inline constants (the seam adds no drift)
    CHECK(DIESEL_2X.pos.fmin == POS.fmin && DIESEL_2X.pos.fmax == POS.fmax && DIESEL_2X.pos.step == POS.step);
    CHECK(DIESEL_2X.linvel.step == ROT1.step);
    CHECK(DIESEL_2X.angvel.step == ROT2.step);
}

TEST_CASE(profile_x64_matches_win32_ranges_but_differs_in_sdwidth) {
    // The x64 quant ranges equal 2.x; the network id
    // (-1..8190, 13 b) and slot id (-1..0x2000000, 26 b) ranges are wider.
    CHECK(DIESEL_3X.pos.fmin == DIESEL_2X.pos.fmin && DIESEL_3X.pos.fmax == DIESEL_2X.pos.fmax && DIESEL_3X.pos.step == DIESEL_2X.pos.step);
    CHECK(DIESEL_3X.linvel.step == DIESEL_2X.linvel.step);
    CHECK(DIESEL_3X.angvel.step == DIESEL_2X.angvel.step);
    CHECK(DIESEL_3X.quatComp.irange() == DIESEL_2X.quatComp.irange());
    CHECK_EQ(DIESEL_3X.spawnIndexMin, DIESEL_2X.spawnIndexMin);
    CHECK_EQ(DIESEL_3X.spawnIndexMax, 8190);
    CHECK_EQ(DIESEL_3X.extIdMin, DIESEL_2X.extIdMin);
    CHECK_EQ(DIESEL_3X.extIdMax, 33554432);
}

TEST_CASE(quantized_roundtrip_within_tolerance) {
    const float vals[] = { 0.f, 1.f, -1.f, 12345.6f, -98765.4f, 100000.f, -100000.f };
    for (float v : vals) {
        network::rpc::BitWriter w;
        writeQuantized(w, v, POS);
        network::rpc::BitReader r(w.bytes());
        float got = readQuantized(r, POS);
        CHECK(std::fabs(got - v) <= POS.step / 2.f + 1e-3f);
        CHECK(!r.overflow());
    }
}

TEST_CASE(quantized_clamps_out_of_range) {
    network::rpc::BitWriter w;
    writeQuantized(w, 1e9f, POS);        // way above fmax
    network::rpc::BitReader r(w.bytes());
    CHECK(std::fabs(readQuantized(r, POS) - POS.fmax) <= POS.step);
}

TEST_CASE(ranged_int_roundtrip_exact) {
    for (int32_t v = -1; v <= 4094; v += 337) {
        network::rpc::BitWriter w;
        writeRangedInt(w, v, -1, 4094);
        network::rpc::BitReader r(w.bytes());
        CHECK_EQ(readRangedInt(r, -1, 4094), v);
    }
}

static float quat_dot(const core::math::Quaternion& a, const core::math::Quaternion& b) {
    return a.x*b.x + a.y*b.y + a.z*b.z + a.w*b.w;
}

TEST_CASE(quat_roundtrip_all_largest_axes) {
    using Q = core::math::Quaternion;
    const Q qs[] = {
        Q(1,0,0,0), Q(0,1,0,0), Q(0,0,1,0), Q(0,0,0,1),
        Q(0.5f,0.5f,0.5f,0.5f), Q(-0.5f,0.5f,-0.5f,0.5f),
    };
    for (Q q : qs) {
        network::rpc::BitWriter w;
        writeQuat(w, q, QUAT_COMP);
        network::rpc::BitReader r(w.bytes());
        Q got = readQuat(r, QUAT_COMP);
        // quaternions equal up to sign; |dot| ~ 1
        CHECK(std::fabs(std::fabs(quat_dot(q, got)) - 1.f) < 0.02f);
        CHECK(!r.overflow());
    }
}

#include "diesel/network/UnitDataBlob.hpp"
#include "diesel/network/WorldStream.hpp"

static UnitSnapshot make_unit() {
    UnitSnapshot u;
    u.name_id = 0x0123456789ABCDEFull;
    u.unit_id = 0xFEDCBA9876543210ull;
    u.flag0 = true; u.flag1 = false;
    u.spawn_index = 42;
    u.ext_id = 100000;
    u.state_mask = { true, false, true, true, false };
    UnitSnapshotElement e;
    e.flagA = true; e.flagB = false; e.mode = 1;   // flagA && mode==1 => payload present
    e.position = { 12.f, -34.f, 56.f };
    e.rotation = core::math::Quaternion(0.5f, 0.5f, 0.5f, 0.5f);
    e.linvel = { 100.f, -200.f, 300.f };
    e.angvel = { 1.f, -2.f, 3.f };
    u.elements = { e };
    u.scriptdata_tail.clear();
    return u;
}

TEST_CASE(unit_roundtrip) {
    UnitSnapshot u = make_unit();
    network::rpc::BitWriter w;
    serializeUnit(w, u);
    network::rpc::BitReader r(w.bytes());
    UnitSnapshot got = deserializeUnit(r, w.bytes());
    CHECK(!r.overflow());
    CHECK_EQ(got.name_id, u.name_id);
    CHECK_EQ(got.unit_id, u.unit_id);
    CHECK_EQ(got.flag0, u.flag0);
    CHECK_EQ(got.flag1, u.flag1);
    CHECK_EQ(got.spawn_index, u.spawn_index);
    CHECK_EQ(got.ext_id, u.ext_id);
    CHECK_EQ(got.state_mask.size(), u.state_mask.size());
    CHECK_EQ(got.elements.size(), u.elements.size());
    CHECK_EQ(got.scriptdata_tail.size(), size_t(0));
    CHECK(std::fabs(got.elements[0].position.x - 12.f) <= 0.5f);
    CHECK_EQ(got.elements[0].mode, u.elements[0].mode);
    CHECK_EQ(got.elements[0].flagA, u.elements[0].flagA);
    CHECK_EQ(got.elements[0].flagB, u.elements[0].flagB);
    CHECK(std::fabs(got.elements[0].linvel.x - 100.f) <= 5.f);   // ROT1 step 10
    CHECK(std::fabs(got.elements[0].angvel.z - 3.f) <= 0.05f);   // ROT2 step 0.1
}

TEST_CASE(blob_roundtrip_many) {
    std::vector<UnitSnapshot> units = { make_unit(), make_unit(), make_unit() };
    units[1].elements.clear();
    units[2].state_mask.clear();
    auto bytes = serializeBlob(units);
    auto blob = deserializeBlob(bytes);
    CHECK(blob.has_value());
    CHECK_EQ(blob->units.size(), size_t(3));
    CHECK_EQ(blob->units[0].name_id, units[0].name_id);
    CHECK_EQ(blob->units[1].elements.size(), size_t(0));
    CHECK_EQ(blob->units[2].state_mask.size(), size_t(0));
}

TEST_CASE(blob_empty) {
    auto bytes = serializeBlob({});
    auto blob = deserializeBlob(bytes);
    CHECK(blob.has_value());
    CHECK_EQ(blob->units.size(), size_t(0));
}

TEST_CASE(worldstream_frame_roundtrip) {
    std::vector<uint8_t> blob = serializeBlob({ make_unit(), make_unit() });
    auto framed = frameBlob(blob);
    // framed = [u32 uncompressed_size][zlib]; first dword is the raw blob size, LE.
    uint32_t n = framed[0] | (framed[1] << 8) | (framed[2] << 16) | (uint32_t(framed[3]) << 24);
    CHECK_EQ(n, static_cast<uint32_t>(blob.size()));
    auto back = unframeBlob(framed);
    CHECK(back.has_value());
    CHECK_EQ(back->size(), blob.size());
    CHECK(*back == blob);
}

TEST_CASE(worldstream_full_pipeline_roundtrip) {
    // Build several distinct units, serialize -> frame -> chunk -> reassemble -> unframe -> parse.
    std::vector<UnitSnapshot> units;
    for (int i = 0; i < 40; ++i) {
        UnitSnapshot u = make_unit();
        u.name_id = 0x1000u + i;
        u.unit_id = 0x2000u + i * 7;
        u.spawn_index = i;
        units.push_back(u);
    }
    auto framed = frameBlob(serializeBlob(units));
    auto chunks = chunkFramed(framed, /*transfer_id*/ 0x1234);
    BlobReassembler ra;
    std::optional<std::vector<uint8_t>> done;
    for (const auto& c : chunks) { auto r = ra.feed(c); if (r) done = r; }
    CHECK(done.has_value());
    CHECK(*done == framed);
    auto blob = unframeBlob(*done);
    CHECK(blob.has_value());
    auto parsed = deserializeBlob(*blob);
    CHECK(parsed.has_value());
    CHECK_EQ(parsed->units.size(), units.size());
    CHECK_EQ(parsed->units[39].name_id, units[39].name_id);
    CHECK_EQ(parsed->units[39].spawn_index, 39);
}

TEST_CASE(worldstream_segment_payload_roundtrip) {
    // Round-trip through the actual SaveGameSegment(0x12) payload byte format.
    std::vector<UnitSnapshot> units;
    for (int i = 0; i < 25; ++i) { UnitSnapshot u = make_unit(); u.name_id = 0x900u + i; units.push_back(u); }
    auto framed = frameBlob(serializeBlob(units));
    auto chunks = chunkFramed(framed, 0xBEEF);
    BlobReassembler ra;
    std::optional<std::vector<uint8_t>> done;
    for (const auto& c : chunks) {
        auto payload = chunkToSegmentPayload(c);           // wire bytes after the 0x12 type byte
        auto parsed = parseWorldChunk(payload.data(), payload.size());
        CHECK(parsed.has_value());
        CHECK_EQ(parsed->transfer_id, uint16_t(0xBEEF));
        auto r = ra.feed(*parsed);
        if (r) done = r;
    }
    CHECK(done.has_value());
    auto blob = unframeBlob(*done);
    CHECK(blob.has_value());
    auto out = deserializeBlob(*blob);
    CHECK(out.has_value());
    CHECK_EQ(out->units.size(), units.size());
    CHECK_EQ(out->units[24].name_id, units[24].name_id);
}

TEST_CASE(worldstream_parse_chunk_too_short) {
    std::vector<uint8_t> tiny = { 1, 2, 3 };
    CHECK(!parseWorldChunk(tiny.data(), tiny.size()).has_value());
}

TEST_CASE(worldstream_chunking_and_reassembly) {
    // Synthetic 2500-byte framed buffer => 3 chunks (1070,1070,360).
    std::vector<uint8_t> framed(2500);
    for (size_t i = 0; i < framed.size(); ++i) framed[i] = static_cast<uint8_t>(i * 31 + 7);
    auto chunks = chunkFramed(framed, 42);
    CHECK_EQ(chunks.size(), size_t(3));
    CHECK_EQ(chunks[0].data.size(), size_t(1070));
    CHECK_EQ(chunks[2].data.size(), size_t(360));
    CHECK_EQ(chunks[2].total_size, uint32_t(2500));

    // Out-of-order feed + a duplicate; still reassembles once and equals the original.
    BlobReassembler ra;
    CHECK(!ra.feed(chunks[2]).has_value());
    CHECK(!ra.feed(chunks[0]).has_value());
    CHECK(!ra.feed(chunks[0]).has_value());   // duplicate ignored, not complete
    auto done = ra.feed(chunks[1]);
    CHECK(done.has_value());
    CHECK(*done == framed);

    // A chunk with an out-of-range index is dropped and never completes a transfer.
    BlobReassembler ra2;
    WorldChunk bad = chunks[0];
    bad.chunk_idx = 99;
    CHECK(!ra2.feed(bad).has_value());
}

TEST_CASE(blob_malformed_returns_nullopt) {
    std::vector<uint8_t> bad = { 0xFF, 0xFF, 0xFF, 0xFF }; // count = 4G, no data
    CHECK(!deserializeBlob(bad).has_value());
}

TEST_CASE(unit_golden_layout) {
    UnitSnapshot u;                 // minimal: all defaults, no elements/mask/tail
    u.name_id = 0x1122334455667788ull;
    u.unit_id = 0x0102030405060708ull;
    u.spawn_index = 0;
    u.ext_id = 0;
    network::rpc::BitWriter w;
    serializeUnit(w, u);
    const auto& b = w.bytes();
    // First 16 bytes are the two little-endian u64 ids — assert them exactly.
    const uint8_t want_ids[16] = {
        0x88,0x77,0x66,0x55,0x44,0x33,0x22,0x11,
        0x08,0x07,0x06,0x05,0x04,0x03,0x02,0x01,
    };
    CHECK(b.size() >= 16);
    for (int i = 0; i < 16; ++i) CHECK_EQ(b[i], want_ids[i]);
    // Lock total size so the bit block + tail framing can't silently change.
    // 16 ids + 50-bit block (49 fields + 1 present) padded to 7 bytes; no tail.
    CHECK_EQ(b.size(), 23);
}
