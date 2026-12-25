#ifndef PETROLENGINE_DIESEL_MODEL_LOADER_HPP
#define PETROLENGINE_DIESEL_MODEL_LOADER_HPP

#include "render/Model/ModelAsset.hpp"

#include <cstdint>
#include <optional>
#include <span>

namespace diesel {

// Decodes a Diesel .model file into the neutral model asset type. Returns
// std::nullopt when the bytes are too short or have an unreasonable header.
std::optional<render::model::ModelAsset> decodeDieselModel(std::span<const uint8_t> data);

// Registers decodeDieselModel in the neutral model decode seam.
void registerDieselModelDecoder();

} // namespace diesel

#endif
