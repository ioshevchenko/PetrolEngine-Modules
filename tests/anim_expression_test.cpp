// Diesel animation expression engine (spec S9): precedence, vec3 values, the
// comparison/logic quirks, built-ins and the shipped-data shapes (`test(calibrate==N,1,0)`, "0,01").
#include "test_main.hpp"
#include "render/AnimExpression.hpp"
#include "render/Animation.hpp"
#include "core/Math/Hash64.hpp"

#include <cmath>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>

using core::math::Hash64;
using render::AnimExpression;

namespace {

uint64_t H(const char* s) { return Hash64::hashString(s, 0); }
std::unordered_map<uint64_t, float> vars() {
    return {{H("calibrate"), 2.f}, {H("sand"), 0.25f}, {H("a"), 3.f}, {H("b"), 0.f}};
}
float ev(const char* e) { return AnimExpression::compile(e).eval(vars()); }
bool near(float a, float b, float eps = 1e-5f) { return std::fabs(a - b) <= eps; }

} // namespace

TEST_CASE(animexpr_spec_vectors_arithmetic_and_logic) {
    CHECK_EQ(ev("test(calibrate==2, 1, 0)"), 1.f);
    CHECK_EQ(ev("test(calibrate==3, 1, 0)"), 0.f);
    CHECK(near(ev("1 - sand"), 0.75f));
    CHECK_EQ(ev("2 + 3 * 4"), 14.f);
    CHECK_EQ(ev("10 - 4 - 3"), 3.f);
    CHECK_EQ(ev("8 / 2 / 2"), 2.f);
    CHECK_EQ(ev("-a * 2"), -6.f);
    CHECK_EQ(ev("2 * -a"), -6.f);
    CHECK_EQ(ev("a / b"), 0.f);
    CHECK_EQ(ev("a > 2 && b"), 0.f);
    CHECK_EQ(ev("a > 2 or b"), 1.f);
    CHECK_EQ(ev("!b + 1"), 2.f);
    CHECK_EQ(ev("1 < 2 == 1"), 1.f);
    CHECK_EQ(ev("0,01"), 1.f);
    CHECK_EQ(ev("calibrate==2"), 1.f);
    CHECK_EQ(ev("calibrate<>2"), 0.f);
    CHECK_EQ(ev("a != 3"), 0.f);
    CHECK_EQ(ev("not b"), 1.f);
    CHECK_EQ(ev("a >= 3 and a <= 3"), 1.f);
}

TEST_CASE(animexpr_spec_vectors_functions) {
    CHECK_EQ(ev("clamp(-5, 0, 1)"), -5.f);
    CHECK_EQ(ev("clamp(5, 0, 1)"), 1.f);
    CHECK_EQ(ev("range(0.5, 0, 1, 0)"), 1.f);
    CHECK_EQ(ev("range(2, 0, 1, 0)"), 0.f);
    CHECK(near(ev("range(1.5, 0, 1, 1)"), 0.5f));
    CHECK(near(ev("range(-0.25, 0, 1, 1)"), 0.75f));
    CHECK_EQ(ev("abs(-2)"), 2.f);
    CHECK(near(ev("sin(pi)"), -0.0043f, 1e-4f));   // pi = 3.1459265 (Diesel's typo)
    CHECK(near(ev("cos(0)"), 1.f));
    CHECK_EQ(ev("x(vector(7, 8, 9))"), 7.f);
    CHECK_EQ(ev("y(vector(7, 8, 9))"), 8.f);
    CHECK_EQ(ev("z(vector(7, 8, 9))"), 9.f);
    CHECK_EQ(ev("length(vector(3, 4, 0))"), 5.f);
    CHECK_EQ(ev("len(vector(0, 0, 2))"), 2.f);
    CHECK_EQ(ev("dot(X, Y)"), 0.f);
    CHECK_EQ(ev("z(cross(X, Y))"), 1.f);
    CHECK_EQ(ev("x(normal(vector(0, 5, 0)))"), 0.f);
    CHECK_EQ(ev("y(dir(vector(0, 5, 0)))"), 1.f);
    CHECK_EQ(ev("y(normal(vector(0, 0.00001, 0)))"), 0.f);   // |v| < 1e-4 -> zero
    CHECK_EQ(ev("x(X * 3 + Y)"), 3.f);                        // per-component vec3 arithmetic
}

