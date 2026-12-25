// Diesel ships the same tree twice: text XML in the 2.x bundles, cooked scriptdata in the 3.0
// crates. Our loaders were written against the XML form and silently gave up on the cooked one, so a
// `.unit` that arrived cooked produced a unit with ZERO extensions — `unit:base()` then answered nil
// and the first unguarded `unit:base().field` in Lua threw somewhere else entirely (the menu
// character vanished because the cosmetics pass died on it). makeScriptDataNode adapts scriptdata to
// the XmlNode interface so those loaders keep one parsing path.
//
// The mapping matches Diesel 3 (the scriptdata->Lua expansion):
// the table carries a "_meta" key holding the tag name, and everything else is generic key->value
// pairs. There is no separate "children" structure — hence the rule tested here: a table-valued
// entry is a child element, a scalar entry is an attribute.
#include "test_main.hpp"
#include "diesel/formats/ScriptDataXml.hpp"

#include <memory>
#include <string>
#include <vector>

using core::package::ScriptDataValue;
using core::package::SDTable;
using core::xml::makeScriptDataNode;
using core::xml::XmlNode;

namespace {
    std::shared_ptr<ScriptDataValue> str(const std::string& s) {
        auto v = std::make_shared<ScriptDataValue>();
        v->v = s;
        return v;
    }
    std::shared_ptr<ScriptDataValue> num(float f) {
        auto v = std::make_shared<ScriptDataValue>();
        v->v = f;
        return v;
    }
    std::shared_ptr<ScriptDataValue> boolean(bool b) {
        auto v = std::make_shared<ScriptDataValue>();
        v->v = b;
        return v;
    }
    // A cooked element: `_meta` plus ordered key->value pairs.
    std::shared_ptr<ScriptDataValue> table(
        const std::string& meta,
        std::vector<std::pair<std::string, std::shared_ptr<ScriptDataValue>>> entries) {
        SDTable t;
        t.meta = meta;
        t.entries = std::move(entries);
        auto v = std::make_shared<ScriptDataValue>();
        v->v = std::move(t);
        return v;
    }

    // Shaped like a real cooked .unit: children in the array part, attributes under string keys.
    std::shared_ptr<ScriptDataValue> makeUnitTree() {
        return table("unit", {
            {"slot", num(14.f)},
            {"1", table("object", {{"file", str("units/menu/criminal")}})},
            {"2", table("extensions", {
                {"1", table("extension", {{"name", str("base")},
                                          {"class", str("MenuArmourBase")}})},
                {"2", table("extension", {{"name", str("damage")},
                                          {"class", str("UnitDamage")}})},
            })},
        });
    }
} // namespace

TEST_CASE(scriptdataxml_meta_becomes_tag_name) {
    const XmlNode root = makeScriptDataNode(makeUnitTree());
    CHECK(root.valid());
    CHECK_EQ(root.name(), std::string("unit"));
}

TEST_CASE(scriptdataxml_scalar_entries_are_attributes) {
    const XmlNode root = makeScriptDataNode(makeUnitTree());
    CHECK(root.hasAttribute("slot"));
    // Whole numbers must not read back as "14.000000": Scene::spawnUnit parses slot with stol, and
    // anything comparing an attribute as a string would otherwise see a different value than the XML.
    CHECK_EQ(root.attribute("slot"), std::string("14"));
    CHECK(!root.hasAttribute("nope"));
    CHECK_EQ(root.attribute("nope"), std::string());
    CHECK(!root.attributeOpt("nope").has_value());
}

TEST_CASE(scriptdataxml_table_entries_are_children_not_attributes) {
    const XmlNode root = makeScriptDataNode(makeUnitTree());
    // A table-valued entry is an element, so it must NOT also answer as an attribute.
    CHECK(!root.hasAttribute("1"));
    CHECK(root.hasChild("object"));
    CHECK(root.hasChild("extensions"));
}

TEST_CASE(scriptdataxml_child_lookup_resolves_by_meta) {
    const XmlNode root = makeScriptDataNode(makeUnitTree());
    const XmlNode object = root.child("object");
    CHECK(object.valid());
    CHECK_EQ(object.attribute("file"), std::string("units/menu/criminal"));
}

TEST_CASE(scriptdataxml_iteration_visits_children_in_order_and_terminates) {
    const XmlNode root = makeScriptDataNode(makeUnitTree());
    std::vector<std::string> names;
    for (const auto& child : root) names.push_back(child.name());
    // Terminating at all is the point: XmlNode's end() is a null impl, so a nextSibling() that
    // returned an "invalid" node instead of nullptr would loop past the end forever.
    CHECK_EQ(names.size(), static_cast<size_t>(2));
    if (names.size() == 2) {
        CHECK_EQ(names[0], std::string("object"));
        CHECK_EQ(names[1], std::string("extensions"));
    }
}

TEST_CASE(scriptdataxml_walks_the_unit_extension_block) {
    // The exact traversal Scene::spawnUnit does, which is what regressed.
    const XmlNode root = makeScriptDataNode(makeUnitTree());
    const XmlNode ext = root.child("extensions");
    CHECK(ext.valid());

    std::vector<std::pair<std::string, std::string>> found;
    for (const auto& e : ext)
        if (e.name() == "extension")
            found.emplace_back(e.attribute("name"), e.attribute("class"));

    CHECK_EQ(found.size(), static_cast<size_t>(2));
    if (found.size() == 2) {
        CHECK_EQ(found[0].first, std::string("base"));
        CHECK_EQ(found[0].second, std::string("MenuArmourBase"));
        CHECK_EQ(found[1].first, std::string("damage"));
    }
}

TEST_CASE(scriptdataxml_child_name_falls_back_to_key_without_meta) {
    // Not every cooked table carries _meta; keep such a node addressable by the key it sat under
    // rather than letting it become nameless.
    const auto tree = table("root", {{"movers", table("", {{"1", table("mover", {})}})}});
    const XmlNode root = makeScriptDataNode(tree);
    CHECK(root.hasChild("movers"));
    CHECK(root.child("movers").valid());
}

TEST_CASE(scriptdataxml_bool_attribute_reads_as_xml_text) {
    const auto tree = table("root", {{"enabled", boolean(true)}, {"off", boolean(false)}});
    const XmlNode root = makeScriptDataNode(tree);
    CHECK_EQ(root.attribute("enabled"), std::string("true"));
    CHECK_EQ(root.attribute("off"), std::string("false"));
}

TEST_CASE(scriptdataxml_rejects_null_and_non_table_roots) {
    // Scene::spawnUnit falls back to this when the XML parse fails; a garbage buffer must yield an
    // invalid node so the caller reports "neither XML nor scriptdata" instead of spawning a unit
    // with no extensions and saying nothing.
    CHECK(!makeScriptDataNode(nullptr).valid());
    CHECK(!makeScriptDataNode(str("not a table")).valid());
}
