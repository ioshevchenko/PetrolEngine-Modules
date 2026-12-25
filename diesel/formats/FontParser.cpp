#include "FontParser.hpp"

#include "FontHeader.hpp"
#include "render/Font/FontCharMap.hpp"
#include "render/Font/FontLoader.hpp"
#include "other/BinaryReader.hpp"
#include <cstdio>

namespace diesel {

    using render::font::Font;
    using render::font::FontGlyph;
    using render::font::FontKerning;
    using render::font::RenderGlyph;

    // ---------------------------------------------------------------------------
    // Diesel 3.0 (64-bit / GC64) .font layout.
    //
    // The header widened every 32-bit field to 64-bit (SuperBLT lists .font among the
    // "architecture-dependent" assets alongside animations and script_data). Verified
    // byte-exact against real 3.0 fonts (the engine notes):
    //   u64[0]=charCount  u64[2]=fontRectPos(=168)  u64[7]=asciiCharsPos
    //   u64[11]=kernings  u64[13]=kerningPos        u64[17]=endPos
    //   u64[18]= lineHeight(lo32) | textureWidth(hi32)
    //   u64[19]= textureHeight(lo32) | base(hi32)
    //   u64[20]= renderLineHeight(lo32)
    // Header is 168 bytes (21 u64); glyph records begin at fontRectPos.
    // FontGlyph grew 10->12 bytes: [1]=w [2]=h [3]=xAdvance [4]=xOffset [5]=yOffset,
    // an inserted i16 at [6..7], then x=i16@[8..9], y=i16@[10..11].
    // FontCharMap is unchanged (int32 ASCIICode, int32 ID = 8 bytes).
    // ---------------------------------------------------------------------------
    static std::optional<Font> parseFont64(const std::span<const uint8_t> data) {
        using core::package::read_at;

        const uint64_t charCount     = read_at<uint64_t>(data, 0);
        const uint64_t fontRectPos   = read_at<uint64_t>(data, 16);
        const uint64_t asciiCharsPos = read_at<uint64_t>(data, 56);
        const uint64_t kerningPos    = read_at<uint64_t>(data, 104);
        const uint64_t endPos        = read_at<uint64_t>(data, 136);
        const uint64_t packedLine    = read_at<uint64_t>(data, 144); // lineHeight | textureWidth
        const uint64_t packedTex     = read_at<uint64_t>(data, 152); // textureHeight | base
        const uint64_t packedRender  = read_at<uint64_t>(data, 160); // renderLineHeight

        int32_t lineHeight       = static_cast<int32_t>(packedLine & 0xFFFFFFFF);
        uint32_t textureWidth    = static_cast<uint32_t>(packedLine >> 32);
        uint32_t textureHeight   = static_cast<uint32_t>(packedTex & 0xFFFFFFFF);
        int32_t base             = static_cast<int32_t>(packedTex >> 32);
        int32_t renderLineHeight = static_cast<int32_t>(packedRender & 0xFFFFFFFF);

        constexpr size_t GLYPH_SZ = 12;
        constexpr size_t CHARMAP_SZ = 8;
        // Validate the 64-bit interpretation; on any inconsistency the caller falls back to 2.x.
        if (charCount == 0 || charCount > 100000) return std::nullopt;
        const size_t glyphEnd   = fontRectPos + charCount * GLYPH_SZ;
        const size_t charMapEnd = asciiCharsPos + charCount * CHARMAP_SZ;
        if (glyphEnd > data.size() || charMapEnd > data.size()) return std::nullopt;

        std::unordered_map<int32_t, RenderGlyph> characters;
        for (uint64_t i = 0; i < charCount; i++) {
            const size_t cm = static_cast<size_t>(asciiCharsPos) + i * CHARMAP_SZ;
            const int32_t ascii = read_at<int32_t>(data, cm);
            const int32_t id    = read_at<int32_t>(data, cm + 4);
            if (id < 0) continue;
            const size_t g = static_cast<size_t>(fontRectPos) + static_cast<size_t>(id) * GLYPH_SZ;
            if (g + GLYPH_SZ > data.size()) continue;

            // 3.0 12-byte glyph (verified byte-exact against printable glyphs of DIN Pro Cond):
            //   [0]=u1 [1]=0x0f(tag) [2]=w [3]=h [4]=xAdvance [5]=xOffset [6]=yOffset
            //   [7]=page/const [8..9]=x(i16) [10..11]=y(i16). (2.x had these at [1..5],[6..9].)
            FontGlyph fg{};
            fg.w        = data[g + 2];
            fg.h        = data[g + 3];
            fg.xAdvance = data[g + 4];
            fg.xOffset  = static_cast<int8_t>(data[g + 5]);
            fg.yOffset  = static_cast<int8_t>(data[g + 6]);
            fg.x        = read_at<int16_t>(data, g + 8);
            fg.y        = read_at<int16_t>(data, g + 10);
            characters[ascii] = RenderGlyph(fg, "", textureWidth, textureHeight);
        }

        // Kerning: the 3.0 record layout is not implemented yet and kerning is only a spacing
        // refinement, so skip it (text renders correctly, just without pair adjustments).
        std::vector<FontKerning> kerningVec;
        (void)kerningPos;

        std::string fontName = (endPos < data.size())
            ? std::string(reinterpret_cast<const char*>(data.data() + endPos))
            : std::string();

        if (renderLineHeight <= 0) renderLineHeight = lineHeight;
        if (lineHeight <= 0) lineHeight = (renderLineHeight > 0) ? renderLineHeight : 16;
        if (renderLineHeight <= 0) renderLineHeight = lineHeight;
        if (base < 0 || base > 1024) base = 0;

        return Font{characters, kerningVec, lineHeight, base, renderLineHeight, fontName};
    }

