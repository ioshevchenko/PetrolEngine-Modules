#ifndef PETROLENGINE_DIESELXMLCOMPAT_HPP
#define PETROLENGINE_DIESELXMLCOMPAT_HPP

#include <cstdint>
#include <span>
#include <vector>

namespace diesel {
    // Insert the missing separator between attributes in Diesel text XML where a closing value
    // quote is followed immediately by an attribute-name start, e.g.
    // `name="dm_wood_frame"enabled="true"`.
    std::vector<uint8_t> repairDieselXmlMissingAttributeSpaces(std::span<const uint8_t> data);

    // Installs the Diesel text-XML compatibility preprocessor into the neutral XML reader.
    // Idempotent. Core XML parsing stays strict until a module registers this.
    void registerDieselXmlTextRepair();

    // Removes the preprocessor only if the Diesel one is currently installed.
    bool unregisterDieselXmlTextRepair();
}

#endif
