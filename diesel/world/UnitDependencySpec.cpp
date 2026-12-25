#include "UnitDependencySpec.hpp"

namespace {
    // The full kind set attested in the corpus (<depends_on> attribute table). Each
    // <depends_on> carries exactly one of these as its attribute.
    constexpr const char* kKinds[] = {
        "effect", "bnk", "unit", "physic_effect", "gui", "animation_state_machine",
        "animation_def", "material_config", "font", "sequence_manager",
    };
}

std::vector<UnitDependency> parseUnitDependencies(const core::xml::XmlNode& dependenciesNode) {
    std::vector<UnitDependency> deps;
    if (!dependenciesNode.valid()) return deps;

    for (const auto& node : dependenciesNode) {
        if (node.name() != "depends_on") continue;
        for (const char* kind : kKinds) {
            if (const auto v = node.attributeOpt(kind); v.has_value()) {
                deps.push_back({kind, *v});
                break;
            }
        }
    }
    return deps;
}
