#include "ColorBinding.hpp"

#include "core/Color.hpp"

namespace scripting::bindings {
    void registerColor(sol::state_view &lua) {
        lua.new_usertype<core::Color>(
            "Color",
            sol::no_constructor,
            "with_red", &core::Color::with_red,
            "with_green", &core::Color::with_green,
            "with_blue", &core::Color::with_blue,
            "with_alpha", &core::Color::with_alpha,
            "r", &core::Color::r,
            "g", &core::Color::g,
            "b", &core::Color::b,
            "a", &core::Color::a,
            "red", &core::Color::r,
            "green", &core::Color::g,
            "blue", &core::Color::b,
            "alpha", &core::Color::a,
            "unpack", [](const core::Color& c) {
                return std::make_tuple(c.r, c.g, c.b, c.a);
            },
            sol::meta_function::division, &core::Color::operator/,
            sol::meta_function::multiplication, &core::Color::operator*,
            sol::meta_function::addition, &core::Color::operator+,
            "type_name", sol::var("Color")
        );

        sol::table color_table = lua.get<sol::table>("Color");

        // The named colors (Color.red / Color.white / …) are CLASS-level statics. They must NOT be
        // written as raw fields on the Color usertype table: sol keeps the channel accessors
        // ("red"/"green"/"blue") on that same table, so a raw `color_table["red"] = s_red` OVERWRITES
        // the "red" channel getter. After that an instance's `color.red` returned the static red
        // *Color* instead of the float, and `Color(1, c.red*x, c.green*x, c.blue*x)` (HUD :animate
        // callbacks — e.g. HUDBGBox_animate_bg_attention, fired every frame on the "put on mask"
        // objective) died with "no matching function ... specified types".
        //
        // Fix: put the statics on a SEPARATE table and hang it off the class table's metatable
        // __index. `Color.red` (a raw miss on the usertype table) then falls through to the static,
        // while an instance's `color.red` still resolves to the channel float via the usertype's own
        // member accessor. This mirrors the original engine, whose Color __index string-matches
        // red/green/blue/alpha to channel floats while the named colors live on the constructor
        // table. Verified against sol 3.5 (c.red -> float, Color.red -> Color, animate call OK).
        sol::table statics = lua.create_table();
        statics["black"]  = core::Color::s_black;
        statics["white"]  = core::Color::s_white;
        statics["red"]    = core::Color::s_red;
        statics["green"]  = core::Color::s_green;
        statics["blue"]   = core::Color::s_blue;
        statics["yellow"] = core::Color::s_yellow;
        statics["purple"] = core::Color::s_purple;

        sol::table color_mt = color_table[sol::metatable_key];
        color_mt["__index"] = statics;

        color_mt["__call"] = sol::overload(
            [](const sol::object &) {
                return core::Color();
            },
            [](const sol::object &, const float a, const float r, const float g, const float b) {
                return core::Color(r, g, b, a);
            },
            [](const sol::object &, const float r, const float g, const float b) {
                return core::Color(r, g, b);
            },
            [](const sol::object &, std::string_view s) {
                return core::Color(s.data());
            }
        );
    }
}
