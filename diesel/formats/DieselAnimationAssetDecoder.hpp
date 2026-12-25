#ifndef PETROLENGINE_DIESEL_ANIMATION_ASSET_DECODER_HPP
#define PETROLENGINE_DIESEL_ANIMATION_ASSET_DECODER_HPP

#include "animation/AnimationAssets.hpp"

#include <span>

namespace diesel {

bool decodeDieselAnimationSubset(std::span<const uint8_t> bytes,
                                 animation::AnimationSubsetAsset& out);
bool decodeDieselAnimationDefinition(std::span<const uint8_t> bytes,
                                     animation::AnimationDefinitionAsset& out);
bool decodeDieselAnimationStates(std::span<const uint8_t> bytes,
                                 animation::StateParseContext& context,
                                 const animation::KeyTimebase* inheritedTimebase,
                                 animation::ParsedStatesAsset& out);

// Installs the Diesel subset/definition/states decoders in the neutral animation asset seam.
// Idempotent; call before loading animation assets.
void registerDieselAnimationAssetDecoders();

} // namespace diesel

#endif