    std::optional<Font> parseDieselFont(const std::span<const uint8_t> data) {
        if (data.size() < 8) return std::nullopt;

        // Auto-detect Diesel 3.0 (64-bit) vs 2.x (32-bit) .font by header width, then
        // fall back if the 64-bit interpretation doesn't validate. In 2.x, bytes[4..7]
        // hold charCount_dup (== charCount, always nonzero); in 3.0 they are the high
        // dword of the u64 charCount (== 0 for any real count). So a zero high dword with
        // a sane low dword marks a 64-bit font.
        const uint32_t lo = core::package::read_at<uint32_t>(data, 0);
        const uint32_t hi = core::package::read_at<uint32_t>(data, 4);
        if (hi == 0 && lo > 0 && lo <= 100000) {
            if (auto f = parseFont64(data)) return f;
        }

        std::unordered_map<int32_t, RenderGlyph> characters;
        std::vector<FontKerning> kerningVec;

        const auto fontHeader = core::package::read_at<FontHeader>(data, 0);
        auto* glyphs = reinterpret_cast<const FontGlyph*>(data.data() + fontHeader.fontRectPos);
        auto* charMap = reinterpret_cast<const render::font::FontCharMap*>(data.data() + fontHeader.asciiCharsPos);

        // Guard against a mis-parsed header (e.g. a 3.0 64-bit .font read with this 2.x layout)
        // so we skip glyphs instead of indexing out of bounds. The game continues with the font
        // empty rather than crashing.
        const size_t glyphEnd   = static_cast<size_t>(fontHeader.fontRectPos) + static_cast<size_t>(fontHeader.charCount) * sizeof(FontGlyph);
        const size_t charMapEnd = static_cast<size_t>(fontHeader.asciiCharsPos) + static_cast<size_t>(fontHeader.charCount) * sizeof(render::font::FontCharMap);
        const bool validLayout = fontHeader.charCount <= 100000 &&
                                 glyphEnd <= data.size() && charMapEnd <= data.size();
        if (validLayout) {
            for (uint32_t i = 0; i < fontHeader.charCount; i++) {
                int32_t id = charMap[i].ID;
                if (id < 0 || static_cast<size_t>(fontHeader.fontRectPos) + (static_cast<size_t>(id) + 1) * sizeof(FontGlyph) > data.size())
                    continue;
                characters[charMap[i].ASCIICode] = RenderGlyph(
                    glyphs[id], "", fontHeader.textureWidth, fontHeader.textureHeight);
            }
        }

        if (validLayout && fontHeader.kerningPos != 0 &&
            fontHeader.kerningPos < fontHeader.endPos && fontHeader.endPos <= data.size()) {
            auto* kerning = reinterpret_cast<const FontKerning*>(data.data() + fontHeader.kerningPos);
            const uint32_t kernCount = (fontHeader.endPos - fontHeader.kerningPos) / sizeof(FontKerning);

            kerningVec = std::vector(kerning, kerning + kernCount);
        }

        std::string fontName = (fontHeader.endPos < data.size())
            ? std::string(reinterpret_cast<const char*>(data.data() + fontHeader.endPos))
            : std::string();

        // Guard against corrupted/variant atlas metrics. Some atlases reach us through a
        // buffer that already holds runtime data (a shared heap pointer at offset 64,
        // lineHeight clobbered to e.g. -32). A non-positive lineHeight would make the glyph
        // scale (font_size / lineHeight) negative and flip/hide all text, so fall back to
        // the render line height (kept intact in those cases) or a sane default. base is
        // only a nominal size hint; clamp absurd values to 0 so set_font_scale stays sane.
        int32_t lineHeight = fontHeader.lineHeight;
        int32_t renderLineHeight = fontHeader.renderLineHeight;
        if (renderLineHeight <= 0) renderLineHeight = lineHeight;
        if (lineHeight <= 0) lineHeight = (renderLineHeight > 0) ? renderLineHeight : 16;
        if (renderLineHeight <= 0) renderLineHeight = lineHeight;
        int32_t base = fontHeader.base;
        if (base < 0 || base > 1024) base = 0;

        return Font{
            characters,
            kerningVec,
            lineHeight,
            base,
            renderLineHeight,
            fontName
        };
    }

    void registerDieselFontDecoder() {
        render::font::registerFontDecoder("diesel", &parseDieselFont);
    }
}
