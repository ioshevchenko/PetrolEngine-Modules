#ifndef PETROLENGINE_DIESEL_FONTPARSER_HPP
#define PETROLENGINE_DIESEL_FONTPARSER_HPP

#include <optional>
#include <span>

#include "render/Font/Font.h"

namespace diesel {
    std::optional<render::font::Font> parseDieselFont(std::span<const uint8_t> data);

    // Registers parseDieselFont in the neutral font decode seam.
    void registerDieselFontDecoder();
}

#endif
