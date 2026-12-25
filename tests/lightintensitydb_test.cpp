// LightIntensityTable вЂ” РїРѕРІРµРґРµРЅРёРµ СЃРІРµСЂРµРЅРѕ СЃ РѕСЂРёРіРёРЅР°Р»СЊРЅС‹Рј РґРІРёР¶РєРѕРј: РєР°РєРёРµ РЅРѕРґС‹ СѓС‡РёС‚С‹РІР°СЋС‚СЃСЏ, РєР°РєРёРµ
// РґРµС„РѕР»С‚С‹ Сѓ Р°С‚СЂРёР±СѓС‚РѕРІ Рё С‡С‚Рѕ РІРѕР·РІСЂР°С‰Р°РµС‚СЃСЏ РїСЂРё РїСЂРѕРјР°С…Рµ.
// РўРµСЃС‚С‹ РёРґСѓС‚ С‡РµСЂРµР· loadFromBuffer, РїРѕСЌС‚РѕРјСѓ РЅРµ РЅСѓР¶РЅС‹ РЅРё Р±Р°РЅРґР», РЅРё PackageManager.
#include "test_main.hpp"
#include "render/LightIntensityTable.hpp"

#include <string>
#include <vector>
#ifdef PETROL_ENABLE_DIESEL
#include "diesel/formats/LightIntensityDB.hpp"
#include "diesel/formats/ScriptDataWriter.hpp"
#include "diesel/formats/ScriptDataParser.hpp"
#include <memory>
namespace {
    struct RegisterDieselLightIntensityDecoder {
        RegisterDieselLightIntensityDecoder() { diesel::registerDieselLightIntensityDecoder(); }
    } g_registerDieselLightIntensityDecoder;
}
#endif

using render::LightIntensityTable;

namespace {
    std::vector<uint8_t> bytesOf(const std::string& s) {
        return std::vector<uint8_t>(s.begin(), s.end());
    }

    // Р¤РѕСЂРјР° СЂРµР°Р»СЊРЅРѕРіРѕ core/settings/light_intensities: РєРѕСЂРµРЅСЊ СЃ РґРµС‚СЊРјРё <intensity>.
    const char* kXml =
        "<light_intensities>\n"
        "  <intensity name=\"none\" value=\"0.0\"/>\n"
        "  <intensity name=\"identity\" value=\"1.0\"/>\n"
        "  <intensity name=\"streetlight\" value=\"1.2\" specular_multiplier=\"0.5\"/>\n"
        "  <intensity name=\"sun\" value=\"3.0\"/>\n"
        "</light_intensities>\n";
}

#ifdef PETROL_ENABLE_DIESEL
TEST_CASE(lightintensitydb_xml_values_and_order) {
    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(bytesOf(kXml)));

    CHECK_EQ(db.lookup(core::Idstring("none")), 0.0f);
    CHECK_EQ(db.lookup(core::Idstring("identity")), 1.0f);
    CHECK_EQ(db.lookup(core::Idstring("streetlight")), 1.2f);
    CHECK_EQ(db.lookup(core::Idstring("sun")), 3.0f);

    // list() РѕС‚РґР°С‘С‚ РёРјРµРЅР° РІ РїРѕСЂСЏРґРєРµ РІСЃС‚Р°РІРєРё.
    const auto names = db.list();
    CHECK_EQ(names.size(), size_t(4));
    if (names.size() == 4) {
        CHECK(names[0] == core::Idstring("none"));
        CHECK(names[1] == core::Idstring("identity"));
        CHECK(names[2] == core::Idstring("streetlight"));
        CHECK(names[3] == core::Idstring("sun"));
    }
}

TEST_CASE(lightintensitydb_attribute_defaults) {
    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(bytesOf(kXml)));

    // specular_multiplier Р·Р°РґР°РЅ СЏРІРЅРѕ
    CHECK_EQ(db.lookupSpecularMultiplier(core::Idstring("streetlight")), 0.5f);
    // РЅРµ Р·Р°РґР°РЅ -> 1.0
    CHECK_EQ(db.lookupSpecularMultiplier(core::Idstring("sun")), 1.0f);
    CHECK_EQ(db.lookupSpecularMultiplier(core::Idstring("identity")), 1.0f);
}

