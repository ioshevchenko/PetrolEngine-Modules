// Physic-effect resource parser/evaluator (World:play_physic_effect data path).
#include "test_main.hpp"
#include "diesel/formats/PhysicEffectResource.hpp"
#include "core/XmlReader.hpp"
#include "core/Math/Vector3.hpp"

#include <cmath>
#include <string>

using diesel::physics_effect::ActionKind;
using diesel::physics_effect::BindingTarget;
using diesel::physics_effect::EvalContext;
using core::math::Vector3;

namespace {
    std::span<const uint8_t> xmlBytes(const std::string& s) {
        return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    }
}

TEST_CASE(physic_effect_expression_evaluates_requested_push_formula) {
    const auto e = diesel::physics_effect::parsePhysicEffectExpr(
        "dir( target - source ) * ( clamp( 1 - ( len( target - source ) / param1 ), 0.3, 1 ) * param2 )");
    CHECK(e.valid);
    EvalContext c;
    c.source = {0.f, 0.f, 0.f};
    c.target = {0.f, 0.f, 500.f};
    c.params[0] = {1000.f, 1000.f, 1000.f}; // param1
    c.params[1] = {400.f, 400.f, 400.f};    // param2
    const Vector3 v = e.eval(c);
    CHECK(std::fabs(v.x) < 1e-3f);
    CHECK(std::fabs(v.y) < 1e-3f);
    CHECK(std::fabs(v.z - 200.f) < 1e-2f); // 0.5 falloff * 400, pointing at target

    // Zero-length direction must not produce NaN.
    c.target = c.source;
    const Vector3 z = e.eval(c);
    CHECK(std::isfinite(z.x) && std::isfinite(z.y) && std::isfinite(z.z));
}

TEST_CASE(physic_effect_xml_parses_shipped_shotgun_and_hub_resources) {
    const std::string shotgun =
        R"(<physic_effects>
            <push name="shotgun_hit_push" velocity="param1" mass="param2"/>
            <rot_accelerate name="shotgun_hit_rot_acc" acceleration="param3"/>
            <effect>
                <body action="shotgun_hit_push"/>
                <unit action="shotgun_hit_rot_acc" duration="param4"/>
            </effect>
        </physic_effects>)";
    const auto sres = diesel::physics_effect::parsePhysicEffectBytes(xmlBytes(shotgun), 0x1234, "shotgun");
    CHECK(sres.actions.size() == 2u);
    CHECK(sres.actions[0].kind == ActionKind::Push);
    CHECK(sres.actions[0].velocity.valid);
    CHECK(sres.actions[0].mass.valid);
    CHECK(sres.actions[1].kind == ActionKind::RotAccelerate);
    CHECK(sres.bindings.size() == 2u);
    CHECK(sres.bindings[0].target == BindingTarget::Body);
    CHECK(sres.bindings[0].actionIndex == 0);
    CHECK(sres.bindings[1].target == BindingTarget::Unit);
    CHECK(sres.bindings[1].actionIndex == 1);
    CHECK(sres.bindings[1].hasDuration);

    const std::string hub =
        R"(<physic_effects>
            <push name="hubelement_push" velocity="dir(target-source) * param2" at="target" mass="param3"/>
            <sphere name="hubelement_push_sphere" radius="param1" slots="11"/>
            <effect><world action="hubelement_push" shape="hubelement_push_sphere"/></effect>
        </physic_effects>)";
    const auto hres = diesel::physics_effect::parsePhysicEffectBytes(xmlBytes(hub));
    CHECK(hres.actions.size() == 1u);
    CHECK(hres.actions[0].hasAt);
    CHECK(hres.shapes.size() == 1u);
    CHECK(hres.shapes[0].slotMask == (1ull << 11));
    CHECK(hres.bindings.size() == 1u);
    CHECK(hres.bindings[0].target == BindingTarget::World);
    CHECK(hres.bindings[0].shapeIndex == 0);
}
