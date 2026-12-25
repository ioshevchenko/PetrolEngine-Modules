#include "test_main.hpp"
#include "diesel/formats/ScriptDataWriter.hpp"
#include "diesel/formats/ScriptDataParser.hpp"
#include <memory>

using namespace core::package;

static std::shared_ptr<ScriptDataValue> V() { return std::make_shared<ScriptDataValue>(); }
static std::shared_ptr<ScriptDataValue> Vf(float f){ auto v=V(); v->v=f; return v; }
static std::shared_ptr<ScriptDataValue> Vs(std::string s){ auto v=V(); v->v=std::move(s); return v; }
static std::shared_ptr<ScriptDataValue> Vb(bool b){ auto v=V(); v->v=b; return v; }
static std::shared_ptr<ScriptDataValue> Vid(uint64_t h){ auto v=V(); v->v=h; return v; }
static std::shared_ptr<ScriptDataValue> Vvec(float x,float y,float z){ auto v=V(); v->v=SDVector{x,y,z}; return v; }

TEST_CASE(scriptdata_writer_scalars_roundtrip) {
    // Root table: { name="hello", n=3.5, on=true, off=false, nothing=nil }
    SDTable t;
    t.entries.emplace_back("name", Vs("hello"));
    t.entries.emplace_back("n", Vf(3.5f));
    t.entries.emplace_back("on", Vb(true));
    t.entries.emplace_back("off", Vb(false));
    t.entries.emplace_back("nothing", V());   // nil
    auto root = V(); root->v = t;

    auto bytes = serializeScriptData(*root, ScriptDataWidth::Bits32);
    auto back = parseScriptData(bytes);
    CHECK(back != nullptr); if (!(back != nullptr)) return;
    CHECK(std::holds_alternative<SDTable>(back->v)); if (!(std::holds_alternative<SDTable>(back->v))) return;
    auto& bt = std::get<SDTable>(back->v);
    CHECK_EQ(bt.entries.size(), size_t(5));
    // entries preserve order
    CHECK(bt.entries[0].first == "name");
    CHECK(std::get<std::string>(bt.entries[0].second->v) == "hello");
    CHECK(std::get<float>(bt.entries[1].second->v) == 3.5f);
    CHECK(std::get<bool>(bt.entries[2].second->v) == true);
    CHECK(std::get<bool>(bt.entries[3].second->v) == false);
    CHECK(std::holds_alternative<std::nullptr_t>(bt.entries[4].second->v));
}

TEST_CASE(scriptdata_writer_compound_roundtrip) {
    SDTable t;
    t.entries.emplace_back("pos", Vvec(1.f, 2.f, 3.f));
    { auto q = V(); q->v = SDQuaternion{0.f,0.f,0.f,1.f}; t.entries.emplace_back("rot", q); }
    t.entries.emplace_back("hash", Vid(0xDEADBEEFCAFEull));
    auto root = V(); root->v = t;
    auto back = parseScriptData(serializeScriptData(*root));
    CHECK(back != nullptr); if (!(back != nullptr)) return;
    auto& bt = std::get<SDTable>(back->v);
    auto vv = std::get<SDVector>(bt.entries[0].second->v);
    CHECK(vv.x == 1.f && vv.y == 2.f && vv.z == 3.f);
    CHECK(std::get<SDQuaternion>(bt.entries[1].second->v).w == 1.f);
    CHECK_EQ(std::get<uint64_t>(bt.entries[2].second->v), 0xDEADBEEFCAFEull);
}

TEST_CASE(scriptdata_writer_nested_and_numeric_keys) {
    // mission_element_data shape: numeric array of nested tables.
    SDTable inner; inner.entries.emplace_back("script", Vs("s1"));
    auto innerV = V(); innerV->v = inner;
    SDTable outer;
    outer.entries.emplace_back("1", innerV);      // numeric key -> float item
    outer.entries.emplace_back("2", Vs("second"));
    auto root = V(); root->v = outer;
    auto back = parseScriptData(serializeScriptData(*root));
    CHECK(back != nullptr); if (!(back != nullptr)) return;
    auto& bt = std::get<SDTable>(back->v);
    CHECK(bt.entries[0].first == "1");            // integer key round-trips to "1"
    CHECK(std::get<std::string>(std::get<SDTable>(bt.entries[0].second->v).entries[0].second->v) == "s1");
    CHECK(bt.entries[1].first == "2");
}

TEST_CASE(scriptdata_writer_string_dedup) {
    SDTable t;
    t.entries.emplace_back("a", Vs("same"));
    t.entries.emplace_back("b", Vs("same"));
    auto root = V(); root->v = t;
    auto bytes = serializeScriptData(*root);
    // strings section count (descriptor 1, +4) must be 3: keys "a","b" + value "same" (deduped once).
    uint32_t strCount = bytes[1*16+4] | (bytes[1*16+5]<<8) | (bytes[1*16+6]<<16) | (uint32_t(bytes[1*16+7])<<24);
    CHECK_EQ(strCount, 3u);
}

TEST_CASE(scriptdata_bytesize_matches_blob_length) {
    SDTable t;
    t.entries.emplace_back("name", Vs("hello"));
    t.entries.emplace_back("pos", Vvec(1.f,2.f,3.f));
    t.entries.emplace_back("1", Vf(7.f));
    auto root = V(); root->v = t;
    auto bytes = serializeScriptData(*root);
    CHECK_EQ(scriptDataByteSize(bytes), bytes.size());

    // Concatenated: size probe of the first blob must equal the first blob's length,
    // independent of trailing bytes (the "next unit" in the real stream).
    std::vector<uint8_t> concat = bytes;
    concat.insert(concat.end(), { 0xAA, 0xBB, 0xCC });
    CHECK_EQ(scriptDataByteSize(concat), bytes.size());
}

