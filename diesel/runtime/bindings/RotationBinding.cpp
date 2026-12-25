#include "RotationBinding.hpp"

#include "core/Math/Quaternion.hpp"

#include <numbers>

namespace scripting::bindings {
    namespace {
        core::math::Quaternion rotationFromAxisDegrees(const core::math::Vector3& axis, float degrees) {
            return core::math::Quaternion(axis, degrees * (std::numbers::pi_v<float> / 180.f));
        }
    }

    void registerRotation(sol::state_view &lua) {
        lua.new_usertype<core::math::Quaternion>(
            "Rotation",
            sol::constructors<
                core::math::Quaternion(),
                core::math::Quaternion(float, float, float),
                core::math::Quaternion(core::math::Vector3, core::math::Vector3, core::math::Vector3),
                core::math::Quaternion(core::math::Vector3, float)
            >(),

            "yaw", &core::math::Quaternion::yaw,
            "pitch", &core::math::Quaternion::pitch,
            "roll", &core::math::Quaternion::roll,

            "x", &core::math::Quaternion::xAxis,
            "y", &core::math::Quaternion::yAxis,
            "z", &core::math::Quaternion::zAxis,

            "inverse", &core::math::Quaternion::inverse,
            "normalize", &core::math::Quaternion::normalized,
            "slerp", &core::math::Quaternion::slerp,
            "rotate", &core::math::Quaternion::rotate,

            // Rotation:look_at(dir[, up]) / (from, to, up). Called statically with ':' so the
            // Rotation table arrives as self — collect only the Vector3 args and ignore a non-Vector3
            // self. (Registering the static overloads directly left Rotation.look_at unreachable as
            // a method.) Used by CoreMath.wire_set_midpoint: Rotation:look_at(dir:normalized(), UP).
            "look_at", [](sol::variadic_args va) -> core::math::Quaternion {
                core::math::Vector3 v[3];
                int n = 0;
                for (auto a : va)
                    if (n < 3 && a.is<core::math::Vector3>()) v[n++] = a.as<core::math::Vector3>();
                if (n >= 3) return core::math::Quaternion::lookAt2(v[0], v[1], v[2]);
                if (n == 2) return core::math::Quaternion::lookAt(v[0], v[1]);
                if (n == 1) return core::math::Quaternion::lookAt(v[0]);
                return core::math::Quaternion();
            },

            "rotation_difference", &core::math::Quaternion::rotationDifference,
            "identity", &core::math::Quaternion::identity,
            "vector_rotation", &core::math::Quaternion::vectorRotation,

            sol::meta_function::multiplication, sol::overload(
                static_cast<core::math::Quaternion(core::math::Quaternion::*)(const core::math::Quaternion &) const>(&
                    core::math::Quaternion::operator*),
                static_cast<core::math::Vector3(core::math::Quaternion::*)(const core::math::Vector3 &) const>(&
                    core::math::Quaternion::operator*),
                static_cast<core::math::Quaternion(core::math::Quaternion::*)(float) const>(&
                    core::math::Quaternion::operator*)
            ),
            sol::meta_function::equal_to, &core::math::Quaternion::operator==,
            sol::meta_function::to_string, &core::math::Quaternion::toString,
            "type_name", sol::var("Rotation")
        );

        sol::table table = lua["Rotation"];

        // Rotation:look_at(at, up) — STATIC constructor (CoreMath.wire_set_midpoint:
        // Rotation:look_at(dir:normalized(), math.UP)). It must live on the Rotation TABLE itself:
        // sol usertype methods sit in the instance metatable and aren't reachable via Rotation:xxx().
        table["look_at"] = [](const sol::object&, const core::math::Vector3& dir,
                              sol::optional<core::math::Vector3> up) {
            return core::math::Quaternion::lookAt(dir, up.value_or(core::math::Vector3(0, 0, 1)));
        };

        // Make the Rotation TYPE table callable as a constructor (Rotation(x,y,z,w), Rotation(dir,up),
        // Rotation(yaw,pitch), ...). Add __call to the usertype's EXISTING metatable rather than
        // replacing it: replacing dropped __index/__newindex, which made the statics put on the table
        // (e.g. Rotation:look_at, used by CoreMath.wire_set_midpoint) unreachable (nil).
        sol::table mt = table[sol::metatable_key];

        mt["__call"] = sol::overload(
            [](const sol::object &, const float x, const float y, const float z, const float w) {
                return core::math::Quaternion(x, y, z, w);
            },
            [](const sol::object &, const float x, const float y, const float z) {
                return core::math::Quaternion(x, y, z);
            },
            [](const sol::object &, const core::math::Vector3& xAxis, const core::math::Vector3& yAxis,
               const core::math::Vector3& zAxis) {
                // Rotation(x, y, z) from three basis axis vectors (e.g. ladder.lua: Rotation(w_dir, up, normal)).
                return core::math::Quaternion(xAxis, yAxis, zAxis);
            },
            [](const sol::object &, const core::math::Vector3& dir, const core::math::Vector3& up) {
                return core::math::Quaternion::lookAt(dir, up);
            },
            [](const sol::object &, const core::math::Vector3& axis, const float degrees) {
                return rotationFromAxisDegrees(axis, degrees);
            },
            [](const sol::object &, const float yaw, const float pitch) {
                return core::math::Quaternion(yaw, pitch, 0.0f);
            },
            [](const sol::object &, const float yaw) {
                return core::math::Quaternion(yaw, 0.0f, 0.0f);
            },
            [](const sol::object &) {
                return core::math::Quaternion();
            }
        );
    }

