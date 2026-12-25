#ifndef PETROLENGINE_DIESEL_ANIMATION_DECODER_HPP
#define PETROLENGINE_DIESEL_ANIMATION_DECODER_HPP

#include "animation/AnimationLoader.hpp"

#include <span>

namespace diesel {

// Decodes a Diesel .animation file (Diesel 2.x x86 and Diesel 3.x x64, raw or
// single-stream zlib) into the neutral animation clip type. Returns
// DecodeStatus::NotRecognized when the bytes do not look like a Diesel clip.
animation::DecodeResult decodeDieselAnimation(std::span<const uint8_t> data);

// Registers decodeDieselAnimation in the core animation decode seam.
void registerDieselAnimationDecoder();

} // namespace diesel

#endif
