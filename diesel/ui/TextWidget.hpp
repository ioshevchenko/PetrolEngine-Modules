#pragma once
#include <string>
#include <tuple>
#include <vector>
#include "BaseWidget.hpp"
#include "TextLayout.hpp"
#include "render/Font/Font.h"

namespace ui {
    // Text is laid out the way Diesel's dsl_gui::WorkspaceText does it: a shaping pass
    // turns the string into lines of positioned glyphs (advances, kern, wrapping), then a
    // positioning pass aligns the block in the box and stretches justified lines. Both are
    // in TextLayout; this widget owns the parameters, the dirty flags and the drawing.
    class TextWidget : public BaseWidget {
        bool m_wrap = false;       // wrapping enabled (Diesel Text:set_wrap)
        bool m_wordWrap = false;   // break at word boundaries (Diesel Text:set_word_wrap)
        bool m_monospace = false;
        bool m_vertical = false;
        std::vector<TextColorRange> m_ranges;
        std::string m_text_value;
        std::string m_direction = "left";
        render::font::Font *m_font = nullptr;
        int m_font_size = 0;
        float m_kern = 0.f;
        TextAlign m_textAlign = TextAlign::Left;
        VAlign m_textVAlign = VAlign::Top;
        core::Color m_selectionColor{1, 1, 1, 1};
        int m_selStart = 0;  // 0-based codepoint index, selection start
        int m_selEnd = 0;    // 0-based codepoint index, selection end (cursor when == start)

        // The layout is rebuilt lazily so a burst of setters costs one rebuild, and a pure
        // resize only re-runs the (cheap) positioning pass — the same split the engine makes
        // with its two dirty stamps.
        mutable TextLayout m_layout;
        mutable bool m_shapeDirty = true;
        mutable bool m_positionDirty = true;

        [[nodiscard]] TextLayoutParams layoutParams() const;
        void markShapeDirty() { m_shapeDirty = true; m_positionDirty = true; }
        void markPositionDirty() { m_positionDirty = true; }
        void ensureLayout() const;
        [[nodiscard]] float computeFontScale() const;
        // Colour of the glyph at this 0-based codepoint index, honouring the selection.
        [[nodiscard]] core::Color glyphColor(const LayoutGlyph &g, float effectiveAlpha) const;

    public:
        void drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) override;

        void setW(float v) override;
        void setH(float v) override;
        [[nodiscard]] float height() const override;
        // Rendered glyph-block height (line height x line count), distinct from the box
        // height returned by height(). Used for vertical alignment within the box.
        [[nodiscard]] float textBlockHeight() const;
        // Resolved line height: font line height x font scale (no explicit override yet).
        [[nodiscard]] float lineHeight() const;

        void setFont(render::font::Font *f);
        [[nodiscard]] render::font::Font *font() const;

        void setFontSize(int s);
        [[nodiscard]] int fontSize() const;

        [[nodiscard]] const std::string &textValue() const;
        void setText(const std::string &v);

        void setWrap(bool v);
        [[nodiscard]] bool wrap() const { return m_wrap; }
        void setWordWrap(bool v);
        [[nodiscard]] bool wordWrap() const { return m_wordWrap; }

        void setTextAlign(TextAlign a) { m_textAlign = a; markPositionDirty(); }
        [[nodiscard]] TextAlign textAlign() const { return m_textAlign; }
        void setTextVAlign(VAlign v) { m_textVAlign = v; markPositionDirty(); }
        [[nodiscard]] VAlign textVAlign() const { return m_textVAlign; }

        void setKern(float v) { m_kern = v; markShapeDirty(); }
        [[nodiscard]] float kern() const { return m_kern; }

        void setMonospace(bool v) { m_monospace = v; markShapeDirty(); }
        [[nodiscard]] bool monospace() const { return m_monospace; }

        void setVertical(bool v) { m_vertical = v; }
        [[nodiscard]] bool vertical() const { return m_vertical; }

        void setDirection(const std::string &v) { m_direction = v; markPositionDirty(); }
        [[nodiscard]] const std::string &direction() const { return m_direction; }

        void setSelectionColor(const core::Color &c) { m_selectionColor = c; }
        [[nodiscard]] const core::Color &selectionColor() const { return m_selectionColor; }

        void setSelection(int start, int end);
        [[nodiscard]] std::tuple<int, int> selection() const;
        void replaceText(const std::string &text);
        [[nodiscard]] std::string selectedText() const;

        [[nodiscard]] int numberOfLines() const;
        // Codepoint index each line after the first starts at (Diesel Text:line_breaks).
        [[nodiscard]] std::vector<int> lineBreaks() const;

        [[nodiscard]] std::tuple<float, float, float, float> textRect() const;
        // Scene rect of one character cell: (penX, lineY, advance, lineHeight).
        [[nodiscard]] std::tuple<float, float, float, float> characterRect(int index) const;

        // Codepoint index in the original text nearest the given world point.
        [[nodiscard]] int pointToIndex(float worldX, float worldY) const;

        // Scene-space rect of the current selection (or cursor when start==end).
        [[nodiscard]] std::tuple<float, float, float, float> selectionRect() const;

        // Colour the codepoint range (start, stop] (1-based). Later ranges win on overlap.
        void setRangeColor(int start, int stop, const core::Color &color);
        void clearRangeColor();
    };
}
