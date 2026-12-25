#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "BaseWidget.hpp"
#include "core/Color.hpp"
#include "render/Font/Font.h"

namespace ui {
    enum class TextAlign { Left = 0, Right = 1, Center = 2, Justified = 3 };

    // A per-character colour override. start/stop are 1-based codepoint indices and a
    // codepoint i is coloured when start < i <= stop (matching Diesel's set_range_color
    // and MenuComponentManager:add_colors_to_text_object's "##...##" markup math).
    struct TextColorRange {
        int start;
        int stop;
        core::Color color;
    };

    // One laid-out character. Mirrors the engine's 52-byte glyph record: the quad it
    // renders (x/y/w/h), the character cell used for hit-testing and character_rect
    // (penX/penY/advance/lineHeight), the colour frozen at shaping time, and the
    // source codepoint index.
    struct LayoutGlyph {
        int32_t cp = 0;
        int index = 0;      // 0-based codepoint index in the source string
        float advance = 0.f;// (kern + xAdvance) * fontScale
        float penX = 0.f;   // cell origin, filled by the positioning pass
        float penY = 0.f;
        float x = 0.f, y = 0.f, w = 0.f, h = 0.f;
        // Only set when a range colour matched at shaping time. Glyphs without one follow
        // the widget's live colour, exactly as the engine resolves it at emit time.
        core::Color color{1.f, 1.f, 1.f, 1.f};
        bool hasColor = false;
    };

    // One line. `broken` marks a line that was ended by wrapping rather than by a
    // newline or by the end of the text — the engine only justifies those.
    struct LayoutLine {
        std::vector<LayoutGlyph> glyphs;
        float width = 0.f;   // sum of advances
        int spaces = 0;      // number of U+0020 in the line
        bool broken = false;
        int firstIndex = 0;  // codepoint index the line starts at
        float originX = 0.f; // filled by the positioning pass
        float originY = 0.f;
        float height = 0.f;
    };

    struct TextLayoutParams {
        const render::font::Font* font = nullptr;
        float fontScale = 1.f;
        float kern = 0.f;
        bool monospace = false;
        bool wrap = false;       // wrapping enabled at all
        bool wordWrap = false;   // when wrapping, break at word boundaries
        float lineHeight = 0.f;  // explicit; <= 0 falls back to font line height * scale
        TextAlign align = TextAlign::Left;
        VAlign valign = VAlign::Top;
        bool rightToLeft = false;
    };

    // Diesel splits text layout into two passes keyed by separate dirty stamps:
    // `shape` depends only on the string/font/wrap settings, `position` only on the
    // box and the alignment. We keep the same split so a resize does not re-shape.
    class TextLayout {
    public:
        // Pass 1 (dsl_gui::WorkspaceText): decode the string, measure
        // advances, split into lines and re-flow words across the wrap boundary.
        void shape(const std::string& text, const TextLayoutParams& p, float boxW,
                   const std::vector<TextColorRange>& ranges, const core::Color& baseColor);

        // Pass 2: vertical alignment of the block, per-line horizontal
        // alignment / justification, and the glyph quads.
        void position(const TextLayoutParams& p, float boxW, float boxH);

        [[nodiscard]] const std::vector<LayoutLine>& lines() const { return m_lines; }
        [[nodiscard]] float maxWidth() const { return m_maxWidth; }
        [[nodiscard]] float totalHeight() const { return m_totalHeight; }
        [[nodiscard]] float lineHeight() const { return m_lineHeight; }
        [[nodiscard]] int lineCount() const { return static_cast<int>(m_lines.size()); }
        [[nodiscard]] bool empty() const { return m_lines.empty(); }

        // Total number of laid-out glyphs (newlines do not produce one).
        [[nodiscard]] int glyphCount() const;
        // The glyph whose codepoint index is `index`, or nullptr.
        [[nodiscard]] const LayoutGlyph* glyphAtIndex(int index) const;

        // Resolved line height for the params (explicit, else font line height * scale).
        static float resolveLineHeight(const TextLayoutParams& p);

    private:
        std::vector<LayoutLine> m_lines;
        float m_maxWidth = 0.f;
        float m_totalHeight = 0.f;
        float m_lineHeight = 0.f;
    };

    // UTF-8 helpers shared by the layout and the widget.
    int utf8Decode(const std::string& s, size_t i, int32_t& cp);
    int utf8Length(const std::string& s);
    size_t utf8CpToByte(const std::string& s, int cp);
    void utf8Encode(int32_t cp, std::string& out);
}
