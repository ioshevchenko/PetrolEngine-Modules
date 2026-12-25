#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/Math/Vector3.hpp"
#include "core/XmlReader.hpp"

namespace diesel::physics_effect {

// Expression values are always 3-component; scalars are replicated on all axes (native convention),
// so arithmetic is uniformly component-wise and scalar value is `.x`.
struct EvalContext {
    core::math::Vector3 params[5];
    core::math::Vector3 source;
    core::math::Vector3 target;
    core::math::Vector3 unitRight{1.f, 0.f, 0.f};
    core::math::Vector3 unitForward{0.f, 1.f, 0.f};
    core::math::Vector3 unitUp{0.f, 0.f, 1.f};
    core::math::Vector3 sourceRight{1.f, 0.f, 0.f};
    core::math::Vector3 sourceForward{0.f, 1.f, 0.f};
    core::math::Vector3 sourceUp{0.f, 0.f, 1.f};
    core::math::Vector3 velocity;
    float t = 0.f;
    float mass = 0.f;
    float volume = 0.f;
    float area = 0.f;
};

struct ExprNode {
    enum class Kind { Number, Var, Unary, Binary, Call };
    Kind kind = Kind::Number;
    float number = 0.f;
    std::string text;       // var/call name or operator
    std::vector<std::shared_ptr<const ExprNode>> args;
};

struct Expr {
    std::shared_ptr<const ExprNode> root;
    bool valid = false;
    [[nodiscard]] core::math::Vector3 eval(const EvalContext& ctx) const;
};

[[nodiscard]] Expr parsePhysicEffectExpr(const std::string& source);

enum class ActionKind { Push, Accelerate, RotAccelerate, Damp, Unknown };

struct ActionDef {
    ActionKind kind = ActionKind::Unknown;
    std::string name;
    uint64_t nameHash = 0;
    Expr velocity;
    Expr mass;
    Expr at;
    bool hasAt = false;
    Expr acceleration;
    Expr delay;
    bool hasDelay = false;
    Expr duration;
    bool hasDuration = false;
};

struct ShapeDef {
    std::string name;
    uint64_t nameHash = 0;
    Expr radius;                    // Scene binding sphere radius expression
    uint64_t slotMask = ~0ull;      // absent slots = all 64 bits
};

enum class BindingTarget { Unit, Body, World };

struct BindingDef {
    BindingTarget target = BindingTarget::Body;
    int actionIndex = -1;
    Expr duration;
    bool hasDuration = false;
    Expr delay;
    bool hasDelay = false;
    uint64_t bodyNameHash = 0;
    int shapeIndex = -1;
};

struct Resource {
    std::string name;
    uint64_t nameHash = 0;
    std::vector<ActionDef> actions;
    std::vector<ShapeDef> shapes;
    std::vector<BindingDef> bindings;
    Expr duration;
    bool hasDuration = false;
};

[[nodiscard]] Resource parsePhysicEffectXml(const core::xml::XmlNode& root,
                                            uint64_t nameHash = 0,
                                            std::string name = {});
[[nodiscard]] Resource parsePhysicEffectBytes(std::span<const uint8_t> bytes,
                                              uint64_t nameHash = 0,
                                              std::string name = {});

} // namespace diesel::physics_effect
