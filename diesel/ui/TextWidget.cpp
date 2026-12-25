#include "TextWidget.hpp"
#include <algorithm>
#include "render/IRenderer.hpp"

namespace ui {
    float TextWidget::computeFontScale() const {
        if (!m_font || m_font_size <= 0) return 1.0f;
        const auto lineH = static_cast<float>(m_font->getLineHeight());
        return (lineH > 0) ? static_cast<float>(m_font_size) / lineH : 1.0f;
    }

    TextLayoutParams TextWidget::layoutParams() const {
        TextLayoutParams p;
        p.font = m_font;
        p.fontScale = computeFontScale();
        p.kern = m_kern;
        p.monospace = m_monospace;
        // Diesel keeps two flags: `wrap` turns wrapping on, `word_wrap` makes it break at
        // word boundaries. PAYDAY's own .gui data often sets only one of them and expects
        // wrapping either way, so either flag enables it and word_wrap picks the mode.
        p.wrap = m_wrap || m_wordWrap;
        p.wordWrap = m_wordWrap;
        p.lineHeight = 0.f;
        p.align = m_textAlign;
        p.valign = m_textVAlign;
        p.rightToLeft = (m_direction == "right_left" || m_direction == "right");
        return p;
    }

    void TextWidget::ensureLayout() const {
        if (!m_shapeDirty && !m_positionDirty) return;
        const TextLayoutParams p = layoutParams();
        if (m_shapeDirty) {
            m_layout.shape(m_text_value, p, m_rect.w, m_ranges, m_color);
            m_shapeDirty = false;
            m_positionDirty = true;
        }
        if (m_positionDirty) {
            m_layout.position(p, m_rect.w, m_rect.h);
            m_positionDirty = false;
        }
    }

    core::Color TextWidget::glyphColor(const LayoutGlyph &g, float effectiveAlpha) const {
        const int selA = std::min(m_selStart, m_selEnd);
        const int selB = std::max(m_selStart, m_selEnd);
        core::Color c = (selA != selB && g.index >= selA && g.index < selB)
                            ? m_selectionColor
                            : (g.hasColor ? g.color : m_color);
        c.a *= effectiveAlpha;
        return c;
    }

