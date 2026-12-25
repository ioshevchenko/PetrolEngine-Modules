#ifndef PETROLENGINE_SCRIPTDATAXML_HPP
#define PETROLENGINE_SCRIPTDATAXML_HPP

#include <memory>
#include <string>

#include "ScriptDataParser.hpp"
#include "core/XmlReader.hpp"

namespace core::xml {

    // Present a parsed scriptdata tree through the XmlNode interface.
    //
    // Diesel ships most data twice: as text XML in the 2.x bundles and as COOKED scriptdata (the
    // same tree, binary) elsewhere. Our loaders were written against the XML form and simply give up
    // when loadBuffer() fails, which is a silent failure — a `.unit` that came through cooked spawned
    // a unit with no extensions at all, so `unit:base()` answered nil and the first unguarded
    // `unit:base().field` in Lua threw somewhere else entirely. Rather than teach every loader a
    // second parser, adapt scriptdata to the node interface they already speak.
    //
    // Mapping (Diesel's cooked-XML convention, as our ScriptDataParser and PackageManagerBinding
    // already surface it):
    //   * SDTable::meta        -> the tag name
    //   * table-valued entries -> child nodes, in document order
    //   * scalar entries       -> attributes, stringified
    //
    // Keying children off the VALUE type rather than the key shape is deliberate: cooked children
    // normally sit in the array part ("1", "2", ...), but nothing guarantees it, and the two cases
    // can't collide — an XML attribute is never a table and a child element is never a scalar.
    //
    // A child's tag name is its own `meta`; if that is empty it falls back to the key it was stored
    // under, so `child("extensions")` still resolves in either shape.
    //
    // Returns an invalid node when `root` is null or is not a table. text() is always empty:
    // cooked scriptdata has no analogue of XML character data.
    XmlNode makeScriptDataNode(const std::shared_ptr<package::ScriptDataValue>& root);

    XmlNode decodeScriptDataXml(std::span<const uint8_t> bytes);

    // Render a scriptdata value the way an XML attribute would read it. Exposed for callers that
    // hold raw scriptdata; the adapter uses it for every attribute.
    std::string scriptDataToAttributeString(const package::ScriptDataValue& value);

} // namespace core::xml

#endif
