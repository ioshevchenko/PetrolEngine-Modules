// <movers> parsing. The numbers here are the REAL ones, copied verbatim from
// from_diesel/units/payday2/characters/fps_mover/fps_mover.unit вЂ” all 14 mover-declaring units in
// the extracted corpus carry byte-identical values, so this one sample is the whole game.
// size.x is the DIAMETER and size.z the FULL height.
#include "test_main.hpp"
#ifdef PETROL_ENABLE_DIESEL
#include "diesel/world/UnitMoverSpec.hpp"
#endif
#include "world/PhysicsBodyReference.hpp"
#include "core/XmlReader.hpp"
#include "core/Math/Hash64.hpp"

#include "core/Idstring.hpp"
#include "diesel/world/DieselCharacterMover.hpp"

#include <cmath>
#include <string>

#ifdef PETROL_ENABLE_DIESEL
namespace {
    bool nearf(float a, float b, float eps = 0.001f) { return std::fabs(a - b) <= eps; }

    // Parse an XML document and hand back the <movers> node's specs.
    std::vector<UnitMoverSpec> parseDoc(const std::string& xml) {
        const auto reader = core::xml::createXmlReader();
        const std::span data(reinterpret_cast<const uint8_t*>(xml.data()), xml.size());
        if (!reader->loadBuffer(data)) return {};
        return parseUnitMovers(reader->root().child("movers"));
    }

    const char* kFpsMover = R"(<unit type="dynamic" slot="1">
  <movers>
    <mover name="stand" jump_height="0.75" size="60 60 165" push_force="0.0005"
           max_floor_angle="70" max_hard_floor_angle="80" high_quality="true"
           mass="80" damping="1" restitution="0" uphill_cost="0.2"/>
    <mover name="duck" size="60 60 80" jump_height="0.75" push_force="0.0005"
           max_floor_angle="70" max_hard_floor_angle="80" high_quality="true"
           mass="80" damping="1" restitution="0" uphill_cost="0"/>
  </movers>
</unit>)";
}
#endif

TEST_CASE(physics_body_collision_object_is_also_its_reference) {
    const std::string xml = R"(<body name="mover_blocker" keyframed="true">
        <object name="c_mover_blocker" collision_type="box"/>
    </body>)";
    const auto reader = core::xml::createXmlReader();
    CHECK(reader->loadBuffer(std::span(reinterpret_cast<const uint8_t*>(xml.data()), xml.size())));
    CHECK_EQ(world::physicsBodyReferenceName(reader->root()), std::string("c_mover_blocker"));
}

TEST_CASE(physics_body_reference_is_first_object_in_authored_order) {
    const std::string xml = R"(<body><object name="a_body"/>
        <object name="c_body" collision_type="box"/><object name="later_locator"/>
    </body>)";
    const auto reader = core::xml::createXmlReader();
    CHECK(reader->loadBuffer(std::span(reinterpret_cast<const uint8_t*>(xml.data()), xml.size())));
    CHECK_EQ(world::physicsBodyReferenceName(reader->root()), std::string("a_body"));
}

#ifdef PETROL_ENABLE_DIESEL
TEST_CASE(unit_movers_parse_the_players_real_capsule) {
    const auto specs = parseDoc(kFpsMover);
    CHECK_EQ(specs.size(), size_t(2));
    if (specs.size() != 2) return;

    const UnitMoverSpec& stand = specs[0];
    CHECK_EQ(stand.nameHash, core::math::Hash64::hashString("stand", 0));
    CHECK(nearf(stand.radius, 30.f));          // size.x 60 is a DIAMETER
    CHECK(nearf(stand.height, 165.f));         // size.z is the FULL height
    CHECK(nearf(stand.maxFloorAngle, 70.f));
    CHECK(nearf(stand.maxHardFloorAngle, 80.f));
    CHECK(nearf(stand.mass, 80.f));
    CHECK(nearf(stand.damping, 1.f));
    CHECK(nearf(stand.restitution, 0.f));
    CHECK(nearf(stand.uphillCost, 0.2f));
    CHECK(stand.highQuality);

    const UnitMoverSpec& duck = specs[1];
    CHECK_EQ(duck.nameHash, core::math::Hash64::hashString("duck", 0));
    CHECK(nearf(duck.radius, 30.f));
    CHECK(nearf(duck.height, 80.f));           // the only difference between the two
    CHECK(nearf(duck.uphillCost, 0.f));
}

