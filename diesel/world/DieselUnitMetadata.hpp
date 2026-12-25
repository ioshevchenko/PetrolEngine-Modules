#ifndef PETROLENGINE_DIESEL_UNITMETADATA_HPP
#define PETROLENGINE_DIESEL_UNITMETADATA_HPP

#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "core/AutoCreatedSingleton.hpp"
#include "core/Idstring.hpp"
#include "diesel/world/UnitDependencySpec.hpp"
#include "diesel/world/UnitExtensionSpec.hpp"
#include "diesel/world/UnitMoverSpec.hpp"
#include "diesel/world/UnitNetworkSpec.hpp"

namespace diesel {

struct DieselUnitMetadata {
    std::vector<UnitExtensionSpec> extensions;
    std::vector<UnitMoverSpec> movers;
    std::vector<UnitDependency> dependencies;
    std::optional<UnitNetworkSpec> network;
};

// Diesel-side store for per-unit-type metadata parsed out of a .unit file.
// Keyed by the unit name raw hash, so core GameObject/Scene stay free of Diesel specs.
class DieselUnitMetadataRegistry : public core::AutoCreatedSingleton<DieselUnitMetadataRegistry> {
public:
    DieselUnitMetadataRegistry() = default;

    // Parses the .unit root (text XML or cooked scriptdata) and stores its metadata
    // under `name`. Invalid/unparseable data is ignored.
    void parseAndStore(const core::Idstring& name, std::span<const uint8_t> unitData);
    void store(const core::Idstring& name, DieselUnitMetadata metadata);

    [[nodiscard]] const DieselUnitMetadata* find(uint64_t name_raw_hash) const;
    [[nodiscard]] const std::vector<UnitExtensionSpec>& extensions(uint64_t name_raw_hash) const;
    [[nodiscard]] const std::vector<UnitMoverSpec>& movers(uint64_t name_raw_hash) const;
    [[nodiscard]] const std::vector<UnitDependency>& dependencies(uint64_t name_raw_hash) const;
    [[nodiscard]] const std::optional<UnitNetworkSpec>& network(uint64_t name_raw_hash) const;

    void clear() { m_metadata.clear(); }

private:
    std::unordered_map<uint64_t, DieselUnitMetadata> m_metadata;
};

} // namespace diesel

#endif
