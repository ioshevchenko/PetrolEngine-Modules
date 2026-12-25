#include "DieselUnitMetadata.hpp"

#include "core/XmlReader.hpp"

namespace diesel {
namespace {
    UnitVar parseUnitVar(const core::xml::XmlNode& node) {
        UnitVar var;
        var.name = node.attribute("name");
        var.value = node.attribute("value");
        var.isTable = node.attribute("type") == "table";
        for (const auto& child : node) {
            if (child.name() == "var") {
                var.isTable = true;
                var.children.push_back(parseUnitVar(child));
            }
        }
        return var;
    }

    std::vector<UnitExtensionSpec> parseUnitExtensions(const core::xml::XmlNode& extensionsNode) {
        std::vector<UnitExtensionSpec> specs;
        if (!extensionsNode.valid()) return specs;
        for (const auto& extNode : extensionsNode) {
            if (extNode.name() != "extension") continue;
            UnitExtensionSpec spec;
            spec.name = extNode.attribute("name");
            spec.className = extNode.attribute("class");
            for (const auto& child : extNode)
                if (child.name() == "var")
                    spec.vars.push_back(parseUnitVar(child));
            specs.push_back(std::move(spec));
        }
        return specs;
    }
}

void DieselUnitMetadataRegistry::parseAndStore(const core::Idstring& name,
                                               std::span<const uint8_t> unitData) {
    const auto root = core::xml::parseXmlOrBinary(unitData);
    if (!root.valid()) return;

    DieselUnitMetadata metadata;
    if (const auto extNode = root.child("extensions"); extNode.valid())
        metadata.extensions = parseUnitExtensions(extNode);
    if (const auto moversNode = root.child("movers"); moversNode.valid())
        metadata.movers = parseUnitMovers(moversNode);
    if (const auto depsNode = root.child("dependencies"); depsNode.valid())
        metadata.dependencies = parseUnitDependencies(depsNode);
    if (const auto netNode = root.child("network"); netNode.valid())
        metadata.network = parseUnitNetwork(netNode);
    store(name, std::move(metadata));
}

void DieselUnitMetadataRegistry::store(const core::Idstring& name, DieselUnitMetadata metadata) {
    m_metadata[name.raw_hash()] = std::move(metadata);
}

const DieselUnitMetadata* DieselUnitMetadataRegistry::find(uint64_t name_raw_hash) const {
    auto it = m_metadata.find(name_raw_hash);
    return it == m_metadata.end() ? nullptr : &it->second;
}

const std::vector<UnitExtensionSpec>& DieselUnitMetadataRegistry::extensions(uint64_t name_raw_hash) const {
    static const std::vector<UnitExtensionSpec> empty;
    const auto* m = find(name_raw_hash);
    return m ? m->extensions : empty;
}

const std::vector<UnitMoverSpec>& DieselUnitMetadataRegistry::movers(uint64_t name_raw_hash) const {
    static const std::vector<UnitMoverSpec> empty;
    const auto* m = find(name_raw_hash);
    return m ? m->movers : empty;
}

const std::vector<UnitDependency>& DieselUnitMetadataRegistry::dependencies(uint64_t name_raw_hash) const {
    static const std::vector<UnitDependency> empty;
    const auto* m = find(name_raw_hash);
    return m ? m->dependencies : empty;
}

const std::optional<UnitNetworkSpec>& DieselUnitMetadataRegistry::network(uint64_t name_raw_hash) const {
    static const std::optional<UnitNetworkSpec> empty;
    const auto* m = find(name_raw_hash);
    return m ? m->network : empty;
}

} // namespace diesel
