#ifndef PETROLENGINE_DIESEL_LIGHTINTENSITYDB_HPP
#define PETROLENGINE_DIESEL_LIGHTINTENSITYDB_HPP

#include <cstdint>
#include <span>

#include "render/LightIntensityTable.hpp"

namespace diesel {

    // Parses Diesel's core/settings/light_intensities XML/ScriptData into the neutral
    // render::LightIntensityTable.
    bool parseDieselLightIntensities(std::span<const uint8_t> data,
                                     render::LightIntensityTable& out);

    // Registers parseDieselLightIntensities in the neutral light-intensity decode seam.
    void registerDieselLightIntensityDecoder();

} // namespace diesel

#endif