TEST_CASE(lightintensitydb_missing_value_attribute_is_zero) {
    // value РѕС‚СЃСѓС‚СЃС‚РІСѓРµС‚ -> 0.0, Р° РЅРµ 1.0: РґРµС„РѕР»С‚С‹ Сѓ value Рё specular_multiplier СЂР°Р·РЅС‹Рµ.
    const char* xml =
        "<light_intensities>"
        "  <intensity name=\"bare\"/>"
        "</light_intensities>";
    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(bytesOf(xml)));

    CHECK_EQ(db.lookup(core::Idstring("bare")), 0.0f);
    CHECK_EQ(db.lookupSpecularMultiplier(core::Idstring("bare")), 1.0f);
    CHECK_EQ(db.list().size(), size_t(1));
}

TEST_CASE(lightintensitydb_skips_foreign_and_nameless_nodes) {
    const char* xml =
        "<light_intensities>"
        "  <intensity name=\"kept\" value=\"2.0\"/>"
        "  <intensity value=\"9.0\"/>"          // РЅРµС‚ name -> РїСЂРѕРїСѓСЃРє
        "  <channel name=\"other\" value=\"7.0\"/>"  // РЅРµ intensity -> РїСЂРѕРїСѓСЃРє
        "</light_intensities>";
    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(bytesOf(xml)));

    CHECK_EQ(db.list().size(), size_t(1));
    CHECK_EQ(db.lookup(core::Idstring("kept")), 2.0f);
    CHECK_EQ(db.lookup(core::Idstring("other")), 0.0f);
}

TEST_CASE(lightintensitydb_duplicate_name_overwrites_in_place) {
    // find-or-append: РїРѕРІС‚РѕСЂРЅРѕРµ РёРјСЏ РїРµСЂРµРїРёСЃС‹РІР°РµС‚ Р·Р°РїРёСЃСЊ, РІРµРєС‚РѕСЂ РЅРµ СЂР°СЃС‚С‘С‚.
    const char* xml =
        "<light_intensities>"
        "  <intensity name=\"dup\" value=\"1.0\" specular_multiplier=\"0.25\"/>"
        "  <intensity name=\"after\" value=\"5.0\"/>"
        "  <intensity name=\"dup\" value=\"4.0\"/>"
        "</light_intensities>";
    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(bytesOf(xml)));

    const auto names = db.list();
    CHECK_EQ(names.size(), size_t(2));
    if (names.size() == 2) {
        CHECK(names[0] == core::Idstring("dup"));    // РѕСЃС‚Р°Р»Р°СЃСЊ РЅР° РїРµСЂРІРѕР№ РїРѕР·РёС†РёРё
        CHECK(names[1] == core::Idstring("after"));
    }
    CHECK_EQ(db.lookup(core::Idstring("dup")), 4.0f);
    CHECK_EQ(db.lookupSpecularMultiplier(core::Idstring("dup")), 1.0f);  // РїРµСЂРµР·Р°РїРёСЃСЊ С†РµР»РёРєРѕРј
}

TEST_CASE(lightintensitydb_misses_return_zero) {
    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(bytesOf(kXml)));

    // РќРµ РЅР°Р№РґРµРЅРѕ -> 0.0. РќР• 1.0.
    CHECK_EQ(db.lookup(core::Idstring("no_such_preset")), 0.0f);
    CHECK_EQ(db.lookupSpecularMultiplier(core::Idstring("no_such_preset")), 0.0f);

    // РџСѓСЃС‚Р°СЏ Р‘Р” вЂ” С‚РѕС‚ Р¶Рµ РѕС‚РІРµС‚.
    LightIntensityTable empty(1.0f);
    CHECK_EQ(empty.lookup(core::Idstring("identity")), 0.0f);
    CHECK_EQ(empty.list().size(), size_t(0));
}

TEST_CASE(lightintensitydb_reverse_lookup) {
    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(bytesOf(kXml)));

    CHECK(db.reverseLookup(1.2f) == core::Idstring("streetlight"));
    CHECK(db.reverseLookup(3.0f) == core::Idstring("sun"));

    // РџСЂРѕРјР°С… -> Idstring::unassigned == 0xFFFFFFFFFFFFFFFF
    CHECK(db.reverseLookup(2.5f) == core::Idstring(LightIntensityTable::kUnassigned));
    CHECK_EQ(db.reverseLookup(2.5f).raw_hash(), LightIntensityTable::kUnassigned);
}