// ---- Diesel 3.0 (64-bit) round-trip cases ------------------------------------------------

TEST_CASE(scriptdata_writer_scalars_roundtrip_64) {
    SDTable t;
    t.entries.emplace_back("name", Vs("hello"));
    t.entries.emplace_back("n", Vf(3.5f));
    t.entries.emplace_back("on", Vb(true));
    t.entries.emplace_back("off", Vb(false));
    t.entries.emplace_back("nothing", V());   // nil
    auto root = V(); root->v = t;

    auto bytes = serializeScriptData(*root, ScriptDataWidth::Bits64);
    auto back = parseScriptData(bytes);
    CHECK(back != nullptr); if (!(back != nullptr)) return;
    CHECK(std::holds_alternative<SDTable>(back->v)); if (!(std::holds_alternative<SDTable>(back->v))) return;
    auto& bt = std::get<SDTable>(back->v);
    CHECK_EQ(bt.entries.size(), size_t(5));
    CHECK(bt.entries[0].first == "name");
    CHECK(std::get<std::string>(bt.entries[0].second->v) == "hello");
    CHECK(std::get<float>(bt.entries[1].second->v) == 3.5f);
    CHECK(std::get<bool>(bt.entries[2].second->v) == true);
    CHECK(std::get<bool>(bt.entries[3].second->v) == false);
    CHECK(std::holds_alternative<std::nullptr_t>(bt.entries[4].second->v));
}

TEST_CASE(scriptdata_writer_compound_roundtrip_64) {
    SDTable t;
    t.entries.emplace_back("pos", Vvec(1.f, 2.f, 3.f));
    { auto q = V(); q->v = SDQuaternion{0.f,0.f,0.f,1.f}; t.entries.emplace_back("rot", q); }
    t.entries.emplace_back("hash", Vid(0xDEADBEEFCAFEull));
    auto root = V(); root->v = t;
    auto back = parseScriptData(serializeScriptData(*root, ScriptDataWidth::Bits64));
    CHECK(back != nullptr); if (!(back != nullptr)) return;
    auto& bt = std::get<SDTable>(back->v);
    auto vv = std::get<SDVector>(bt.entries[0].second->v);
    CHECK(vv.x == 1.f && vv.y == 2.f && vv.z == 3.f);
    CHECK(std::get<SDQuaternion>(bt.entries[1].second->v).w == 1.f);
    CHECK_EQ(std::get<uint64_t>(bt.entries[2].second->v), 0xDEADBEEFCAFEull);
}

TEST_CASE(scriptdata_writer_nested_and_numeric_keys_64) {
    SDTable inner; inner.entries.emplace_back("script", Vs("s1"));
    auto innerV = V(); innerV->v = inner;
    SDTable outer;
    outer.entries.emplace_back("1", innerV);      // numeric key -> float item
    outer.entries.emplace_back("2", Vs("second"));
    auto root = V(); root->v = outer;
    auto back = parseScriptData(serializeScriptData(*root, ScriptDataWidth::Bits64));
    CHECK(back != nullptr); if (!(back != nullptr)) return;
    auto& bt = std::get<SDTable>(back->v);
    CHECK(bt.entries[0].first == "1");
    CHECK(std::get<std::string>(std::get<SDTable>(bt.entries[0].second->v).entries[0].second->v) == "s1");
    CHECK(bt.entries[1].first == "2");
}

TEST_CASE(scriptdata_writer_string_dedup_64) {
    SDTable t;
    t.entries.emplace_back("a", Vs("same"));
    t.entries.emplace_back("b", Vs("same"));
    auto root = V(); root->v = t;
    auto bytes = serializeScriptData(*root, ScriptDataWidth::Bits64);
    auto back = parseScriptData(bytes);
    CHECK(back != nullptr); if (!(back != nullptr)) return;
    auto& bt = std::get<SDTable>(back->v);
    CHECK(std::get<std::string>(bt.entries[0].second->v) == "same");
    CHECK(std::get<std::string>(bt.entries[1].second->v) == "same");
    // strings section count (descriptor 1, u64 count @ +8) must be 3: keys "a","b" + deduped "same".
    uint64_t strCount = 0;
    for (int i = 0; i < 8; ++i) strCount |= uint64_t(bytes[1*32 + 8 + i]) << (8*i);
    CHECK_EQ(strCount, uint64_t(3));
}

TEST_CASE(scriptdata_bytesize_matches_blob_length_64) {
    SDTable t;
    t.entries.emplace_back("name", Vs("hello"));
    t.entries.emplace_back("pos", Vvec(1.f,2.f,3.f));
    t.entries.emplace_back("1", Vf(7.f));
    auto root = V(); root->v = t;
    auto bytes = serializeScriptData(*root, ScriptDataWidth::Bits64);
    CHECK_EQ(scriptDataByteSize(bytes), bytes.size());

    std::vector<uint8_t> concat = bytes;
    concat.insert(concat.end(), { 0xAA, 0xBB, 0xCC });
    CHECK_EQ(scriptDataByteSize(concat), bytes.size());
}
