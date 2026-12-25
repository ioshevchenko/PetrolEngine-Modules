#ifndef PETROLENGINE_DIESELMATERIALCONFIG_HPP
#define PETROLENGINE_DIESELMATERIALCONFIG_HPP

#include "world/MaterialConfig.hpp"

namespace diesel {
    // Parses a Diesel .material_config asset by its path hash into resolved materials.
    core::ResolvedMaterialMap parseDieselMaterialConfig(uint64_t configPathHash);
}

#endif
