#ifndef PETROLENGINE_DIESEL_UNIT_REGISTRY_HPP
#define PETROLENGINE_DIESEL_UNIT_REGISTRY_HPP

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

#include "core/AutoCreatedSingleton.hpp"
#include "core/Idstring.hpp"

class GameObject;

namespace diesel {

// Diesel-side unit metadata and resource-loaded callbacks.
//
// Kept out of core PackageManager: PackageManager is a generic asset provider, while
// this registry mirrors Diesel's DSLUnitData / PackageManager:set_resource_loaded_clbk
// state that only the Diesel runtime and its Lua bindings consume.
class DieselUnitRegistry : public core::AutoCreatedSingleton<DieselUnitRegistry> {
public:
    DieselUnitRegistry() = default;

    // A unit's static metadata, mirroring Diesel's DSLUnitData getters the Lua
    // sequence manager needs: name, sequence_manager_filename, material_config.
    // Populated as units are read/spawned (Scene::spawnUnit).
    struct UnitDataRecord {
        core::Idstring name;
        std::string sequenceManagerFile; // "" if the .object declared none
        std::string materialConfig;      // "" if none
        std::string networkSync;         // <network sync>; "" = not read yet
        std::string remoteUnit;          // <network remote_unit>; "" = none
    };

    void registerUnitData(const core::Idstring& name, std::string sequenceManagerFile,
                          std::string materialConfig);
    // Records the .unit's <network sync> mode, creating the record if the unit has not been
    // spawned yet (a client asks before spawning). Kept across registerUnitData.
    void setUnitNetworkSync(const core::Idstring& name, std::string networkSync,
                            std::string remoteUnit = {});
    [[nodiscard]] const UnitDataRecord* unitData(uint64_t name_raw_hash) const;
    [[nodiscard]] const std::unordered_map<uint64_t, UnitDataRecord>& allUnitData() const {
        return m_unit_data;
    }

    // Resource-loaded callback, keyed by extension raw hash (Diesel's
    // PackageManager:set_resource_loaded_clbk). Fired with (type, name) when a
    // resource of that extension is loaded.
    using ResourceLoadedCallback = std::function<void(const core::Idstring& type, const core::Idstring& name)>;
    void setResourceLoadedCallback(uint64_t ext_raw_hash, ResourceLoadedCallback cb);
    void clearResourceLoadedCallback(uint64_t ext_raw_hash);
    void fireResourceLoaded(const core::Idstring& type, const core::Idstring& name);

    // Drop all callbacks that may hold script-engine (Lua) references. Must run
    // before the Lua state is destroyed.
    void detachScriptCallbacks() { m_resource_loaded_cbs.clear(); }

    // Diesel-side editor/continent unit id (wire unit_id) keyed by GameObject. 0 = unset.
    // Kept out of core GameObject; erased on logical deletion/destruction via the runtime lifecycle hook.
    [[nodiscard]] uint64_t editorId(const GameObject* unit) const;
    void setEditorId(const GameObject* unit, uint64_t id);
    void unregisterEditorId(const GameObject* unit);

    // Full reset between runtime sessions/tests.
    void clear() {
        m_unit_data.clear();
        m_resource_loaded_cbs.clear();
        m_editor_ids.clear();
    }

private:
    // name raw_hash -> unit metadata
    std::unordered_map<uint64_t, UnitDataRecord> m_unit_data;
    // extension raw_hash -> resource-loaded callback
    std::unordered_map<uint64_t, ResourceLoadedCallback> m_resource_loaded_cbs;
    // GameObject -> editor/continent unit id (non-zero only)
    std::unordered_map<const GameObject*, uint64_t> m_editor_ids;
};

} // namespace diesel

#endif
