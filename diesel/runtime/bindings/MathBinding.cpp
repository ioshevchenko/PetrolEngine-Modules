#include "MathBinding.hpp"
#include "core/Math/Vector3.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>
#include <random>

namespace scripting::bindings {

    void registerMathExtensions(sol::state_view& lua) {
        sol::table math = lua["math"];

        // Diesel replaces Lua's trigonometry with DEGREE-based versions; every script in
        // core/ and lib/ assumes it — math.sin(t * 360) for a one-per-second pulse
        // (hudassaultcorner), math.sin(p * 180) for a 0->1->0 fade over p in [0,1]
        // (crimenetmanager), math.tan(fov / 2) with fov in degrees (securitycamera),
        // math.acos(dot) stored straight into a variable named `deg` (playerhand).
        // Leaving LuaJIT's radian versions in place silently misplaces everything that
        // positions by angle — most visibly the HUDHitDirection damage indicator, which
        // feeds a degree `spin` from Vector3:to_polar_with_reference into math.sin/cos.
        // math.rad/math.deg are NOT touched: they stay the standard converters, as
        // corescriptviewport's math.rad(camera:fov()) relies on.
        constexpr double DEG2RAD = 3.14159265358979323846 / 180.0;
        constexpr double RAD2DEG = 180.0 / 3.14159265358979323846;
        math["sin"]   = [](double d) { return std::sin(d * DEG2RAD); };
        math["cos"]   = [](double d) { return std::cos(d * DEG2RAD); };
        math["tan"]   = [](double d) { return std::tan(d * DEG2RAD); };
        math["asin"]  = [](double v) { return std::asin(v < -1.0 ? -1.0 : (v > 1.0 ? 1.0 : v)) * RAD2DEG; };
        math["acos"]  = [](double v) { return std::acos(v < -1.0 ? -1.0 : (v > 1.0 ? 1.0 : v)) * RAD2DEG; };
        math["atan"]  = [](double v) { return std::atan(v) * RAD2DEG; };
        math["atan2"] = [](double y, double x) { return std::atan2(y, x) * RAD2DEG; };

        // clamp(value, min, max)
        math["clamp"] = [](float v, float mn, float mx) -> float {
            if (v > mx) return mx;
            if (mn > v) return mn;
            return v;
        };

        // sign(value) -> -1, 0, or 1
        math["sign"] = [](float v) -> float {
            if (v > 0.f) return 1.f;
            if (v < 0.f) return -1.f;
            return 0.f;
        };

        // nice(value) -> bool: checks if number is finite and not NaN
        math["nice"] = [](sol::object obj, sol::this_state ts) -> bool {
            if (obj.is<float>() || obj.is<double>()) {
                double v = obj.as<double>();
                return std::isfinite(v) && !std::isnan(v);
            }
            if (obj.is<core::math::Vector3*>()) {
                auto* vec = obj.as<core::math::Vector3*>();
                return std::isfinite(vec->x) && !std::isnan(vec->x)
                    && std::isfinite(vec->y) && !std::isnan(vec->y)
                    && std::isfinite(vec->z) && !std::isnan(vec->z);
            }
            // For other types, return true (matches exe behavior)
            return true;
        };

        // round(value) -> floor(value + 0.5)
        math["round"] = [](float v) -> float {
            return std::floor(v + 0.5f);
        };

        // cryptrand() -> random float [0, 1)
        math["cryptrand"] = []() -> float {
            static std::random_device rd;
            static std::mt19937 gen(rd());
            static std::uniform_real_distribution<float> dist(0.0f, 1.0f);
            return dist(gen);
        };

        // Diesel patches math.random to also accept a table: math.random(t) -> a random 1-based
        // index in [1, #t]. Shipped Lua does `available_items[math.random(available_items)]`
        // (CopMovement:_equip_item copmovement.lua:2225, huskplayermovement.lua:5477,
        // copactionhurt.lua:1011). LuaJIT's stock math.random throws on a table. (), (n), (m,n)
        // keep stock semantics.
        math["random"] = [](sol::this_state ts, sol::variadic_args va) -> sol::object {
            sol::state_view lua(ts);
            static std::mt19937 gen{std::random_device{}()};
            if (va.size() == 0) {
                std::uniform_real_distribution<double> d(0.0, 1.0);
                return sol::make_object(lua, d(gen));
            }
            auto as_count = [](const sol::stack_object& o) -> long long {
                if (o.is<sol::table>())          return static_cast<long long>(o.as<sol::table>().size());
                if (o.get_type() == sol::type::number) return static_cast<long long>(o.as<double>());
                return 0;
            };
            if (va.size() == 1) {
                long long n = as_count(va[0]);
                if (n < 1) n = 1;
                std::uniform_int_distribution<long long> d(1, n);
                return sol::make_object(lua, d(gen));
            }
            long long lo = as_count(va[0]);
            long long hi = as_count(va[1]);
            if (lo > hi) std::swap(lo, hi);
            std::uniform_int_distribution<long long> d(lo, hi);
            return sol::make_object(lua, d(gen));
        };

        // format_float(value, precision) -> string
        math["format_float"] = [](float v, int precision) -> std::string {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.*f", precision, v);
            return buf;
        };

        math["string_is_good_vector"] = [](const std::string& s) -> bool {
            std::istringstream iss(s);
            float x, y, z;
            return static_cast<bool>(iss >> x >> y >> z);
        };

        math["string_to_vector"] = [](const std::string& s) -> core::math::Vector3 {
            std::istringstream iss(s);
            float x = 0, y = 0, z = 0;
            iss >> x >> y >> z;
            return core::math::Vector3(x, y, z);
        };

        // step(a, b, t) - vector interpolation step, simplified scalar version
        // Full version works with Vector3, but scalar fallback is safe for now
        // Diesel math.step(current, target, step): move `current` toward `target` by the
        // fixed magnitude `step`, clamped so it never overshoots. NOT a lerp — the 3rd arg
        // is the per-call distance (callers pass e.g. target*dt*speed, frequently > 1, which
        // a lerp would overshoot wildly), and equality with `target` must be reachable so
        // step-driven coroutines (e.g. CrimeNet marker expand) can detect completion.
        math["step"] = [](sol::object a, sol::object b, float t, sol::this_state ts) -> sol::object {
            sol::state_view l(ts);
            const float step = std::fabs(t);
            if (a.is<float>() || a.is<double>()) {
                float cur = a.as<float>();
                float tgt = b.as<float>();
                float result = cur;
                if (cur < tgt)      result = cur + step > tgt ? tgt : cur + step;
                else if (cur > tgt) result = cur - step < tgt ? tgt : cur - step;
                return sol::make_object(l, result);
            }
            if (a.is<core::math::Vector3*>() && b.is<core::math::Vector3*>()) {
                auto* cur = a.as<core::math::Vector3*>();
                auto* tgt = b.as<core::math::Vector3*>();
                const float dx = tgt->x - cur->x, dy = tgt->y - cur->y, dz = tgt->z - cur->z;
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dist <= step || dist == 0.f)
                    return sol::make_object(l, core::math::Vector3(tgt->x, tgt->y, tgt->z));
                const float s = step / dist;
                return sol::make_object(l, core::math::Vector3(cur->x + dx * s, cur->y + dy * s, cur->z + dz * s));
            }
            return sol::nil;
        };

