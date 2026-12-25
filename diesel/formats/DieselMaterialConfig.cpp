#include "DieselMaterialConfig.hpp"

#include <cstdlib>

#include "core/Idstring.hpp"
#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include "core/XmlReader.hpp"
#include "render/LightIntensityTable.hpp"
#include "render/MaterialVariables.hpp"

namespace diesel {
    core::ResolvedMaterialMap parseDieselMaterialConfig(uint64_t configPathHash) {
        core::ResolvedMaterialMap matByName;
        if (configPathHash == 0) return matByName;
        auto* pm = core::manager::PackageManager::instance();
        if (!pm) return matByName;
        const auto mcData = pm->read(configPathHash, core::math::Hash64::hashString("material_config", 0));
        if (!mcData) return matByName;
        const auto r = core::xml::createXmlReader();
        if (!r->loadBuffer(*mcData)) return matByName;
        for (const auto& mat : r->root()) {
            if (mat.name() != "material") continue;
            const std::string name = mat.attribute("name");
            if (name.empty()) continue;
            core::ResolvedMaterial rm;
            if (const std::string tmpl = mat.attribute("render_template"); !tmpl.empty()) {
                rm.templateHash = core::math::Hash64::hashString(tmpl, 0);
                rm.colorPass = render::isColorPassMaterialTemplate(tmpl);
            }
            rm.alphaRef = render::materialScalar(mat, "alpha_ref", 0.5f);
            for (const auto& tex : mat) {
                const std::string slot = tex.name();
                if (slot.size() > 8 && slot.compare(slot.size() - 8, 8, "_texture") == 0) {
                    rm.textures.emplace_back(slot, tex.attribute("file"));
                } else if (slot == "variable" && tex.attribute("name") == "intensity") {
                    const std::string val = tex.attribute("value");
                    char* end = nullptr;
                    const float f = std::strtof(val.c_str(), &end);
                    if (!val.empty() && end == val.c_str() + val.size()) {
                        rm.intensity = f;
                    } else if (!val.empty()) {
                        core::Idstring nameId(val);
                        auto* db = render::LightIntensityTable::instance();
                        rm.intensity = db ? db->lookup(nameId) : 1.0f;
                    }
                }
            }
            matByName[core::math::Hash64::hashString(name, 0)] = std::move(rm);
        }
        return matByName;
    }
}