TEST_CASE(animexpr_nan_unknown_ident_and_number_rules) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::unordered_map<uint64_t, float> p{{H("n"), nan}};
    for (const char* e : {"n < 1", "n <= 1", "n > 1", "n >= 1"})
        CHECK_EQ(AnimExpression::compile(e).eval(p), 1.f);   // NaN: all four ordering ops give 1
    CHECK_EQ(AnimExpression::compile("n == n").eval(p), 0.f);

    CHECK_EQ(ev(".5"), 5.f);          // '.' dropped, then 5
    CHECK_EQ(ev("1.2.3"), 1.2f);      // atof prefix
    CHECK(near(ev("1e1"), 10.f));
    CHECK(near(ev("2e-1 + 0"), 0.2f));
    CHECK_EQ(ev("a and -b"), 0.f);    // `-` after an identifier is binary: (a and) - b -> underflow -> 0
    CHECK_EQ(ev(""), 0.f);
    CHECK_EQ(ev("1 +"), 0.f);         // malformed program (Diesel UB) -> 0

    // With a declared-name set an unknown identifier is dropped from the token stream.
    const std::unordered_set<uint64_t> declared{H("a")};
    CHECK_EQ(AnimExpression::compile("1 + undefined_name", &declared).eval(vars()), 0.f);   // `1 +` underflow
    CHECK_EQ(AnimExpression::compile("undefined_name 7", &declared).eval(vars()), 7.f);
    CHECK_EQ(AnimExpression::compile("a * 2", &declared).eval(vars()), 6.f);
    // Without one it is a live variable reading 0 (PetrolEngine compat).
    CHECK_EQ(ev("1 + undefined_name"), 1.f);
    // A declared name hides the function of the same name.
    const std::unordered_set<uint64_t> declX{H("x")};
    CHECK_EQ(AnimExpression::compile("x + 1", &declX).eval({{H("x"), 4.f}}), 5.f);
}

TEST_CASE(animexpr_constant_folding_speed_and_rnd) {
    CHECK(AnimExpression::compile("2 + 3 * pi").isConstant());
    CHECK(!AnimExpression::compile("a + 1").isConstant());
    CHECK(!AnimExpression::compile("rnd()").isConstant());
    CHECK(!AnimExpression::compile("speed").isConstant());
    CHECK_EQ(AnimExpression::compile("speed * 2").eval({}, 1.5f), 3.f);
    CHECK_EQ(AnimExpression::compile("speed").eval({}), 1.f);

    const AnimExpression r = AnimExpression::compile("rnd()");
    bool varied = false;
    float first = r.eval({});
    for (int i = 0; i < 20; ++i) {
        const float v = r.eval({});
        CHECK(v >= 0.f && v < 1.f);
        if (v != first) varied = true;
    }
    CHECK(varied);
    // rnd steps the shared animation LCG.
    render::animLcgState() = 12345u;
    const float expect = static_cast<float>(1664525u * 12345u + 1013904223u) * 2.3283064e-10f;
    CHECK_EQ(r.eval({}), expect);
}

TEST_CASE(animexpr_eval_weight_wrapper_is_cached_and_compatible) {
    const auto p = vars();
    CHECK(near(render::evalWeightExpr("1 - sand", p), 0.75f));
    CHECK(near(render::evalWeightExpr("1 - sand", p), 0.75f));
    CHECK_EQ(render::evalWeightExpr("", p), 0.f);
    CHECK_EQ(render::evalWeightExpr("missing * 2", p), 0.f);
    CHECK(near(render::evalWeightExpr("a * (1-sand) * (1)", p), 2.25f));
}

TEST_CASE(animexpr_absent_variable_reads_its_registered_default) {
    const std::unordered_set<uint64_t> declared{H("d"), H("e")};
    const std::unordered_map<uint64_t, float> defaults{{H("d"), 3.f}};
    const AnimExpression p = AnimExpression::compile("d * 2", &declared);
    CHECK_EQ(p.eval({}, 1.f, &defaults), 6.f);                    // absent -> registered default
    CHECK_EQ(p.eval({{H("d"), 5.f}}, 1.f, &defaults), 10.f);      // live value wins
    CHECK_EQ(AnimExpression::compile("e + 1", &declared).eval({}, 1.f, &defaults), 1.f);   // no default -> 0
}
