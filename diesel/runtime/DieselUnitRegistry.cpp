#include "DieselUnitRegistry.hpp"

namespace diesel {

void DieselUnitRegistry::registerUnitData(const core::Idstring& name,
                                          std::string sequenceManagerFile,
                                          std::string materialConfig) {
    auto& rec = m_unit_data[name.raw_hash()];
    rec.name = name;
    rec.sequenceManagerFile = std::move(sequenceManagerFile);
    rec.materialConfig = std::move(materialConfig);
}

void DieselUnitRegistry::setUnitNetworkSync(const core::Idstring& name, std::string networkSync,
                                            std::string remoteUnit) {
    auto& rec = m_unit_data[name.raw_hash()];
    rec.name = name;
    rec.networkSync = std::move(networkSync);
    rec.remoteUnit = std::move(remoteUnit);
}

const DieselUnitRegistry::UnitDataRecord* DieselUnitRegistry::unitData(uint64_t name_raw_hash) const {
    auto it = m_unit_data.find(name_raw_hash);
    return it == m_unit_data.end() ? nullptr : &it->second;
}

void DieselUnitRegistry::setResourceLoadedCallback(uint64_t ext_raw_hash, ResourceLoadedCallback cb) {
    m_resource_loaded_cbs[ext_raw_hash] = std::move(cb);
}

void DieselUnitRegistry::clearResourceLoadedCallback(uint64_t ext_raw_hash) {
    m_resource_loaded_cbs.erase(ext_raw_hash);
}

void DieselUnitRegistry::fireResourceLoaded(const core::Idstring& type, const core::Idstring& name) {
    auto it = m_resource_loaded_cbs.find(type.raw_hash());
    if (it != m_resource_loaded_cbs.end() && it->second)
        it->second(type, name);
}

uint64_t DieselUnitRegistry::editorId(const GameObject* unit) const {
    const auto it = m_editor_ids.find(unit);
    return it == m_editor_ids.end() ? 0 : it->second;
}

void DieselUnitRegistry::setEditorId(const GameObject* unit, uint64_t id) {
    if (!unit) return;
    if (id == 0) m_editor_ids.erase(unit);
    else m_editor_ids[unit] = id;
}

void DieselUnitRegistry::unregisterEditorId(const GameObject* unit) {
    m_editor_ids.erase(unit);
}

} // namespace diesel
