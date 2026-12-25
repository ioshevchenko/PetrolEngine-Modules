#ifndef PETROLENGINE_SCRIPTDATAWRITER_HPP
#define PETROLENGINE_SCRIPTDATAWRITER_HPP

#include <cstdint>
#include <span>
#include <vector>
#include "ScriptDataParser.hpp"

namespace core::package {

    // Serialize a ScriptData tree to the binary format parseScriptData reads back.
    // Supports both ScriptDataWidth::Bits32 (Diesel 2.x) and Bits64 (Diesel 3.0).
    std::vector<uint8_t> serializeScriptData(const ScriptDataValue& root,
                                             ScriptDataWidth width = ScriptDataWidth::Bits32);

    // Total byte length of a self-delimiting scriptdata blob at the start of `data`
    // (max extent across all sections incl. trailing string chars + table entry pairs).
    // Auto-detects 32-bit vs 64-bit width (mirrors parseScriptData's looksLike64 discriminator).
    // 0 if the header doesn't fit. Used by the unit deserializer to find the tail's end.
    size_t scriptDataByteSize(std::span<const uint8_t> data);

    // Pure, sol2-free classification of a table key string used by BOTH the writer's keyItem
    // (string -> item ref) and the Lua bridge's scriptDataToSol (item ref -> Lua key). Keeps the
    // two conversions from silently diverging. Rule: non-empty, all decimal digits, value >= 1.
    bool scriptDataKeyIsNumeric(const std::string& key);

}

#endif
