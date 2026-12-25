#ifndef PETROLENGINE_TYPEREGISTRY_HPP
#define PETROLENGINE_TYPEREGISTRY_HPP

#pragma once
#include <sol/sol.hpp>
#include <string>

namespace scripting {
    template<typename T>
    void register_type(sol::state_view &lua, const std::string &name, auto &&... args) {
        lua.new_usertype<T>(name,
                            std::forward<decltype(args)>(args)...,
                            sol::property([name]() { return name; })
        );
    }
}


#endif
