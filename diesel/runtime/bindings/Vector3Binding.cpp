#include "Vector3Binding.hpp"

#include "core/Math/Vector3.hpp"
#include "core/Math/Polar.hpp"
#include "core/Math/Quaternion.hpp"
#include <cmath>
#include <cstdlib>

namespace scripting::bindings {
    void registerVector3(sol::state_view &lua) {
        lua.new_usertype<core::math::Vector3>(
            "Vector3",
            sol::call_constructor, sol::factories(
                []() { return core::math::Vector3(); },
                [](float x, float y, float z) { return core::math::Vector3(x, y, z); },
                [](float x, float y, float z, float w) { return core::math::Vector3(x, y, z); },
                [](float x, float y) { return core::math::Vector3(x, y, 0.0f); },
                [](float v) { return core::math::Vector3(v, v, v); },
                [](const core::math::Vector3 &v) { return v; }
            ),

            "x", &core::math::Vector3::x,
            "y", &core::math::Vector3::y,
            "z", &core::math::Vector3::z,

            "unpack", &core::math::Vector3::unpack,
            "normalize", &core::math::Vector3::normalize,
            "normalized", [](const core::math::Vector3 &v) {
                float len = v.length();
                if (len > 0.0f) return core::math::Vector3(v.x / len, v.y / len, v.z / len);
                return core::math::Vector3(0, 0, 0);
            },
            "rotate_with", &core::math::Vector3::rotateWith,
            "with_x", [](const core::math::Vector3 &v, float x) { return core::math::Vector3(x, v.y, v.z); },
            "with_y", [](const core::math::Vector3 &v, float y) { return core::math::Vector3(v.x, y, v.z); },
            "with_z", [](const core::math::Vector3 &v, float z) { return core::math::Vector3(v.x, v.y, z); },
            "is_zero", [](const core::math::Vector3 &v) { return v.x == 0.f && v.y == 0.f && v.z == 0.f; },
            sol::meta_function::division, [](const core::math::Vector3 &v, float s) {
                return core::math::Vector3(v.x / s, v.y / s, v.z / s);
            },
            // Tolerant +/-: missing instance/continent data (e.g. an absent instance's object
            // position) can pass a nil operand. Treat a non-Vector3 operand as zero rather than
            // throwing — a thrown sol::error from a metamethod escapes set_exception_handler and
            // surfaces as an opaque "C++ exception" that aborts world load.
            sol::meta_function::addition, [](const sol::object &a, const sol::object &b) -> core::math::Vector3 {
                core::math::Vector3 va = a.is<core::math::Vector3>() ? a.as<core::math::Vector3>() : core::math::Vector3();
                core::math::Vector3 vb = b.is<core::math::Vector3>() ? b.as<core::math::Vector3>() : core::math::Vector3();
                return va + vb;
            },
            sol::meta_function::subtraction, [](const sol::object &a, const sol::object &b) -> core::math::Vector3 {
                core::math::Vector3 va = a.is<core::math::Vector3>() ? a.as<core::math::Vector3>() : core::math::Vector3();
                core::math::Vector3 vb = b.is<core::math::Vector3>() ? b.as<core::math::Vector3>() : core::math::Vector3();
                return va - vb;
            },
            sol::meta_function::unary_minus, [](const core::math::Vector3 &v) {
                return -v;
            },
            sol::meta_function::multiplication, [](const sol::object &a, const sol::object &b) -> core::math::Vector3 {
                // Tolerant like +/-: accepts Vector3*number and number*Vector3 (either operand order),
                // and a nil/non-number scalar degrades to identity (×1) instead of crashing the getter.
                const bool aVec = a.is<core::math::Vector3>();
                const core::math::Vector3 v = aVec ? a.as<core::math::Vector3>()
                                                   : (b.is<core::math::Vector3>() ? b.as<core::math::Vector3>() : core::math::Vector3());
                const sol::object &scal = aVec ? b : a;
                const float s = scal.is<float>() ? scal.as<float>() : 1.0f;
                return v * s;
            },
            sol::meta_function::to_string, [](const core::math::Vector3 &v) {
                auto fmt = [](float f) -> std::string {
                    std::ostringstream oss;
                    oss << f;
                    std::string s = oss.str();
                    if (s.find('.') != std::string::npos) {
                        while (s.back() == '0') s.pop_back();
                        if (s.back() == '.') s.pop_back();
                    }
                    return s;
                };

                return "Vector3(" + fmt(v.x) + ", " + fmt(v.y) + ", " + fmt(v.z) + ")";
            },
            // Instance vector methods (Diesel Vector3:cross/dot/length/distance). The mvector3.*
            // table below holds the in-place STATIC forms (mvector3.cross(out,a,b)); these are the
            // returning INSTANCE forms that CoreMath.wire_set_midpoint (v:normalized():cross(...))
            // and other world math use.
            "cross", [](const core::math::Vector3 &a, const core::math::Vector3 &b) { return a.cross(b); },
            "dot", [](const core::math::Vector3 &a, const core::math::Vector3 &b) { return a.dot(b); },
            // Vector3:angle(other) -> angle between the two vectors in DEGREES (Diesel convention;
            // e.g. intimidate cone checks compare it against max_angle in degrees).
            "angle", [](const core::math::Vector3 &a, const core::math::Vector3 &b) -> float {
                const float la = a.length(), lb = b.length();
                if (la < 1e-8f || lb < 1e-8f) return 0.0f;
                float c = a.dot(b) / (la * lb);
                c = c < -1.0f ? -1.0f : (c > 1.0f ? 1.0f : c);
                return std::acos(c) * (180.0f / 3.14159265358979323846f);
            },
            "length", [](const core::math::Vector3 &v) { return v.length(); },
            // Vector3:spread(angle_deg): in-place instance form (copdamage.lua: `dir:spread(25)`,
            // then keeps using the mutated `dir`) of the same deflection mvector3.spread below does
            // — both just forward to core::math::Vector3::spread. A missing method here — only the
            // static mvector3.spread table entry existed — threw "attempt to call method 'spread'
            // (a nil value)" EVERY FRAME inside cop movement's update (copdamage.lua:3114, called
            // from the hit-reaction/aim-spread path), aborting that update before it ever reached
            // the animation calls further down the same chain — this is why hit cops showed no
            // animation at all, not just a wrong one.
            // Must return the (now-mutated) vector: CopDamage:_spawn_head_gadget does
            // `dir = dir:spread(25)`, reassigning dir to the call's return value — a void return
            // silently turned dir into nil, so the very next line (`dir * math.lerp(...)`) threw
            // "attempt to perform arithmetic on local 'dir'" inside push_at's velocity computation.
            "spread", [](core::math::Vector3 &v, float angleDeg) -> core::math::Vector3& { v.spread(angleDeg); return v; },
            "distance", [](const core::math::Vector3 &a, const core::math::Vector3 &b) {
                float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
                return std::sqrt(dx * dx + dy * dy + dz * dz);
            },
            // to_polar: {r=|v|, pitch=asin(z/r), spin=atan2(y,x)},
            // angles in degrees. Used e.g. by fpcameraplayerbase for camera spin/pitch.
            // The azimuth is measured from +X toward +Y — atan2(y,x), NOT atan2(x,y). It has to
            // be the exact inverse of Polar:to_vector (x=r*cos(pitch)*cos(spin),
            // y=r*cos(pitch)*sin(spin), z=r*sin(pitch)), because the camera round-trips through
            // exactly that pair: fpcameraplayerbase.lua:396 builds Polar(1, pitch, spin) from a
            // to_polar result and feeds to_vector() straight into mrotation.set_look_at — no
            // Rotation/yaw convention is involved, so a swapped atan2 mirrors the look direction.
            // Returns a real Polar, not a {r, pitch, spin} table. Field access reads the same
            // (.spin / .pitch / .r are properties on the usertype), but the result is now the same
            // type Polar(...) builds, so :to_vector() works on it — it did not before.
            "to_polar", [](const core::math::Vector3 &v) {
                return core::math::Polar::fromVector(v);
            },
            // to_polar_with_reference(reference, up): like to_polar, but the azimuth (spin) and
            // elevation (pitch) are measured in the orthonormal frame built from `reference`
            // (forward) and `up`, not the world axes. Diesel builds F=normalize(reference),
            // U'=normalize(up-(up·F)F), R=U'×F, expresses self in (R,F,U') and returns
            // {r, pitch=asin(su/r), spin=atan2(sr,sf)}. The original stores those angles in
            // RADIANS and its .spin/.pitch getters convert; we return DEGREES directly, exactly
            // as to_polar above does. HUDHitDirection uses .spin to aim the damage indicator
            // relative to the camera forward.
            "to_polar_with_reference", [](const core::math::Vector3 &self,
                                          const core::math::Vector3 &reference,
                                          const core::math::Vector3 &up) {
                return core::math::Polar::fromVectorWithReference(self, reference, up);
            },
            "type_name", sol::var("Vector3")
        );


        lua["mvector3"] = lua.create_table_with(
            "set", sol::overload(
                [](core::math::Vector3 &dst, const core::math::Vector3 &src) {
                    dst = src;
                },
                [](core::math::Vector3 &dst, float x, float y, float z) {
                    dst.x = x; dst.y = y; dst.z = z;
                }
            ),
            "set_static", [](core::math::Vector3 &dst, float x, float y, float z) {
                dst.x = x; dst.y = y; dst.z = z;
            },
            // Some state-entry teardown paths clear an optional temporary vector. sol2's
            // Vector3& extractor dereferences nil before it can raise a Lua error, turning a
            // missing optional value into a process AV. Invalid input is therefore a no-op.
            "set_zero", [](sol::object value) {
                if (!value.is<core::math::Vector3>()) return;
                auto& v = value.as<core::math::Vector3&>();
                v.x = 0; v.y = 0; v.z = 0;
            },
            "is_zero", [](const core::math::Vector3 &v) {
                return v.x == 0.f && v.y == 0.f && v.z == 0.f;
            },
            "set_x", [](core::math::Vector3 &v, float val) { v.x = val; },
            "set_y", [](core::math::Vector3 &v, float val) { v.y = val; },
            "set_z", [](core::math::Vector3 &v, float val) { v.z = val; },
            "x", [](const sol::stack_object &v) {
                //if (!v.is<core::math::Vector3>()) { throw sol::error("mvector3.x: argument must be a Vector3"); }
                return v.as<core::math::Vector3>().x;
            },
            "y", [](const sol::stack_object &v) {
                //if (!v.is<core::math::Vector3>()) { throw sol::error("mvector3.y: argument must be a Vector3"); }
                return v.as<core::math::Vector3>().y;
            },
            "z", [](const sol::stack_object &v) {
                //if (!v.is<core::math::Vector3>()) { throw sol::error("mvector3.z: argument must be a Vector3"); }
                return v.as<core::math::Vector3>().z;
            },
            "add", [](core::math::Vector3 &dst, const core::math::Vector3 &b) {
                dst.x += b.x; dst.y += b.y; dst.z += b.z;
            },
            "subtract", [](core::math::Vector3 &dst, const core::math::Vector3 &b) {
                dst.x -= b.x; dst.y -= b.y; dst.z -= b.z;
            },
            "multiply", sol::overload(
                [](core::math::Vector3 &dst, float s) {
                    dst.x *= s; dst.y *= s; dst.z *= s;
                },
                [](core::math::Vector3 &dst, const core::math::Vector3 &b) {
                    dst.x *= b.x; dst.y *= b.y; dst.z *= b.z;
                }
            ),
            "divide", [](core::math::Vector3 &dst, float s) {
                if (s != 0.0f) { dst.x /= s; dst.y /= s; dst.z /= s; }
            },
            "negate", [](core::math::Vector3 &v) {
                v.x = -v.x; v.y = -v.y; v.z = -v.z;
            },
            "normalize", [](core::math::Vector3 &v) -> float {
                float len = v.length();
                if (len > 0.0f) {
                    v.x /= len; v.y /= len; v.z /= len;
                }
                return len;
            },
            // mvector3.set_length(v, len): rescale v in-place to the given length, keeping direction
            // (used by player movement to clamp walk velocity).
            "set_length", [](core::math::Vector3 &v, float len) {
                float l = v.length();
                if (l > 0.0f) { float s = len / l; v.x *= s; v.y *= s; v.z *= s; }
            },
            "scale", [](core::math::Vector3 &v, float s) {
                v.x *= s; v.y *= s; v.z *= s;
            },
            "copy", sol::overload(
                [](core::math::Vector3 &dst, const core::math::Vector3 &src) {
                    dst = src;
                },
                [](const core::math::Vector3 &src) -> core::math::Vector3 {
                    return src;
                }
            ),
            "lerp", [](core::math::Vector3 &dst, const core::math::Vector3 &a, const core::math::Vector3 &b, float t) {
                dst.x = a.x + (b.x - a.x) * t;
                dst.y = a.y + (b.y - a.y) * t;
                dst.z = a.z + (b.z - a.z) * t;
            },
            // CopActionWalk samples shortcut padding curves through the three in-place
            // forms below: out,p1,p4,t (linear), out,p1,p2,p4,t (quadratic), and
            // out,p1,p2,p3,p4,t (cubic). The missing table entry aborted TeamAI
            // movement and can affect CivilianActionWalk, which inherits that action.
            "bezier", sol::overload(
                [](core::math::Vector3 &out, const core::math::Vector3 &p1,
                   const core::math::Vector3 &p2, float t) {
                    out.x = p1.x + (p2.x - p1.x) * t;
                    out.y = p1.y + (p2.y - p1.y) * t;
                    out.z = p1.z + (p2.z - p1.z) * t;
                },
                [](core::math::Vector3 &out, const core::math::Vector3 &p1,
                   const core::math::Vector3 &p2, const core::math::Vector3 &p3, float t) {
                    const float u = 1.f - t;
                    out.x = u * u * p1.x + 2.f * u * t * p2.x + t * t * p3.x;
                    out.y = u * u * p1.y + 2.f * u * t * p2.y + t * t * p3.y;
                    out.z = u * u * p1.z + 2.f * u * t * p2.z + t * t * p3.z;
                },
                [](core::math::Vector3 &out, const core::math::Vector3 &p1,
                   const core::math::Vector3 &p2, const core::math::Vector3 &p3,
                   const core::math::Vector3 &p4, float t) {
                    const float u = 1.f - t;
                    const float uu = u * u, tt = t * t;
                    out.x = uu * u * p1.x + 3.f * uu * t * p2.x + 3.f * u * tt * p3.x + tt * t * p4.x;
                    out.y = uu * u * p1.y + 3.f * uu * t * p2.y + 3.f * u * tt * p3.y + tt * t * p4.y;
                    out.z = uu * u * p1.z + 3.f * uu * t * p2.z + 3.f * u * tt * p3.z + tt * t * p4.z;
                }
            ),
            // mvector3.cross(out, a, b): in-place static form (used as mvector3.cross(res, a, b)).
            // The returning instance form Vector3:cross(other) is on the usertype above.
            "cross", [](core::math::Vector3 &dst, const core::math::Vector3 &a, const core::math::Vector3 &b) {
                dst = a.cross(b);
            },
            "dot", [](const core::math::Vector3 &a, const core::math::Vector3 &b) {
                return a.dot(b);
            },
            "distance", [](const core::math::Vector3 &a, const core::math::Vector3 &b) {
                float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
                return std::sqrt(dx*dx + dy*dy + dz*dz);
            },
            "distance_sq", [](const core::math::Vector3 &a, const core::math::Vector3 &b) {
                float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
                return dx*dx + dy*dy + dz*dz;
            },
            // mvector3.angle(a, b) -> angle between the two vectors in DEGREES. A query, not an
            // in-place form: it takes two vectors and returns acos(...) * 180/pi.
            // PlayerStandard:_can_run_directional calls it, so a missing entry made every run
            // attempt throw "attempt to call field 'angle' (a nil value)".
            "angle", [](const core::math::Vector3 &a, const core::math::Vector3 &b) -> float {
                const float la = a.length(), lb = b.length();
                if (la < 1e-8f || lb < 1e-8f) return 0.0f;
                float c = a.dot(b) / (la * lb);
                c = c < -1.0f ? -1.0f : (c > 1.0f ? 1.0f : c);
                return std::acos(c) * (180.0f / 3.14159265358979323846f);
            },
            "length", [](const core::math::Vector3 &v) {
                return v.length();
            },
            "length_sq", [](const core::math::Vector3 &v) {
                return v.x*v.x + v.y*v.y + v.z*v.z;
            },
            "rotate_with", [](core::math::Vector3 &v, const core::math::Quaternion &q) {
                v = v.rotateWith(q);
            },
            // mvector3.spread(v, angle_deg): in-place, randomly deflects v off its own direction by
            // up to `angle_deg` (weapon accuracy cones, bullet-hit-effect normal randomization —
            // gameplaycentralmanager.lua:_play_bullet_hit, npcraycastweaponbase.lua, playermanager.lua
            // all call it as an upvalue captured at file load, so a missing entry throws "attempt to
            // call upvalue 'mvec3_spread' (a nil value)" the first time any of those paths run).
            // Same deflection as the Vector3:spread instance method above — both forward to
            // core::math::Vector3::spread.
            // Must return the (now-mutated) vector: CopDamage:_spawn_head_gadget does
            // `dir = dir:spread(25)`, reassigning dir to the call's return value — a void return
            // silently turned dir into nil, so the very next line (`dir * math.lerp(...)`) threw
            // "attempt to perform arithmetic on local 'dir'" inside push_at's velocity computation.
            "spread", [](core::math::Vector3 &v, float angleDeg) -> core::math::Vector3& { v.spread(angleDeg); return v; },
            "equal", [](const core::math::Vector3 &a, const core::math::Vector3 &b) {
                return a.x == b.x && a.y == b.y && a.z == b.z;
            },
            "not_equal", [](const core::math::Vector3 &a, const core::math::Vector3 &b) {
                return a.x != b.x || a.y != b.y || a.z != b.z;
            },
            // mvector3.step(result, from, to, amount): move `from` toward `to` by at most `amount`
            // (a vector move-toward), writing into `result`. Diesel's contract is 4-arg — used all
            // over movement (accelerate velocity toward target: mvector3.step(vel, last_vel, want, a*dt))
            // and smoothing. The previous 2-arg length-clamp form matched no caller, so every
            // mvector3.step call silently no-op'd `result` — leaving PlayerStandard's achieved_walk_vel
            // at zero, which is why WASD produced no movement despite a valid move_dir.
            "step", [](core::math::Vector3 &dst, const core::math::Vector3 &from,
                       const core::math::Vector3 &to, float amount) {
                const core::math::Vector3 d(to.x - from.x, to.y - from.y, to.z - from.z);
                const float len = d.length();
                if (len <= amount || len == 0.0f) {
                    dst = to;
                } else {
                    const float s = amount / len;
                    dst.x = from.x + d.x * s;
                    dst.y = from.y + d.y * s;
                    dst.z = from.z + d.z * s;
                }
            },
            // mvector3.direction(out, from, to) -> DISTANCE. Like the rest of this table it is an
            // in-place form: it writes the normalized from->to direction into `out` and returns the
            // distance as a number. Callers rely on the return being numeric —
            // EnemyManager:chk_any_unit_in_slotmask_visible does
            // `local distance = mvec3_dir(tmp, cam_pos, com[i]); if distance < 300 then`.
            // Semantics: out = to - from, normalized when |out| >= 1e-4 and zeroed otherwise,
            // with the length returned.
            "direction", [](core::math::Vector3 &out, const core::math::Vector3 &from,
                            const core::math::Vector3 &to) -> float {
                out.x = to.x - from.x;
                out.y = to.y - from.y;
                out.z = to.z - from.z;
                const float len = out.length();
                if (len >= 1e-4f) {
                    const float inv = 1.0f / len;
                    out.x *= inv; out.y *= inv; out.z *= inv;
                } else {
                    out.x = 0.0f; out.y = 0.0f; out.z = 0.0f;
                }
                return len;
            },
            // mvector3.random_orthogonal(out[, ref]): writes a random unit vector perpendicular to
            // `ref` (or to `out`'s own current value when called with one argument — the shooting
            // code does `mvec3_set(spread_pos, target_vec); mvec3_rand_orth(spread_pos)`, reusing
            // spread_pos as both the reference direction and the output) into `out`. Used to build
            // the weapon-spread cone: a random point on the disc perpendicular to the aim direction,
            // scaled by spread and offset from the target (copactionshoot.lua, copactionhurt.lua).
            // Missing entirely threw "attempt to call upvalue 'mvec3_rand_orth' (a nil value)" the
            // first time any cop actually fired.
            "random_orthogonal", [](core::math::Vector3 &out, sol::variadic_args va) {
                const core::math::Vector3 ref = (va.size() > 0 && va[0].is<core::math::Vector3>())
                    ? va[0].as<core::math::Vector3>() : out;
                const core::math::Vector3 arbitrary = (std::abs(ref.x) < 0.9f)
                    ? core::math::Vector3(1.f, 0.f, 0.f) : core::math::Vector3(0.f, 1.f, 0.f);
                const core::math::Vector3 u = ref.cross(arbitrary).normalize();
                const core::math::Vector3 v = ref.cross(u).normalize();
                const float theta = (static_cast<float>(std::rand()) / RAND_MAX)
                    * 2.0f * 3.14159265358979323846f;
                const float c = std::cos(theta), s = std::sin(theta);
                out.x = u.x * c + v.x * s;
                out.y = u.y * c + v.y * s;
                out.z = u.z * c + v.z * s;
            }
        );
    }
}
