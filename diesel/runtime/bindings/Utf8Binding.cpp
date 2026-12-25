#include "Utf8Binding.hpp"
#include "core/Utf8.h"
#include <algorithm>

namespace scripting::bindings {
    void registerUtf8(sol::state_view& lua) {
        lua["utf8"] = lua.create_table_with(
            "len", [](const std::string& s) { return core::Utf8::len(s); },
            "to_upper", [](const std::string& s) { return core::Utf8::toUpper(s); },
            "to_lower", [](const std::string& s) { return core::Utf8::toLower(s); },
            "characters", [](const std::string& s, sol::this_state L) {
                sol::state_view lua(L);
                sol::table result = lua.create_table();
                auto chars = core::Utf8::characters(s);  // возвращает std::vector<std::string>
                for (size_t i = 0; i < chars.size(); ++i) {
                    result[i + 1] = chars[i];  // индексы в Lua с 1
                }
                return result;
            },
            "sub", [](const std::string& s, int i, sol::optional<int> j) {
                return core::Utf8::sub(s, i, j.value_or(static_cast<int>(s.size())));
            },
            "reverse", [](const std::string& s) { std::string r = s; std::reverse(r.begin(), r.end()); return r; },
            "from_latin1", [](const std::string& s) { return s; },
            "byte", [](const std::string& str, int start, int end, sol::this_state L) {
                sol::state_view lua(L);
                sol::table result = lua.create_table();

                std::vector<int> codes = core::Utf8::byte(str, start, end);
                int index = 1;
                for (int code : codes) {
                    result[index++] = code;
                }
                return result;
            },
            "char", [](sol::variadic_args va) -> std::string {
                std::string result;
                for (auto v : va) {
                    uint32_t cp = v.as<uint32_t>();
                    if (cp < 0x80) {
                        result += static_cast<char>(cp);
                    } else if (cp < 0x800) {
                        result += static_cast<char>(0xC0 | (cp >> 6));
                        result += static_cast<char>(0x80 | (cp & 0x3F));
                    } else if (cp < 0x10000) {
                        result += static_cast<char>(0xE0 | (cp >> 12));
                        result += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                        result += static_cast<char>(0x80 | (cp & 0x3F));
                    } else if (cp < 0x110000) {
                        result += static_cast<char>(0xF0 | (cp >> 18));
                        result += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
                        result += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                        result += static_cast<char>(0x80 | (cp & 0x3F));
                    }
                }
                return result;
            }
        );
    }
}