    void TextWidget::drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) {
        if (!m_font) return;
        ensureLayout();
        if (m_layout.empty()) return;

        const float drawScale = computeFontScale() * scale;

        std::vector<render::IRenderer::GlyphDraw> items;
        items.reserve(static_cast<size_t>(m_layout.glyphCount()));
        for (const auto &line : m_layout.lines()) {
            for (const auto &g : line.glyphs) {
                if (g.cp == ' ') continue;
                items.push_back({g.cp,
                                 absX + g.penX * scale,
                                 absY + g.penY * scale,
                                 glyphColor(g, effectiveAlpha)});
            }
        }
        if (!items.empty())
            r.drawGlyphs(items.data(), items.size(), *m_font, drawScale);
    }

    void TextWidget::setW(float v) {
        BaseWidget::setW(v);
        markShapeDirty();   // the wrap boundary is the box width
    }

    void TextWidget::setH(float v) {
        BaseWidget::setH(v);
        markPositionDirty();
    }

    void TextWidget::setFont(render::font::Font *f) { m_font = f; markShapeDirty(); }
    render::font::Font *TextWidget::font() const { return m_font; }

    void TextWidget::setFontSize(int s) { m_font_size = s; markShapeDirty(); }
    int TextWidget::fontSize() const { return m_font_size; }

    const std::string &TextWidget::textValue() const { return m_text_value; }

    void TextWidget::setText(const std::string &v) {
        m_text_value = v;
        m_ranges.clear();
        m_selStart = 0;
        m_selEnd = 0;
        markShapeDirty();
    }

    void TextWidget::setWrap(bool v) { m_wrap = v; markShapeDirty(); }
    void TextWidget::setWordWrap(bool v) { m_wordWrap = v; markShapeDirty(); }

    void TextWidget::setRangeColor(int start, int stop, const core::Color &color) {
        m_ranges.push_back({start, stop, color});
        markShapeDirty();
    }

    void TextWidget::clearRangeColor() {
        m_ranges.clear();
        markShapeDirty();
    }

    // The text's height is its BOX height (m_rect.h), like every other widget and like
    // Diesel's Text:h() — it is the parent size by default, the explicit h when given, or
    // the measured text size after make_fine_text (text_rect -> set_size). The rendered
    // glyph-block height is a separate quantity, exposed via text_rect()/textBlockHeight().
    float TextWidget::height() const { return m_rect.h; }

    float TextWidget::lineHeight() const {
        ensureLayout();
        return m_layout.lineHeight();
    }

    float TextWidget::textBlockHeight() const {
        if (!m_font || m_font_size <= 0) return m_rect.h;
        ensureLayout();
        return m_layout.totalHeight();
    }

    std::tuple<float, float, float, float> TextWidget::textRect() const {
        if (!m_font || m_text_value.empty())
            return {worldX(), worldY(), m_rect.w, m_rect.h};
        ensureLayout();
        return {worldX(), worldY(), m_layout.maxWidth(), m_layout.totalHeight()};
    }

    std::tuple<float, float, float, float> TextWidget::characterRect(int index) const {
        ensureLayout();
        if (const LayoutGlyph *g = m_layout.glyphAtIndex(index))
            return {worldX() + g->penX, worldY() + g->penY, g->advance, m_layout.lineHeight()};
        return {worldX(), worldY(), 0.f, m_layout.lineHeight()};
    }

    int TextWidget::pointToIndex(float wx, float wy) const {
        ensureLayout();
        if (m_layout.empty()) return 0;

        const float localX = wx - worldX();
        const float localY = wy - worldY();
        const auto &lines = m_layout.lines();

        // Pick the line the point falls on, clamping above the first and below the last.
        size_t li = 0;
        for (size_t i = 0; i < lines.size(); ++i) {
            li = i;
            if (localY < lines[i].originY + lines[i].height) break;
        }
        const LayoutLine &line = lines[li];
        if (line.glyphs.empty()) return line.firstIndex;

        // Inside the line, snap to the nearer edge of the character cell.
        for (const auto &g : line.glyphs) {
            if (localX < g.penX + g.advance * 0.5f) return g.index;
        }
        return line.glyphs.back().index + 1;
    }

    std::tuple<float, float, float, float> TextWidget::selectionRect() const {
        const int cursor = (m_selStart == m_selEnd) ? m_selStart : std::max(m_selStart, m_selEnd);
        ensureLayout();
        const float lineH = m_layout.lineHeight();
        if (!m_font || m_layout.empty())
            return {worldX(), worldY(), 3.f, m_rect.h};

        if (const LayoutGlyph *g = m_layout.glyphAtIndex(cursor))
            return {worldX() + g->penX, worldY() + g->penY, 3.f, lineH};

        // Past the last character: sit at the trailing edge of the final line.
        for (auto it = m_layout.lines().rbegin(); it != m_layout.lines().rend(); ++it) {
            if (it->glyphs.empty()) continue;
            const LayoutGlyph &last = it->glyphs.back();
            return {worldX() + last.penX + last.advance, worldY() + last.penY, 3.f, lineH};
        }
        return {worldX() + m_layout.lines().front().originX, worldY(), 3.f, lineH};
    }

    void TextWidget::setSelection(int start, int end) {
        const int len = utf8Length(m_text_value);
        m_selStart = std::clamp(start, 0, len);
        m_selEnd = std::clamp(end, 0, len);
    }

    std::tuple<int, int> TextWidget::selection() const {
        return {m_selStart, m_selEnd};
    }

    void TextWidget::replaceText(const std::string &text) {
        const int len = utf8Length(m_text_value);
        const int selA = std::clamp(std::min(m_selStart, m_selEnd), 0, len);
        const int selB = std::clamp(std::max(m_selStart, m_selEnd), 0, len);

        const size_t byteStart = utf8CpToByte(m_text_value, selA);
        const size_t byteEnd = utf8CpToByte(m_text_value, selB);

        std::string result;
        result.reserve(byteStart + text.size() + (m_text_value.size() - byteEnd));
        result.append(m_text_value, 0, byteStart);
        result.append(text);
        result.append(m_text_value, byteEnd, m_text_value.size() - byteEnd);

        m_text_value = std::move(result);
        m_ranges.clear();
        markShapeDirty();

        m_selStart = selA + utf8Length(text);
        m_selEnd = m_selStart;
    }

    std::string TextWidget::selectedText() const {
        if (m_selStart == m_selEnd) return {};
        const int selA = std::min(m_selStart, m_selEnd);
        const int selB = std::max(m_selStart, m_selEnd);
        const size_t byteStart = utf8CpToByte(m_text_value, selA);
        const size_t byteEnd = utf8CpToByte(m_text_value, selB);
        return m_text_value.substr(byteStart, byteEnd - byteStart);
    }

    int TextWidget::numberOfLines() const {
        ensureLayout();
        return std::max(1, m_layout.lineCount());
    }

    std::vector<int> TextWidget::lineBreaks() const {
        ensureLayout();
        std::vector<int> breaks;
        const auto &lines = m_layout.lines();
        for (size_t i = 1; i < lines.size(); ++i) breaks.push_back(lines[i].firstIndex);
        return breaks;
    }
}
