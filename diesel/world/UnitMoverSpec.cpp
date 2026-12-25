#include "UnitMoverSpec.hpp"

#include <cstdlib>
#include <string>

#include "core/Math/Hash64.hpp"

namespace {
    float floatAttr(const core::xml::XmlNode& n, const char* key, float fallback = 0.f) {
        const auto v = n.attributeOpt(key);
        if (!v || v->empty()) return fallback;
        try { return std::stof(*v); } catch (const std::exception&) { return fallback; }
    }

    bool boolAttr(const core::xml::XmlNode& n, const char* key) {
        const auto v = n.attributeOpt(key);
        return v && *v == "true";
    }

    // "60 60 165" -> three floats. Returns false unless all three parsed, which is what makes a
    // size-less <mover> get skipped instead of becoming a zero-radius capsule.
    bool vectorAttr(const core::xml::XmlNode& n, const char* key, float& x, float& y, float& z) {
        const auto v = n.attributeOpt(key);
        if (!v) return false;
        int count = 0;
        float out[3] = {0.f, 0.f, 0.f};
        const std::string& s = *v;
        for (size_t i = 0; i < s.size() && count < 3;) {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
            if (i >= s.size()) break;
            const size_t start = i;
            while (i < s.size() && s[i] != ' ' && s[i] != '\t') ++i;
            try { out[count++] = std::stof(s.substr(start, i - start)); }
            catch (const std::exception&) { return false; }
        }
        if (count != 3) return false;
        x = out[0]; y = out[1]; z = out[2];
        return true;
    }
}

std::vector<UnitMoverSpec> parseUnitMovers(const core::xml::XmlNode& moversNode) {
    std::vector<UnitMoverSpec> specs;
    if (!moversNode.valid()) return specs;

    for (const auto& node : moversNode) {
        if (node.name() != "mover") continue;
        const auto name = node.attributeOpt("name");
        if (!name || name->empty()) continue;

        float sx = 0.f, sy = 0.f, sz = 0.f;
        if (!vectorAttr(node, "size", sx, sy, sz)) continue;

        UnitMoverSpec spec;
        spec.nameHash = core::math::Hash64::hashString(*name, 0);
        spec.radius = sx * 0.5f;
        spec.height = sz;
        spec.maxFloorAngle     = floatAttr(node, "max_floor_angle");
        spec.maxHardFloorAngle = floatAttr(node, "max_hard_floor_angle");
        spec.mass              = floatAttr(node, "mass");
        spec.pushForce         = floatAttr(node, "push_force");
        spec.damping           = floatAttr(node, "damping");
        spec.dampStanding      = floatAttr(node, "damp_standing", 15.f);
        spec.restitution       = floatAttr(node, "restitution");
        spec.uphillCost        = floatAttr(node, "uphill_cost", 1.f);
        spec.highQuality       = boolAttr(node, "high_quality");
        // `jump_height` is present on every shipped <mover> but nothing reads it. The jump impulse
        // comes from Lua (PlayerStandard:_perform_jump -> set_velocity). Not parsing it is
        // deliberate, not an oversight.
        specs.push_back(spec);
    }
    return specs;
}

const UnitMoverSpec* findUnitMover(const std::vector<UnitMoverSpec>& specs, uint64_t nameHash) {
    for (const auto& s : specs)
        if (s.nameHash == nameHash) return &s;
    return nullptr;
}
