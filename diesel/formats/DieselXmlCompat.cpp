#include "DieselXmlCompat.hpp"

#include "core/XmlReader.hpp"

namespace diesel {
    std::vector<uint8_t> repairDieselXmlMissingAttributeSpaces(std::span<const uint8_t> data) {
        // Some shipped Diesel .object/.unit files are missing the whitespace between two
        // attributes (e.g. `name="dm_wood_frame"enabled="true"` — no space before `enabled`).
        // Diesel's own XML reader tolerates it; pugixml does not and fails the whole document
        // with "Error parsing element attribute", which silently drops EVERYTHING in that file
        // (materials, <graphics>, <bodies>...) with no error surfaced anywhere upstream. Insert the
        // missing space wherever an attribute-value CLOSING quote is immediately followed by a
        // letter or underscore (the only legal continuations there are whitespace, `/`, or `>`).
        // Must track quote-open/close state: a `"` followed by a letter is completely normal and
        // required when it OPENS a value (`materials="units/...`) — only the closing `"` of a value
        // is illegal to follow with a letter. Treating every `"` the same (first attempt) corrupted
        // attribute VALUES themselves (inserted a leading space into `materials="..."`, and into
        // every `<graphics>` node's `name="..."` — which then failed to hash-match the .model's node
        // names, so <graphics> parsed but matched nothing). This only touches quote characters that
        // are actually closing a value.
        std::vector<uint8_t> out;
        out.reserve(data.size() + 16);
        bool inQuotes = false;
        for (size_t i = 0; i < data.size(); ++i) {
            out.push_back(data[i]);
            if (data[i] == '"') {
                const bool wasClosing = inQuotes;
                inQuotes = !inQuotes;
                if (wasClosing && i + 1 < data.size()) {
                    const uint8_t next = data[i + 1];
                    const bool isNameStart = (next >= 'a' && next <= 'z')
                                           || (next >= 'A' && next <= 'Z')
                                           || next == '_';
                    if (isNameStart) out.push_back(' ');
                }
            }
        }
        return out;
    }

    void registerDieselXmlTextRepair() {
        core::xml::registerTextXmlPreprocessor(&repairDieselXmlMissingAttributeSpaces);
    }

    bool unregisterDieselXmlTextRepair() {
        if (core::xml::activeTextXmlPreprocessor() != &repairDieselXmlMissingAttributeSpaces)
            return false;
        core::xml::registerTextXmlPreprocessor(nullptr);
        return true;
    }
}
