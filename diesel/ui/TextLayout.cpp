#include "TextLayout.hpp"

#include <algorithm>

namespace ui {
    int utf8Decode(const std::string& s, size_t i, int32_t& cp) {
        const auto c = static_cast<uint8_t>(s[i]);
        const size_t avail = s.size() - i;
        if (c < 0x80) { cp = c; return 1; }
        if (c < 0xE0) {
            if (avail < 2) { cp = c; return 1; }
            cp = (c & 0x1F) << 6 | (s[i + 1] & 0x3F);
            return 2;
        }
        if (c < 0xF0) {
            if (avail < 3) { cp = c; return 1; }
            cp = (c & 0x0F) << 12 | (s[i + 1] & 0x3F) << 6 | (s[i + 2] & 0x3F);
            return 3;
        }
        if (avail < 4) { cp = c; return 1; }
        cp = (c & 0x07) << 18 | (s[i + 1] & 0x3F) << 12 | (s[i + 2] & 0x3F) << 6 | (s[i + 3] & 0x3F);
        return 4;
    }

    int utf8Length(const std::string& s) {
        int n = 0;
        int32_t cp;
        for (size_t i = 0; i < s.size(); i += utf8Decode(s, i, cp)) ++n;
        return n;
    }

    size_t utf8CpToByte(const std::string& s, int cp) {
        size_t i = 0;
        int32_t c;
        for (int k = 0; k < cp && i < s.size(); ++k) i += utf8Decode(s, i, c);
        return i;
    }

    void utf8Encode(int32_t cp, std::string& out) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    namespace {
        // The engine snaps a centring offset to whole pixels when the slack is a whole
        // number, and leaves it fractional otherwise
        // (`slack == (int)slack ? (int)(slack*0.5) : slack*0.5`). Reproduced exactly:
        // without it, centred labels drift half a pixel against the original.
        float snapHalf(float slack) {
            if (slack == static_cast<float>(static_cast<int>(slack)))
                return static_cast<float>(static_cast<int>(slack * 0.5f));
            return slack * 0.5f;
        }

        // Diesel asks the font for one fixed advance in monospace mode. Our Font exposes
        // per-glyph advances only, so take the widest of a digit/cap probe set — the
        // value a monospaced bitmap font gives for every cell anyway.
        float monospaceAdvance(const render::font::Font& font) {
            static const int32_t probe[] = {'0', '1', '8', 'M', 'W', 'm'};
            float best = 0.f;
            for (const int32_t c : probe)
                if (const auto* g = font.getGlyph(c))
                    best = std::max(best, static_cast<float>(g->xAdvance));
            return best;
        }

        bool colorForIndex(const std::vector<TextColorRange>& ranges, int cp1, core::Color& out) {
            bool matched = false;
            for (const auto& r : ranges)
                if (r.start < cp1 && cp1 <= r.stop) { out = r.color; matched = true; }
            return matched;
        }
    }

    float TextLayout::resolveLineHeight(const TextLayoutParams& p) {
        if (p.lineHeight > 0.f) return p.lineHeight;
        if (!p.font) return 0.f;
        return static_cast<float>(p.font->getLineHeight()) * p.fontScale;
    }

    int TextLayout::glyphCount() const {
        int n = 0;
        for (const auto& l : m_lines) n += static_cast<int>(l.glyphs.size());
        return n;
    }

    const LayoutGlyph* TextLayout::glyphAtIndex(const int index) const {
        for (const auto& l : m_lines)
            for (const auto& g : l.glyphs)
                if (g.index == index) return &g;
        return nullptr;
    }

