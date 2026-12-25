#ifndef PETROLENGINE_UNITMOVERSPEC_HPP
#define PETROLENGINE_UNITMOVERSPEC_HPP

#include <cstdint>
#include <vector>

#include "core/XmlReader.hpp"

// One <mover> from a .unit file's <movers> block. Diesel builds these at unit load and
// activate_mover(id) selects one by name-Idstring; the definition struct mirrors the
// fields of a .unit file's <mover> element.
//
// Deliberately in the global namespace and in its own header: UnitExtensionSpec's neighbours in
// GameObject.hpp drag the whole render stack in, and this must stay compilable against core alone so the
// test binary can link it.
struct UnitMoverSpec {
    uint64_t nameHash = 0;             // Idstring("stand") / Idstring("duck")
    // size.x is the DIAMETER and size.z the FULL height — not half-extents. The player is
    // "60 60 165", i.e. radius 30, height 165.
    float radius = 0.f;
    float height = 0.f;
    float maxFloorAngle = 0.f;         // degrees; a floor steeper than this is a wall
    // Second floor-angle threshold in degrees (negative/zero disables).
    float maxHardFloorAngle = 0.f;
    float mass = 0.f;
    float pushForce = 0.f;
    float damping = 0.f;
    // Standing-state damping term. fps_mover.unit omits it; default follows the mover profile.
    float dampStanding = 15.f;
    float restitution = 0.f;
    // Absent attribute keeps the engine's MoverData default (1.0); fps_mover.unit declares 0.2.
    float uphillCost = 1.f;
    bool  highQuality = false;
};

// Parse a <movers> element. An invalid node yields an empty vector; a <mover> lacking `name` or
// `size` is skipped (see the header comment on those fields).
std::vector<UnitMoverSpec> parseUnitMovers(const core::xml::XmlNode& moversNode);

// The mover named by `nameHash`, or nullptr. This is activate_mover's lookup.
const UnitMoverSpec* findUnitMover(const std::vector<UnitMoverSpec>& specs, uint64_t nameHash);

#endif
