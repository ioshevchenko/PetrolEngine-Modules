#include "ScriptDataBridge.hpp"
#include "diesel/formats/ScriptDataWriter.hpp"   // scriptDataKeyIsNumeric
#include <memory>

namespace scripting {
    using namespace core::package;

    static std::shared_ptr<ScriptDataValue> solValue(const sol::object& o) {
        auto v = std::make_shared<ScriptDataValue>();
        switch (o.get_type()) {
            case sol::type::boolean: v->v = o.as<bool>(); break;
            case sol::type::number:  v->v = o.as<float>(); break;
            case sol::type::string:  v->v = o.as<std::string>(); break;
            case sol::type::table:   *v = solToScriptData(o.as<sol::table>()); break;
            default:                 v->v = nullptr; break;
        }
        return v;
    }

    ScriptDataValue solToScriptData(const sol::table& t) {
        SDTable out;
        // Deterministic order: integer keys ascending first (ipairs), then the rest by insertion.
        for (auto& kv : t) {
            std::string key;
            if (kv.first.get_type() == sol::type::number) {
                double d = kv.first.as<double>();
                key = (d == (long long)d) ? std::to_string((long long)d) : std::to_string(d);
            } else if (kv.first.get_type() == sol::type::string) {
                key = kv.first.as<std::string>();
            } else continue;
            out.entries.emplace_back(std::move(key), solValue(kv.second));
        }
        ScriptDataValue v; v.v = std::move(out); return v;
    }

    sol::table scriptDataToSol(const ScriptDataValue& v, sol::state_view lua) {
        sol::table t = lua.create_table();
        if (!std::holds_alternative<SDTable>(v.v)) return t;
        for (const auto& e : std::get<SDTable>(v.v).entries) {
            const auto& val = e.second->v;
            // numeric key -> integer index; else string key (shared rule with the writer's keyItem)
            bool numeric = scriptDataKeyIsNumeric(e.first);
            auto set = [&](auto key) {
                if (std::holds_alternative<bool>(val)) t[key] = std::get<bool>(val);
                else if (std::holds_alternative<float>(val)) t[key] = std::get<float>(val);
                else if (std::holds_alternative<std::string>(val)) t[key] = std::get<std::string>(val);
                else if (std::holds_alternative<SDTable>(val)) t[key] = scriptDataToSol(*e.second, lua);
                else t[key] = sol::nil;
            };
            if (numeric) set(std::stoll(e.first)); else set(e.first);
        }
        return t;
    }
}
