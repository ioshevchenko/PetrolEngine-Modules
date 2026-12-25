#ifndef PETROLENGINE_UNITDEPENDENCYSPEC_HPP
#define PETROLENGINE_UNITDEPENDENCYSPEC_HPP

#include <string>
#include <vector>

#include "core/XmlReader.hpp"

// One <depends_on> from a .unit file's <dependencies> block — a preload hint: whatever package
// loads this unit should also pull the named resource, so it is already in PackageManager by the
// time the unit's own effect/sound/animation first references it. The root parser resolves
// `dependencies` and `depends_on` as Idstring hashes; the resource KIND is the attribute
// name itself (effect, bnk, unit,
// physic_effect, gui, animation_state_machine, animation_def, material_config, font,
// sequence_manager) and its value is the path.
struct UnitDependency {
    std::string kind;   // "effect", "bnk", "unit", ...
    std::string path;
};

// Parse a <dependencies> element. An invalid node, or one with no recognised <depends_on>
// attribute, yields an empty vector.
std::vector<UnitDependency> parseUnitDependencies(const core::xml::XmlNode& dependenciesNode);

#endif
