#ifndef PETROLENGINE_SCRIPTDATAPARSER_HPP
#define PETROLENGINE_SCRIPTDATAPARSER_HPP

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace core::package {

    // Diesel scriptdata header width: 2.x (32-bit) vs 3.0 (64-bit). The reader auto-detects;
    // the writer must be told which to emit (an output can't be sniffed).
    enum class ScriptDataWidth { Bits32, Bits64 };

    // C++ представление ScriptData узла.
    // Variant: nil, bool, float, string, uint64 (idstring), vector, quaternion, table.
    struct ScriptDataValue;

    struct SDVector { float x, y, z; };
    struct SDQuaternion { float x, y, z, w; };

    // Таблица: упорядоченные пары (ключ → значение) + опциональный _meta
    struct SDTable {
        std::string meta;  // пусто если нет _meta
        // Используем vector пар чтобы сохранить порядок и поддержать числовые ключи
        std::vector<std::pair<std::string, std::shared_ptr<ScriptDataValue>>> entries;
    };

    struct ScriptDataValue {
        using Value = std::variant<
            std::nullptr_t,   // nil
            bool,             // true/false
            float,            // number
            std::string,      // string
            uint64_t,         // idstring hash
            SDVector,
            SDQuaternion,
            SDTable
        >;
        Value v;
    };

    // Парсит бинарный ScriptData (PD2 Win32 x32).
    // Возвращает корневой узел (обычно таблица).
    std::shared_ptr<ScriptDataValue> parseScriptData(std::span<const uint8_t> data);

}

#endif