#endif
TEST_CASE(lightintensitydb_platform_intensity_scale) {
    // РџСЂРѕСЃС‚Рѕ РїРѕР»Рµ, Р·Р°РґР°РЅРЅРѕРµ РєРѕРЅСЃС‚СЂСѓРєС‚РѕСЂРѕРј. РќР° PC РґРІРёР¶РѕРє РїРµСЂРµРґР°С‘С‚ 1.0f.
    LightIntensityTable pc(1.0f);
    CHECK_EQ(pc.platformIntensityScale(), 1.0f);

    LightIntensityTable other(0.75f);
    CHECK_EQ(other.platformIntensityScale(), 0.75f);
}

#ifdef PETROL_ENABLE_DIESEL
TEST_CASE(lightintensitydb_rejects_garbage_buffer) {
    LightIntensityTable db(1.0f);
    CHECK(!db.loadFromBuffer(std::vector<uint8_t>{}));
    CHECK(!db.loadFromBuffer(bytesOf("<light_intensities><unclosed>")));
    CHECK_EQ(db.list().size(), size_t(0));
}

TEST_CASE(lightintensitydb_rejects_binary_garbage) {
    // РќРµ XML (РЅРµ РЅР°С‡РёРЅР°РµС‚СЃСЏ СЃ '<') Рё РЅРµ РІР°Р»РёРґРЅР°СЏ ScriptData -> СѓС…РѕРґРёС‚ РІ ScriptData-РїР°СЂСЃРµСЂ
    // Р°РІС‚РѕРѕРїСЂРµРґРµР»РµРЅРёРµРј С„РѕСЂРјР°С‚Р° Рё РґРѕР»Р¶РЅР° Р°РєРєСѓСЂР°С‚РЅРѕ РїСЂРѕРІР°Р»РёС‚СЊСЃСЏ, Р° РЅРµ СѓРїР°СЃС‚СЊ.
    LightIntensityTable db(1.0f);
    CHECK(!db.loadFromBuffer(std::vector<uint8_t>{0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02}));
    CHECK_EQ(db.list().size(), size_t(0));
}

// --- cooked ScriptData ------------------------------------------------------------------------
// РЁРёРїРїРёС‚СЃСЏ light_intensities Р»РёР±Рѕ XML-С‚РµРєСЃС‚РѕРј, Р»РёР±Рѕ cooked-СЃРєСЂРёРїС‚РґР°С‚РѕР№; loadFromBuffer РґРµСЂР¶РёС‚ РѕР±Р°.
namespace {
    using namespace core::package;

    std::shared_ptr<ScriptDataValue> sdStr(std::string s) {
        auto v = std::make_shared<ScriptDataValue>(); v->v = std::move(s); return v;
    }
    std::shared_ptr<ScriptDataValue> sdFloat(float f) {
        auto v = std::make_shared<ScriptDataValue>(); v->v = f; return v;
    }

    // РћРґРЅР° РЅРѕРґР° <intensity> РІ СЃРєСЂРёРїС‚РґР°С‚Рµ: С‚Р°Р±Р»РёС†Р° СЃ _meta="intensity".
    std::shared_ptr<ScriptDataValue> sdIntensity(const std::string& name,
                                                 const float* value,
                                                 const float* specular) {
        SDTable t;
        t.meta = "intensity";
        if (!name.empty()) t.entries.emplace_back("name", sdStr(name));
        if (value)    t.entries.emplace_back("value", sdFloat(*value));
        if (specular) t.entries.emplace_back("specular_multiplier", sdFloat(*specular));
        auto v = std::make_shared<ScriptDataValue>(); v->v = t; return v;
    }

    std::vector<uint8_t> cookedFixture() {
        const float v_none = 0.0f, v_street = 1.2345678f, spec_street = 0.5f, v_sun = 3.0f;
        SDTable root;
        root.entries.emplace_back("1", sdIntensity("none", &v_none, nullptr));
        root.entries.emplace_back("2", sdIntensity("streetlight", &v_street, &spec_street));
        root.entries.emplace_back("3", sdIntensity("sun", &v_sun, nullptr));
        root.entries.emplace_back("4", sdIntensity("bare", nullptr, nullptr));
        ScriptDataValue rv; rv.v = root;
        return serializeScriptData(rv, ScriptDataWidth::Bits32);
    }
}

