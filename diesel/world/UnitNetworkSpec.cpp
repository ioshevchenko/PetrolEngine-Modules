#include "UnitNetworkSpec.hpp"

namespace {
    // sync_position/sync_rotation default to true (sync normally) when absent; only an explicit
    // "false" turns them off. This is the opposite default of UnitMoverSpec's boolAttr, which
    // defaults to false — the two attributes mean "on by default" here, not "off by default".
    bool boolAttrDefaultTrue(const core::xml::XmlNode& n, const char* key) {
        const auto v = n.attributeOpt(key);
        return !v || *v != "false";
    }
}

std::optional<UnitNetworkSpec> parseUnitNetwork(const core::xml::XmlNode& networkNode) {
    if (!networkNode.valid()) return std::nullopt;

    UnitNetworkSpec spec;
    spec.sync = networkNode.attributeOpt("sync").value_or(std::string());
    spec.remoteUnit = networkNode.attributeOpt("remote_unit").value_or(std::string());
    spec.syncPosition = boolAttrDefaultTrue(networkNode, "sync_position");
    spec.syncRotation = boolAttrDefaultTrue(networkNode, "sync_rotation");
    return spec;
}

std::optional<UnitNetworkSpec> parseUnitNetworkFromUnitFile(std::span<const uint8_t> unitFile) {
    const auto root = core::xml::parseXmlOrBinary(unitFile);
    if (!root.valid()) return std::nullopt;
    return parseUnitNetwork(root.child("network"));
}

std::string unitNetworkSyncMode(const std::optional<UnitNetworkSpec>& spec) {
    return spec && !spec->sync.empty() ? spec->sync : std::string("none");
}