    void TextLayout::shape(const std::string& text, const TextLayoutParams& p, const float boxW,
                           const std::vector<TextColorRange>& ranges, const core::Color& baseColor) {
        m_lines.clear();
        m_lineHeight = resolveLineHeight(p);
        m_maxWidth = 0.f;
        m_totalHeight = m_lineHeight;
        if (!p.font || text.empty()) return;

        const bool wrapping = p.wrap && boxW > 0.f;
        const float monoAdv = p.monospace ? monospaceAdvance(*p.font) : 0.f;

        m_lines.emplace_back();

        size_t i = 0;
        int index = 0;
        while (i < text.size()) {
            int32_t cp = 0;
            i += utf8Decode(text, i, cp);

            if (cp == '\n') {
                // A newline produces no glyph; it just opens the next line.
                m_lines.emplace_back();
                m_lines.back().firstIndex = index;
                ++index;
                continue;
            }

            const auto* fg = p.font->getGlyph(cp);
            const float rawAdvance = p.monospace ? monoAdv
                                                 : (fg ? static_cast<float>(fg->xAdvance) : 0.f);

            LayoutGlyph g;
            g.cp = cp;
            g.index = index;
            g.color = baseColor;
            g.hasColor = colorForIndex(ranges, index + 1, g.color);
            g.advance = (p.kern + rawAdvance) * p.fontScale;

            {
                LayoutLine& line = m_lines.back();
                if (line.glyphs.empty()) line.firstIndex = index;
                line.glyphs.push_back(g);
                line.width += g.advance;
                if (cp == ' ') ++line.spaces;
            }
            ++index;

            // The engine appends the glyph first and only then checks the width, so a
            // line always overflows by exactly one character before it breaks.
            if (wrapping && m_lines.back().width > boxW) {
                m_lines.back().broken = true;
                m_lines.emplace_back();
                LayoutLine& prev = m_lines[m_lines.size() - 2];
                LayoutLine& next = m_lines.back();

                auto moveLast = [&] {
                    LayoutGlyph mv = prev.glyphs.back();
                    prev.glyphs.pop_back();
                    prev.width -= mv.advance;
                    if (mv.cp == ' ') --prev.spaces;
                    next.glyphs.insert(next.glyphs.begin(), mv);
                    next.width += mv.advance;
                    if (mv.cp == ' ') ++next.spaces;
                    next.firstIndex = mv.index;
                };

                // Word wrap re-flows the trailing partial word onto the new line, stopping
                // at the space that ends the previous word (the space stays behind). With
                // no space on the line — or when the overflowing character IS a space —
                // it degrades to a character break.
                if (p.wordWrap && prev.spaces > 0 && prev.glyphs.back().cp != ' ') {
                    do {
                        moveLast();
                    } while (!prev.glyphs.empty() && prev.glyphs.back().cp != ' ');
                } else if (!prev.glyphs.empty()) {
                    moveLast();
                }
            }
        }

        // Trailing empty lines are dropped (a text ending in "\n" does not gain a line).
        while (!m_lines.empty() && m_lines.back().glyphs.empty()) m_lines.pop_back();

        for (const auto& l : m_lines) m_maxWidth = std::max(m_maxWidth, l.width);
        m_totalHeight = m_lines.empty() ? m_lineHeight
                                        : m_lineHeight * static_cast<float>(m_lines.size());
    }

    void TextLayout::position(const TextLayoutParams& p, const float boxW, const float boxH) {
        m_lineHeight = resolveLineHeight(p);
        const float lineH = m_lineHeight;
        const float dir = p.rightToLeft ? -1.f : 1.f;

        // A zero-height box carries no alignment information (widgets are routinely created
        // before their size is known), so the block stays at the top rather than being
        // shifted up by a negative slack.
        float y = 0.f;
        if (boxH > 0.f) {
            const float slackY = boxH - lineH * static_cast<float>(m_lines.size());
            if (p.valign == VAlign::Center) y = snapHalf(slackY);
            else if (p.valign == VAlign::Bottom) y = slackY;
        }

        float spaceAdvance = 0.f;
        if (p.align == TextAlign::Justified && p.font) {
            const auto* sg = p.font->getGlyph(' ');
            spaceAdvance = (sg ? static_cast<float>(sg->xAdvance) : 0.f) * p.fontScale;
        }

        for (auto& line : m_lines) {
            const int count = static_cast<int>(line.glyphs.size());
            const float slackX = boxW - line.width;
            float x = 0.f;
            float extraPerChar = 0.f;
            float spaceExtra = 0.f;

            if (boxW <= 0.f) {
                // No box to align inside — left edge, no stretching.
            } else if (p.align == TextAlign::Justified && line.broken && count > 0) {
                // Only wrapped lines are stretched. The slack first goes into a full extra
                // space per space character; whatever is left is spread over every gap. If
                // the spaces alone would overshoot, the slack is split between them only.
                const float spacesW = static_cast<float>(line.spaces) * spaceAdvance;
                if (spacesW <= slackX) {
                    spaceExtra = spaceAdvance;
                    extraPerChar = count > 1 ? (slackX - spacesW) / static_cast<float>(count - 1) : 0.f;
                } else if (line.spaces > 0) {
                    spaceExtra = slackX / static_cast<float>(line.spaces);
                }
            } else if (p.align == TextAlign::Center) {
                x = snapHalf(slackX);
            } else if (p.align == TextAlign::Right) {
                x = slackX;
            }

            line.originX = x;
            line.originY = y;
            line.height = lineH;

            // Right-to-left starts at the far edge, minus the first glyph's own advance.
            float pen = x;
            if (p.rightToLeft && count > 0) pen = x + line.width - line.glyphs[0].advance;

            for (int i = 0; i < count; ++i) {
                LayoutGlyph& g = line.glyphs[i];
                g.penX = pen;
                g.penY = y;
                if (const auto* fg = p.font ? p.font->getGlyph(g.cp) : nullptr) {
                    g.x = pen + static_cast<float>(fg->xOffset) * p.fontScale;
                    g.y = y + static_cast<float>(fg->yOffset) * p.fontScale;
                    g.w = static_cast<float>(fg->w) * p.fontScale;
                    g.h = static_cast<float>(fg->h) * p.fontScale;
                } else {
                    g.x = pen;
                    g.y = y;
                    g.w = 0.f;
                    g.h = 0.f;
                }
                // Right-to-left consumes the NEXT glyph's advance, so the pen lands on the
                // left edge of the cell that character will occupy.
                const int advIdx = (p.rightToLeft && i < count - 1) ? i + 1 : i;
                pen += line.glyphs[advIdx].advance * dir + extraPerChar * dir;
                if (g.cp == ' ') pen += spaceExtra * dir;
            }

            y += lineH;
        }
    }
}
