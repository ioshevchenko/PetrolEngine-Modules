#include "LightIntensityDB.hpp"

#include <cstdio>
#include <vector>

#include "core/XmlReader.hpp"

namespace diesel {
    namespace {
        // A missing value/specular_multiplier is a legitimate zero/one, not a parse error.
        constexpr float kDefaultIntensity = 0.0f;
        constexpr float kDefaultSpecular  = 1.0f;
    }

    bool parseDieselLightIntensities(std::span<const uint8_t> data,
                                     render::LightIntensityTable& out) {
        std::vector<render::LightIntensityTable::Entry> pending;
        auto upsertPending = [&pending](const core::Idstring& name, float intensity, float specular) {
            for (auto& e : pending) {
                if (e.name.raw_hash() == name.raw_hash()) {
                    e.intensity = intensity;
                    e.specular = specular;
                    return;
                }
            }
            pending.push_back({name, intensity, specular});
        };

        const auto root = core::xml::parseXmlOrBinary(data);
        if (!root.valid()) {
            std::printf("[LightIntensityDB] could not parse intensities\n");
            return false;
        }
        for (const auto& node : root) {
            if (node.name() != "intensity") continue;
            const auto name = node.stringAttribute("name");
            if (!name || name->empty()) continue;
            upsertPending(core::Idstring(*name),
                          node.floatAttribute("value").value_or(kDefaultIntensity),
                          node.floatAttribute("specular_multiplier").value_or(kDefaultSpecular));
        }
        out.replaceEntries(std::move(pending));
        return true;
    }

    void registerDieselLightIntensityDecoder() {
        render::registerExternalLightIntensityDecoder(&parseDieselLightIntensities);
    }
}
