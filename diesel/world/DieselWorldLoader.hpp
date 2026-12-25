#ifndef PETROLENGINE_DIESELWORLDLOADER_HPP
#define PETROLENGINE_DIESELWORLDLOADER_HPP

#include <optional>
#include <string>

#include "core/Idstring.hpp"
#include "core/Math/Quaternion.hpp"
#include "core/Math/Vector3.hpp"
#include "world/SceneAsset.hpp"

namespace core { class Scene; }

namespace diesel {
    // Availability predicate for the neutral Scene::spawnAsset dispatch: true when the
    // currently mounted packages expose `<id>.unit`.
    bool dieselUnitAssetExists(const core::Scene& scene, const core::Idstring& hash);

    // Descriptor-based .unit loader: parses the .unit/.object/.model chain into a neutral
    // core::SceneAsset (node tree, orientation node, meshes/material atoms, skeleton/skin,
    // animation scope/groups, lights, physics bodies/constraints). Missing model/object data
    // still yields a bare unit descriptor, so this path handles every Diesel unit request
    // (including mesh-less logical/dummy units).
    std::optional<core::SceneAsset> loadDieselUnitAsset(const core::Scene& scene,
                                                        const core::Idstring& hash,
                                                        core::math::Vector3 position,
                                                        core::math::Quaternion rotation);

    // Descriptor-based .scene loader: parses the .scene/.object/.model chain into a neutral
    // core::SceneAsset (nodes, lights, per-section CPU geometry/materials) and returns nullopt
    // on parse/lookup failures.
    std::optional<core::SceneAsset> loadDieselSceneAsset(const core::Scene& scene,
                                                         const std::string& path, bool b);
}

#endif
