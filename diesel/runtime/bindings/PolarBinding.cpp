#include "PolarBinding.hpp"

#include "core/Math/Polar.hpp"
#include "core/Math/Vector3.hpp"

namespace scripting::bindings {
    void registerPolar(sol::state_view &lua) {
        // Polar used to be a plain Lua table with a metatable, defined in ScriptEngine's prelude.
        // Two things forced it to become a real type.
        //
        // First, the savefile: Polar is one of the six ObjRef payloads the format carries, so the
        // serializer has to recognise it. Against a table the only test available was sniffing the
        // metatable for a to_vector method — and any other table that happened to have one would
        // have been silently written out as twelve bytes, losing everything else it held.
        //
        // Second, Vector3:to_polar returned its own ad-hoc {r, pitch, spin} table, so a to_polar
        // result and a Polar(...) were different shapes: you could not call :to_vector() on the
        // former. Both are this one type now.
        //
        // The script-visible API is deliberately narrow, because that is all the game actually
        // uses: construction, the three fields read as PROPERTIES (sentrygunmovement reads
        // error_polar.pitch, every to_polar caller reads .spin), and :to_vector(). Note that this
        // is why spin/pitch are properties and not getter methods — `.spin` must yield a number.
        lua.new_usertype<core::math::Polar>(
            "Polar",
            sol::call_constructor, sol::factories(
                []() { return core::math::Polar(); },
                [](const float r) { return core::math::Polar(r, 0.f, 0.f); },
                [](const float r, const float pitch) { return core::math::Polar(r, pitch, 0.f); },
                [](const float r, const float pitch, const float spin) {
                    return core::math::Polar(r, pitch, spin);
                },
                [](const core::math::Polar &p) { return p; }
            ),

            "r", &core::math::Polar::r,
            "pitch", &core::math::Polar::pitch,
            "spin", &core::math::Polar::spin,

            "to_vector", &core::math::Polar::toVector,

            // radius() does not collide with the r property and the old Lua shape offered it, so
            // it stays. There is no spin()/pitch() method counterpart — those names are taken by
            // the properties, and no script calls them as methods.
            "radius", [](const core::math::Polar &p) { return p.r; },

            "with_radius", [](const core::math::Polar &p, const float r) {
                return core::math::Polar(r, p.pitch, p.spin);
            },
            "with_pitch", [](const core::math::Polar &p, const float pitch) {
                return core::math::Polar(p.r, pitch, p.spin);
            },
            "with_spin", [](const core::math::Polar &p, const float spin) {
                return core::math::Polar(p.r, p.pitch, spin);
            },

            "set_radius", [](core::math::Polar &p, const float r) -> core::math::Polar & {
                p.r = r;
                return p;
            },
            "set_pitch", [](core::math::Polar &p, const float pitch) -> core::math::Polar & {
                p.pitch = pitch;
                return p;
            },
            "set_spin", [](core::math::Polar &p, const float spin) -> core::math::Polar & {
                p.spin = spin;
                return p;
            },

            sol::meta_function::to_string, [](const core::math::Polar &p) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "Polar(%g, %g, %g)",
                              static_cast<double>(p.r),
                              static_cast<double>(p.pitch),
                              static_cast<double>(p.spin));
                return std::string(buf);
            },

            "type_name", sol::var("Polar")
        );
    }
}