    void registerMRotation(sol::state_view &lua) {
        sol::table mr = lua.create_named_table("mrotation");

        mr["set_zero"] = [](core::math::Quaternion& rot) {
            rot = core::math::Quaternion::identity();
        };

        // Taken variadically for the same reason as set_look_at below: a strictly-typed lambda
        // throws sol's "no matching function call" the moment one caller passes an int where a
        // float is expected (copactionhurt.lua:_upd_hurt does exactly this with literal 0s for
        // pitch/roll), and that exception aborts the whole cop-hurt update mid-frame. Coerce
        // what converts, leave the rotation untouched otherwise.
        mr["set_yaw_pitch_roll"] = [](core::math::Quaternion& rot, sol::variadic_args va) {
            if (va.size() < 3) return;
            float v[3];
            for (int i = 0; i < 3; ++i) {
                if (va[i].is<float>())       v[i] = va[i].as<float>();
                else if (va[i].is<int>())    v[i] = static_cast<float>(va[i].as<int>());
                else return;
            }
            rot = core::math::Quaternion::fromEuler(v[0], v[1], v[2]);
        };

        mr["set_axis_angle"] = [](core::math::Quaternion& rot, const core::math::Vector3& axis, float degrees) {
            rot = rotationFromAxisDegrees(axis, degrees);
        };

        // set_look_at(rot, dir, up) and set_look_at(rot, from, to, up). Taken variadically rather
        // than as sol::overload: a call whose arguments do not match any overload exactly throws
        // ("no matching function call"), and that killed the whole bullet-impact path mid-shot.
        // Anything unrecognised leaves the rotation untouched instead of aborting the caller.
        mr["set_look_at"] = [](core::math::Quaternion& rot, sol::variadic_args va) {
            const auto vec = [](const sol::object& o) -> const core::math::Vector3* {
                return o.is<core::math::Vector3>() ? &o.as<const core::math::Vector3&>() : nullptr;
            };
            if (va.size() >= 3) {
                const auto *a = vec(va[0]), *b = vec(va[1]), *c = vec(va[2]);
                if (a && b && c) { rot = core::math::Quaternion::lookAt2(*a, *b, *c); return; }
            }
            if (va.size() >= 2) {
                const auto *d = vec(va[0]), *u = vec(va[1]);
                if (d && u) rot = core::math::Quaternion::lookAt(*d, *u);
            }
        };

        mr["rotation_difference"] = [](core::math::Quaternion& result, const core::math::Quaternion& from, const core::math::Quaternion& to) {
            result = core::math::Quaternion::rotationDifference(from, to);
        };

        mr["multiply"] = [](core::math::Quaternion& rot, const core::math::Quaternion& other) {
            rot = rot * other;
        };

        mr["slerp"] = [](core::math::Quaternion& result, const core::math::Quaternion& from, const core::math::Quaternion& to, float t) {
            result = from.slerp(to, t);
        };

        mr["copy"] = [](core::math::Quaternion& dest, const core::math::Quaternion& src) {
            dest = src;
        };

        // mrotation.equal/not_equal: used by deployable bags (_check_body) to detect when a
        // physics body's rotation changed; exact component comparison like mvector3.equal.
        mr["equal"] = [](const core::math::Quaternion& a, const core::math::Quaternion& b) {
            return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
        };
        mr["not_equal"] = [](const core::math::Quaternion& a, const core::math::Quaternion& b) {
            return a.x != b.x || a.y != b.y || a.z != b.z || a.w != b.w;
        };

        mr["inverse"] = [](core::math::Quaternion& result, const core::math::Quaternion& rot) {
            result = rot.inverse();
        };

        mr["normalize"] = [](core::math::Quaternion& rot) {
            rot = rot.normalized();
        };

        mr["yaw"] = [](const core::math::Quaternion& rot) { return rot.yaw(); };
        mr["pitch"] = [](const core::math::Quaternion& rot) { return rot.pitch(); };
        mr["roll"] = [](const core::math::Quaternion& rot) { return rot.roll(); };

        // Diesel mrotation.x/y/z(rot [, out]): with an out-vector, writes the axis into it
        // in-place (mrotation.y(rot, mvec) — the common camera form); without, returns it.
        mr["x"] = sol::overload(
            [](const core::math::Quaternion& rot) { return rot.xAxis(); },
            [](const core::math::Quaternion& rot, core::math::Vector3& out) { out = rot.xAxis(); }
        );
        mr["y"] = sol::overload(
            [](const core::math::Quaternion& rot) { return rot.yAxis(); },
            [](const core::math::Quaternion& rot, core::math::Vector3& out) { out = rot.yAxis(); }
        );
        mr["z"] = sol::overload(
            [](const core::math::Quaternion& rot) { return rot.zAxis(); },
            [](const core::math::Quaternion& rot, core::math::Vector3& out) { out = rot.zAxis(); }
        );

        // mrotation.set_xyz(rot, x_axis, y_axis, z_axis): build the rotation from its three
        // orthonormal basis axes. Used by coremath.math_obj_to_light_rotation; without it the
        // WeaponLaser/Laser init aborts before self._light is created, and the follow-up
        // _check_state crashes on nil every update.
        mr["set_xyz"] = [](core::math::Quaternion& rot, const core::math::Vector3& xAxis,
                           const core::math::Vector3& yAxis, const core::math::Vector3& zAxis) {
            rot = core::math::Quaternion(xAxis, yAxis, zAxis);
        };
    }
}
