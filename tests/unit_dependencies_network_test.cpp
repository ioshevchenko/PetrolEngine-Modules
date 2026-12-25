// <dependencies>/<depends_on> and <network> parsing.
// Samples below are copied verbatim from the extracted corpus
// (from_diesel/are_prop_office_lamp_ceiling.unit, are_prop_security_button.unit and the
// npc_criminal_*_husk network declarations).
#include "test_main.hpp"
#ifdef PETROL_ENABLE_DIESEL
#include "diesel/world/UnitDependencySpec.hpp"
#include "diesel/world/UnitNetworkSpec.hpp"
#endif
#include "core/XmlReader.hpp"

#include <string>
#include <string_view>

#ifdef PETROL_ENABLE_DIESEL
namespace {
    std::vector<UnitDependency> parseDeps(const std::string& xml) {
        const auto reader = core::xml::createXmlReader();
        const std::span data(reinterpret_cast<const uint8_t*>(xml.data()), xml.size());
        if (!reader->loadBuffer(data)) return {};
        return parseUnitDependencies(reader->root().child("dependencies"));
    }

    std::optional<UnitNetworkSpec> parseNet(const std::string& xml) {
        const auto reader = core::xml::createXmlReader();
        const std::span data(reinterpret_cast<const uint8_t*>(xml.data()), xml.size());
        if (!reader->loadBuffer(data)) return std::nullopt;
        return parseUnitNetwork(reader->root().child("network"));
    }
}

TEST_CASE(unit_dependencies_parse_each_depends_on_as_kind_and_path) {
    const auto deps = parseDeps(R"(<unit>
  <dependencies>
    <depends_on effect="effects/payday2/particles/window/storefront_window_small" />
    <depends_on effect="effects/particles/dest/sparks_lamp_dest" />
    <depends_on bnk="soundbanks/regular_sfx" />
  </dependencies>
</unit>)");
    CHECK_EQ(deps.size(), size_t(3));
    if (deps.size() != 3) return;
    CHECK_EQ(deps[0].kind, std::string("effect"));
    CHECK_EQ(deps[0].path, std::string("effects/payday2/particles/window/storefront_window_small"));
    CHECK_EQ(deps[1].kind, std::string("effect"));
    CHECK_EQ(deps[2].kind, std::string("bnk"));
    CHECK_EQ(deps[2].path, std::string("soundbanks/regular_sfx"));
}

TEST_CASE(unit_dependencies_cover_every_kind_seen_in_the_corpus) {
    const auto deps = parseDeps(R"(<unit>
  <dependencies>
    <depends_on unit="units/payday2/some_other_unit" />
    <depends_on physic_effect="physics/some_effect" />
    <depends_on gui="guis/some_gui" />
    <depends_on animation_state_machine="anims/some_machine" />
    <depends_on animation_def="anims/some_def" />
    <depends_on material_config="units/some_material_config" />
    <depends_on font="fonts/some_font" />
    <depends_on sequence_manager="sequences/some_seq" />
  </dependencies>
</unit>)");
    CHECK_EQ(deps.size(), size_t(8));
}

TEST_CASE(unit_dependencies_absent_block_is_empty) {
    CHECK(parseDeps(R"(<unit><object file="x"/></unit>)").empty());
    CHECK(parseUnitDependencies(core::xml::XmlNode()).empty());
}

TEST_CASE(unit_network_parses_sync_only) {
    const auto net = parseNet(R"(<unit><network sync="spawn"/></unit>)");
    CHECK(net.has_value());
    if (!net) return;
    CHECK_EQ(net->sync, std::string("spawn"));
    CHECK(net->remoteUnit.empty());
    // Absent sync_position/sync_rotation means "sync normally" — true, not false.
    CHECK(net->syncPosition);
    CHECK(net->syncRotation);
}

TEST_CASE(unit_network_parses_remote_unit_husk_with_sync_disabled) {
    const auto net = parseNet(R"(<unit><network sync="client"
        remote_unit="units/payday2/characters/npc_criminal_female_1/player_criminal_female_1_husk"
        sync_rotation="false" sync_position="false"/></unit>)");
    CHECK(net.has_value());
    if (!net) return;
    CHECK_EQ(net->sync, std::string("client"));
    CHECK_EQ(net->remoteUnit,
             std::string("units/payday2/characters/npc_criminal_female_1/player_criminal_female_1_husk"));
    CHECK(!net->syncPosition);
    CHECK(!net->syncRotation);
}

TEST_CASE(unit_network_absent_block_is_nullopt) {
    CHECK(!parseNet(R"(<unit><object file="x"/></unit>)").has_value());
    CHECK(!parseUnitNetwork(core::xml::XmlNode()).has_value());
}

// PackageManager:unit_data(name):network_sync() — WorldDefinition:make_unit asks it on a CLIENT
// before spawning a level static: anything other than "none"/"client" is left for the host to
// network-spawn. Answered from the .unit's own <network sync>, read straight from the file because
// the unit has not been spawned yet. No <network> block = "none" (enum 0).
TEST_CASE(unit_network_sync_mode_reads_the_unit_file) {
    const std::string xml = R"(<unit type="are" slot="1"><network sync="spawn"/></unit>)";
    const auto spec = parseUnitNetworkFromUnitFile(
        std::span(reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
    CHECK_EQ(unitNetworkSyncMode(spec), std::string("spawn"));
}

TEST_CASE(unit_network_sync_mode_defaults_to_none) {
    const std::string xml = R"(<unit type="are" slot="1"><object file="x"/></unit>)";
    const auto spec = parseUnitNetworkFromUnitFile(
        std::span(reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
    CHECK_EQ(unitNetworkSyncMode(spec), std::string("none"));
    CHECK_EQ(unitNetworkSyncMode(std::nullopt), std::string("none"));
}

#endif
TEST_CASE(parse_xml_or_binary_keeps_text_nodes_alive) {
    const std::string xml = "\xEF\xBB\xBF \n<unit><network sync='client' /></unit>";
    const std::span data(reinterpret_cast<const uint8_t*>(xml.data()), xml.size());
    const auto node = core::xml::parseXmlOrBinary(data).child("network");
    CHECK(node.valid());
    CHECK_EQ(node.attribute("sync"), std::string("client"));
}

TEST_CASE(parse_xml_or_binary_only_decodes_binary_with_a_registered_decoder) {
    using namespace core::xml;
    const auto previous = registerBinaryXmlDecoder(nullptr);
    constexpr uint8_t binary[] = {0, 1, 2};
    CHECK(!parseXmlOrBinary(binary).valid());

    registerBinaryXmlDecoder([](std::span<const uint8_t> data) -> XmlNode {
        CHECK_EQ(data.size(), size_t(3));
        constexpr std::string_view xml = "<decoded/>";
        return parseXmlOrBinary({reinterpret_cast<const uint8_t*>(xml.data()), xml.size()});
    });
    bool decodedBinary = false;
    CHECK_EQ(parseXmlOrBinary(binary, &decodedBinary).name(), std::string("decoded"));
    CHECK(decodedBinary);
    const std::string malformed = " <broken>";
    CHECK(!parseXmlOrBinary({reinterpret_cast<const uint8_t*>(malformed.data()), malformed.size()},
                            &decodedBinary).valid());
    CHECK(!decodedBinary);
    registerBinaryXmlDecoder(previous);
}