TEST_CASE(lightintensitydb_scriptdata_values_and_order) {
    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(cookedFixture()));

    CHECK_EQ(db.lookup(core::Idstring("none")), 0.0f);
    CHECK_EQ(db.lookup(core::Idstring("streetlight")), 1.2345678f);
    CHECK_EQ(db.lookup(core::Idstring("sun")), 3.0f);

    const auto names = db.list();
    CHECK_EQ(names.size(), size_t(4));
    if (names.size() == 4) {
        CHECK(names[0] == core::Idstring("none"));
        CHECK(names[1] == core::Idstring("streetlight"));
        CHECK(names[2] == core::Idstring("sun"));
        CHECK(names[3] == core::Idstring("bare"));
    }
}

TEST_CASE(lightintensitydb_scriptdata_defaults_match_xml) {
    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(cookedFixture()));

    CHECK_EQ(db.lookupSpecularMultiplier(core::Idstring("streetlight")), 0.5f);
    CHECK_EQ(db.lookupSpecularMultiplier(core::Idstring("sun")), 1.0f);
    // "bare" Р±РµР· value Рё Р±РµР· specular_multiplier -> 0.0 / 1.0, СЂРѕРІРЅРѕ РєР°Рє РІ XML-РІРµС‚РєРµ
    CHECK_EQ(db.lookup(core::Idstring("bare")), 0.0f);
    CHECK_EQ(db.lookupSpecularMultiplier(core::Idstring("bare")), 1.0f);
}

TEST_CASE(lightintensitydb_scriptdata_skips_foreign_and_nameless) {
    const float v = 9.0f;
    SDTable root;
    root.entries.emplace_back("1", sdIntensity("kept", &v, nullptr));
    root.entries.emplace_back("2", sdIntensity("", &v, nullptr));   // РЅРµС‚ name
    {
        SDTable other; other.meta = "channel";
        other.entries.emplace_back("name", sdStr("other"));
        other.entries.emplace_back("value", sdFloat(7.0f));
        auto ov = std::make_shared<ScriptDataValue>(); ov->v = other;
        root.entries.emplace_back("3", ov);
    }
    ScriptDataValue rv; rv.v = root;

    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(serializeScriptData(rv, ScriptDataWidth::Bits32)));
    CHECK_EQ(db.list().size(), size_t(1));
    CHECK_EQ(db.lookup(core::Idstring("kept")), 9.0f);
    CHECK_EQ(db.lookup(core::Idstring("other")), 0.0f);
}

TEST_CASE(lightintensitydb_scriptdata_string_value_is_parsed) {
    // РЎРєСЂРёРїС‚РґР°С‚Р° РјРѕР¶РµС‚ РґРµСЂР¶Р°С‚СЊ value СЃС‚СЂРѕРєРѕР№ вЂ” РѕСЂРёРіРёРЅР°Р» РІ Р»СЋР±РѕРј СЃР»СѓС‡Р°Рµ РіРѕРЅРёС‚ РµРіРѕ С‡РµСЂРµР· atof.
    SDTable inner; inner.meta = "intensity";
    inner.entries.emplace_back("name", sdStr("stringy"));
    inner.entries.emplace_back("value", sdStr("2.5"));
    auto flag = std::make_shared<ScriptDataValue>();
    flag->v = false;
    inner.entries.emplace_back("specular_multiplier", flag);
    auto iv = std::make_shared<ScriptDataValue>(); iv->v = inner;
    SDTable root; root.entries.emplace_back("1", iv);
    ScriptDataValue rv; rv.v = root;

    LightIntensityTable db(1.0f);
    CHECK(db.loadFromBuffer(serializeScriptData(rv, ScriptDataWidth::Bits32)));
    CHECK_EQ(db.lookup(core::Idstring("stringy")), 2.5f);
    CHECK_EQ(db.lookupSpecularMultiplier(core::Idstring("stringy")), 1.0f);
}

#endif
