#ifndef PETROLENGINE_STRINGSPARSER_HPP
#define PETROLENGINE_STRINGSPARSER_HPP

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace diesel {

    struct LocalizedString {
        uint64_t id_hash;   // raw Hash64 of the string ID
        std::string text;
    };

    // Parses a PD2 .strings binary file.
    // Returns all (hash, text) pairs found in the file.
    std::vector<LocalizedString> parseStrings(std::span<const uint8_t> data);

}

#endif
