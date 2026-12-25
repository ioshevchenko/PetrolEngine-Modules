#include "test_main.hpp"
#include "diesel/network/UnitDataBlob.hpp"
#include "diesel/network/WorldStream.hpp"
#include "diesel/formats/ScriptDataWriter.hpp"
#include "diesel/formats/ScriptDataParser.hpp"
#include <memory>
#include <optional>

using namespace network::rpc::worldsync;
using namespace core::package;

static std::vector<uint8_t> make_tail(const std::string& script) {
    SDTable t; auto sv = std::make_shared<ScriptDataValue>(); sv->v = script;
    t.entries.emplace_back("script", sv);
    ScriptDataValue root; root.v = t;
    return serializeScriptData(root);
}

TEST_CASE(unit_with_real_scriptdata_tail_roundtrips_in_blob) {
    UnitSnapshot a;
    a.name_id = 0xAAAA; a.unit_id = 1; a.spawn_index = 0; a.ext_id = 5;
    a.scriptdata_tail = make_tail("mission_a");
    UnitSnapshot b;                               // empty tail (present=0)
    b.name_id = 0xBBBB; b.unit_id = 2; b.spawn_index = 1; b.ext_id = 6;
    UnitSnapshot c;
    c.name_id = 0xCCCC; c.unit_id = 3; c.spawn_index = 2; c.ext_id = 7;
    c.scriptdata_tail = make_tail("mission_c_longer_string");

    auto bytes = serializeBlob({ a, b, c });
    auto blob = deserializeBlob(bytes, DIESEL_2X, scriptDataByteSize);
    CHECK(blob.has_value()); if (!(blob.has_value())) return;
    CHECK_EQ(blob->units.size(), size_t(3));
    // ids exact
    CHECK_EQ(blob->units[0].name_id, 0xAAAAu);
    CHECK_EQ(blob->units[1].name_id, 0xBBBBu);
    CHECK_EQ(blob->units[2].name_id, 0xCCCCu);
    // tails recovered byte-for-byte, and the empty one stays empty
    CHECK(blob->units[0].scriptdata_tail == a.scriptdata_tail);
    CHECK_EQ(blob->units[1].scriptdata_tail.size(), size_t(0));
    CHECK(blob->units[2].scriptdata_tail == c.scriptdata_tail);
    // and each recovered tail parses back to its script string
    auto pa = parseScriptData(blob->units[0].scriptdata_tail);
    CHECK(pa != nullptr); if (!(pa != nullptr)) return;
    CHECK(std::get<std::string>(std::get<SDTable>(pa->v).entries[0].second->v) == "mission_a");
}

// In-memory host->client pipeline (no sockets, no sol): proves the wire path a real
// Network:drop_in (host) / SaveGameSegment-receiver (client) drives end to end.
TEST_CASE(host_to_client_inmemory_pipeline) {
    std::vector<UnitSnapshot> world;
    for (int i = 0; i < 30; ++i) {
        UnitSnapshot u; u.name_id = 0x4000u + i; u.unit_id = i; u.spawn_index = i; u.ext_id = 100 + i;
        if (i % 3 == 0) u.scriptdata_tail = make_tail("elem_" + std::to_string(i));
        world.push_back(u);
    }
    // HOST
    auto framed = frameBlob(serializeBlob(world));
    auto chunks = chunkFramed(framed, 0x77);
    // CLIENT
    BlobReassembler ra;
    std::optional<std::vector<uint8_t>> done;
    for (const auto& c : chunks) {
        auto payload = chunkToSegmentPayload(c);
        auto parsed = parseWorldChunk(payload.data(), payload.size());
        CHECK(parsed.has_value()); if (!(parsed.has_value())) return;
        if (auto f = ra.feed(*parsed)) done = f;
    }
    CHECK(done.has_value()); if (!(done.has_value())) return;
    auto blob = unframeBlob(*done);
    CHECK(blob.has_value()); if (!(blob.has_value())) return;
    auto out = deserializeBlob(*blob, DIESEL_2X, scriptDataByteSize);
    CHECK(out.has_value()); if (!(out.has_value())) return;
    CHECK_EQ(out->units.size(), world.size());
    CHECK_EQ(out->units[29].name_id, world[29].name_id);
    CHECK(out->units[0].scriptdata_tail == world[0].scriptdata_tail);   // tail survived the whole path
    CHECK_EQ(out->units[1].scriptdata_tail.size(), size_t(0));
}