        // distance_to_segment(point, seg_a, seg_b) -> number.
        // Distance from `point` to the SEGMENT a..b, not to the infinite line: the projection
        // parameter is clamped to the endpoints. CoreShapeManager tests it against a cylinder
        // radius and ShieldBase against the flash radius, so the clamping is load-bearing.
        math["distance_to_segment"] = [](const core::math::Vector3& p,
                                         const core::math::Vector3& a,
                                         const core::math::Vector3& b) -> float {
            const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
            const float len2 = dx * dx + dy * dy + dz * dz;
            const float px = p.x - a.x, py = p.y - a.y, pz = p.z - a.z;
            if (len2 == 0.f)  // degenerate segment: fall back to the distance to `a`
                return std::sqrt(px * px + py * py + pz * pz);
            const float t = (px * dx + py * dy + pz * dz) / len2;
            if (t <= 0.f)
                return std::sqrt(px * px + py * py + pz * pz);
            if (t >= 1.f) {
                const float qx = p.x - b.x, qy = p.y - b.y, qz = p.z - b.z;
                return std::sqrt(qx * qx + qy * qy + qz * qz);
            }
            const float rx = px - dx * t, ry = py - dy * t, rz = pz - dz * t;
            return std::sqrt(rx * rx + ry * ry + rz * rz);
        };

        // line_intersection(a1, a2, b1, b2) -> Vector3.
        // Two 3D lines almost never meet, so this returns the MIDPOINT of the closest-approach
        // segment between line a1..a2 and line b1..b2 — the lines are treated as infinite, only
        // their directions are taken from the point pairs. Returns Vector3(0,0,0) when they are
        // parallel (or when either pair is degenerate), which is what the original does too.
        math["line_intersection"] = [](const core::math::Vector3& a1, const core::math::Vector3& a2,
                                       const core::math::Vector3& b1, const core::math::Vector3& b2)
            -> core::math::Vector3 {
            auto norm = [](float x, float y, float z, float& ox, float& oy, float& oz) {
                const float len = std::sqrt(x * x + y * y + z * z);
                if (len < 1e-4f) { ox = oy = oz = 0.f; return; }
                const float inv = 1.f / len;
                ox = x * inv; oy = y * inv; oz = z * inv;
            };
            float ux, uy, uz, vx, vy, vz;
            norm(a2.x - a1.x, a2.y - a1.y, a2.z - a1.z, ux, uy, uz);
            norm(b2.x - b1.x, b2.y - b1.y, b2.z - b1.z, vx, vy, vz);

            const float c = vx * ux + vy * uy + vz * uz;
            const float denom = 1.f - c * c;
            if (denom == 0.f) return {0.f, 0.f, 0.f};

            const float wx = b1.x - a1.x, wy = b1.y - a1.y, wz = b1.z - a1.z;
            const float wu = wx * ux + wy * uy + wz * uz;   // dot(b1 - a1, u)
            const float wv = wx * vx + wy * vy + wz * vz;   // dot(b1 - a1, v)
            const float tb = (wu * c - wv) / denom;         // param along line b, from b1
            const float ta = wu + tb * c;                   // param along line a, from a1
            return {(a1.x + ux * ta + b1.x + vx * tb) * 0.5f,
                    (a1.y + uy * ta + b1.y + vy * tb) * 0.5f,
                    (a1.z + uz * ta + b1.z + vz * tb) * 0.5f};
        };

        // Not bound: math.random_rotation_x/y/z and is_inside_box/_cyl/_box_middle have zero
        // call sites across core/ and lib/. math.ceil and
        // math.mod need no binding either — LuaJIT already aliases mod to fmod (lib_math.c:200),
        // exactly as the original's registration does.

        // dot(a, b) -> number
        math["dot"] = [](const core::math::Vector3& a, const core::math::Vector3& b) -> float {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        };

        // cross(a, b) -> Vector3
        math["cross"] = [](const core::math::Vector3& a, const core::math::Vector3& b) -> core::math::Vector3 {
            return core::math::Vector3(
                a.y * b.z - a.z * b.y,
                a.z * b.x - a.x * b.z,
                a.x * b.y - a.y * b.x
            );
        };
    }
}