// activate_mover(MOVER_STAND/MOVER_DUCK) looks a mover up by name-Idstring in the unit's table.
// That lookup is this function.
TEST_CASE(unit_movers_are_found_by_name_hash) {
    const auto specs = parseDoc(kFpsMover);
    const UnitMoverSpec* duck = findUnitMover(specs, core::math::Hash64::hashString("duck", 0));
    CHECK(duck != nullptr);
    if (duck) CHECK(nearf(duck->height, 80.f));

    // `prone` is commented out in every shipped file вЂ” asking for it must answer "no such mover"
    // rather than silently handing back the first one.
    CHECK(findUnitMover(specs, core::math::Hash64::hashString("prone", 0)) == nullptr);
}

// The parser hashes with Hash64::hashString while activate_mover looks up with
// Idstring::raw_hash (Lua hands it a MOVER_STAND Idstring). If those two ever disagree the lookup
// silently finds nothing and every character falls back to the default capsule вЂ” a bug that would
// look like "the crouch does nothing". Pin the equivalence here rather than discover it in-game.
TEST_CASE(unit_mover_name_hash_matches_idstring) {
    CHECK_EQ(core::math::Hash64::hashString("stand", 0), core::Idstring("stand").raw_hash());
    CHECK_EQ(core::math::Hash64::hashString("duck", 0), core::Idstring("duck").raw_hash());
}

// A <mover> with no name has nothing to be activated by, and one with no size has no capsule.
// Both are skipped rather than admitted with zeros вЂ” a zero-radius capsule falls through the world.
TEST_CASE(unit_movers_skip_incomplete_entries) {
    const auto specs = parseDoc(R"(<unit>
  <movers>
    <mover size="60 60 165"/>
    <mover name="nosize" max_floor_angle="70"/>
    <mover name="ok" size="60 60 165"/>
  </movers>
</unit>)");
    CHECK_EQ(specs.size(), size_t(1));
    if (specs.size() == 1) CHECK_EQ(specs[0].nameHash, core::math::Hash64::hashString("ok", 0));
}

// A <mover> that declares no max_floor_angle is a live hazard, and the hazard is silent.
// UnitMoverSpec leaves the field at 0 (which is also what floatAttr returns for a malformed value),
// CharacterMover stores the angle as a COSINE, and cos(0) = 1.0 вЂ” a "walkable" test of
// abs(normal.z) >= 1.0 that nothing in a real level passes. Applied unconditionally, such a spec
// leaves the character unable to stand on anything and he falls through the world. The fix guards
// the APPLICATION site (WorldBinding's activate_mover applyShape: `if (spec->maxFloorAngle > 0)`)
// rather than the parser, so the spec stays a lossless record of what the file said.
//
// COVERAGE NOTE, honestly stated: applyShape itself is NOT exercised here. It lives in the
// scripting module, needs sol2 + a Lua state + a spawned GameObject, and the test binary links only Core
// and Physics (the Task 4 ledger entry records activate_mover as having no automated coverage at
// all). What this pins is the two halves the guard sits between вЂ” that the spec really does come
// back as 0, and that a mover left alone really does keep cos 70 rather than the fatal 1.0 вЂ” plus
// the guard's own predicate. If the binding ever drops the guard, this test will not catch it.
TEST_CASE(unit_mover_without_max_floor_angle_leaves_the_mover_default) {
    const auto specs = parseDoc(R"(<unit>
  <movers>
    <mover name="stand" size="60 60 165"/>
  </movers>
</unit>)");
    CHECK_EQ(specs.size(), size_t(1));
    if (specs.size() != 1) return;
    CHECK(nearf(specs[0].maxFloorAngle, 0.f));      // the precondition: nothing was said

    DieselCharacterMover mv;
    const float defaultWalkable = mv.walkableNormalZ();
    CHECK(nearf(defaultWalkable, 0.342f, 0.002f));  // cos 70, the player's

    mv.setSize(specs[0].radius, specs[0].height);
    if (specs[0].maxFloorAngle > 0.f) mv.setMaxFloorAngle(specs[0].maxFloorAngle);

    CHECK(nearf(mv.walkableNormalZ(), defaultWalkable));
    CHECK(!nearf(mv.walkableNormalZ(), 1.f, 0.1f));  // NOT cos(0): that is the fall-through-the-world value
    CHECK(nearf(mv.height(), 165.f));                // the rest of the spec still applied
}

// Most units declare no movers at all (40 <mover> elements across 26029 files). An absent or empty
// block is normal, not an error.
TEST_CASE(unit_movers_absent_block_is_empty) {
    CHECK(parseDoc(R"(<unit slot="1"><object file="x"/></unit>)").empty());
    CHECK(parseUnitMovers(core::xml::XmlNode()).empty());
}
#endif

