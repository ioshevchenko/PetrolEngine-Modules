#include "IdstringBinding.hpp"

#include "core/Idstring.hpp"

namespace scripting::bindings {
    void registerIdstring(sol::state_view& lua) {
        lua.new_usertype<core::Idstring>("Idstring",
            sol::constructors<core::Idstring(std::string)>(),
            // :key() -> hash-derived, so equal Idstrings key identically (see Idstring::key).
            "key", &core::Idstring::key,
            // :s() -> the source string form (Diesel Idstring:s()), e.g. unit:name():s().
            "s", &core::Idstring::s,
            "t", &core::Idstring::tostring,
            "__tostring", &core::Idstring::tostring,
            "id", &core::Idstring::id,
            sol::meta_function::equal_to, &core::Idstring::operator==,
            "type_name", sol::var("Idstring")
        );

        sol::table idstring_table = lua["Idstring"];
        sol::table mt = lua.create_table();

        mt["__call"] = sol::overload(
            // Idstring(x): a string builds a hashed id; nil or any other value yields the empty
            // Idstring (Diesel tolerates Idstring(nil)). This matters because outfit/weapon asset
            // loading does `name = Idstring(lookup())`, and a nil name would later crash
            // dynamicresourcemanager:_get_resource_key (name:key()) when the outfit is unloaded —
            // which aborts ingamewaitingforplayers:at_enter and hangs the heist on a black screen.
            [](const sol::object& /*self*/, sol::object arg) -> core::Idstring {
                if (arg.is<std::string>())        return core::Idstring(arg.as<std::string>());
                if (arg.is<core::Idstring>())     return arg.as<core::Idstring>();
                return core::Idstring();
            },
            [](const sol::object& /*self*/) {
                return core::Idstring();
            }
        );

        idstring_table[sol::metatable_key] = mt;
    }
}
