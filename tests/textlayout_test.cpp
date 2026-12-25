// TextLayout — порт раскладки текста Diesel (dsl_gui::WorkspaceText).
//
// Обе фазы: shape (разбор строки,
// advance = (kern + xAdvance) * font_scale, перенос с возвратом «хвоста» слова на новую
// строку) и position (вертикальное выравнивание блока, горизонтальное
// выравнивание строки, выключка, целочисленный снап центрирования). Это невидимые глазом
// правила: сдвиг на полпикселя или лишний пробел в переносе не «падает», а просто делает
// меню чуть-чуть не такими, как в оригинале. Поэтому они закреплены здесь.
#include "test_main.hpp"
#include "diesel/ui/TextLayout.hpp"

#include <cmath>
#include <unordered_map>

using render::font::Font;
using render::font::RenderGlyph;
using ui::TextAlign;
using ui::TextLayout;
using ui::TextLayoutParams;

namespace {
    bool near(const float a, const float b, const float eps = 1e-3f) {
        return std::fabs(a - b) <= eps;
    }

    // Синтетический моноширинный атлас: обычный символ шириной 10, пробел — 5.
    Font makeFont() {
        std::unordered_map<int32_t, RenderGlyph> chars;
        auto add = [&](const int32_t cp, const uint8_t advance) {
            RenderGlyph g;
            g.w = advance;
            g.h = 10;
            g.xAdvance = advance;
            g.xOffset = 0;
            g.yOffset = 0;
            g.x = 0;
            g.y = 0;
            g.textureWidth = 128;
            g.textureHeight = 128;
            chars[cp] = g;
        };
        for (int32_t c = 'a'; c <= 'z'; ++c) add(c, 10);
        add(' ', 5);
        return Font(chars, {}, 10, 10, 10, "test");
    }

    TextLayoutParams params(const Font &f) {
        TextLayoutParams p;
        p.font = &f;
        p.fontScale = 1.f;
        return p;
    }
}

TEST_CASE(textlayout_advance_is_kern_plus_glyph_times_scale) {
    const Font f = makeFont();
    TextLayoutParams p = params(f);
    p.kern = 2.f;
    p.fontScale = 0.5f;

    TextLayout l;
    l.shape("ab", p, 0.f, {}, {});
    CHECK_EQ(l.lineCount(), 1);
    // (2 + 10) * 0.5 на символ.
    CHECK(near(l.lines()[0].glyphs[0].advance, 6.f));
    CHECK(near(l.lines()[0].width, 12.f));
    CHECK(near(l.maxWidth(), 12.f));
}

TEST_CASE(textlayout_newline_opens_a_line_and_trailing_one_is_dropped) {
    const Font f = makeFont();
    const TextLayoutParams p = params(f);

    TextLayout l;
    l.shape("ab\ncd", p, 0.f, {}, {});
    CHECK_EQ(l.lineCount(), 2);
    CHECK_EQ(l.lines()[1].firstIndex, 3);   // 'c' — четвёртый кодпоинт, индекс 3
    CHECK(near(l.totalHeight(), 20.f));

    // Движок выбрасывает пустые строки в хвосте, поэтому "ab\n" — это одна строка.
    l.shape("ab\n", p, 0.f, {}, {});
    CHECK_EQ(l.lineCount(), 1);
}

TEST_CASE(textlayout_wrap_breaks_one_character_late) {
    const Font f = makeFont();
    TextLayoutParams p = params(f);
    p.wrap = true;

    // Символ добавляется ДО проверки ширины, поэтому строка сначала переполняется на один
    // символ и только потом рвётся.
    TextLayout l;
    l.shape("abc", p, 25.f, {}, {});
    CHECK_EQ(l.lineCount(), 2);
    CHECK_EQ(static_cast<int>(l.lines()[0].glyphs.size()), 2);
    CHECK_EQ(l.lines()[1].glyphs[0].cp, static_cast<int32_t>('c'));
}

TEST_CASE(textlayout_word_wrap_moves_the_tail_word_and_leaves_the_space) {
    const Font f = makeFont();
    TextLayoutParams p = params(f);
    p.wrap = true;
    p.wordWrap = true;

    // "ab cd" при ширине 30: перенос срабатывает на 'c' (35 > 30), хвост слова уезжает
    // вниз, а пробел остаётся в конце верхней строки.
    TextLayout l;
    l.shape("ab cd", p, 30.f, {}, {});
    CHECK_EQ(l.lineCount(), 2);
    CHECK_EQ(static_cast<int>(l.lines()[0].glyphs.size()), 3);
    CHECK_EQ(l.lines()[0].glyphs[2].cp, static_cast<int32_t>(' '));
    CHECK_EQ(static_cast<int>(l.lines()[1].glyphs.size()), 2);
    CHECK_EQ(l.lines()[1].firstIndex, 3);
    CHECK(l.lines()[0].broken);

    // Без пробела на строке перенос вырождается в посимвольный.
    l.shape("abcd", p, 30.f, {}, {});
    CHECK_EQ(l.lineCount(), 2);
    CHECK_EQ(static_cast<int>(l.lines()[0].glyphs.size()), 3);
}

TEST_CASE(textlayout_center_snaps_a_whole_pixel_slack) {
    const Font f = makeFont();
    TextLayoutParams p = params(f);
    p.align = TextAlign::Center;

    TextLayout l;
    l.shape("a", p, 0.f, {}, {});
    l.position(p, 30.f, 0.f);
    CHECK(near(l.lines()[0].originX, 10.f));   // (30 - 10) / 2

    p.align = TextAlign::Right;
    l.position(p, 30.f, 0.f);
    CHECK(near(l.lines()[0].originX, 20.f));
}

TEST_CASE(textlayout_valign_places_the_block_in_the_box) {
    const Font f = makeFont();
    TextLayoutParams p = params(f);

    TextLayout l;
    l.shape("a\nb", p, 0.f, {}, {});   // две строки по 10 = блок 20

    p.valign = ui::VAlign::Center;
    l.position(p, 0.f, 40.f);
    CHECK(near(l.lines()[0].originY, 10.f));

    p.valign = ui::VAlign::Bottom;
    l.position(p, 0.f, 40.f);
    CHECK(near(l.lines()[0].originY, 20.f));
    CHECK(near(l.lines()[1].originY, 30.f));

    // Нулевая высота — блок остаётся сверху, а не уезжает вверх на отрицательный запас.
    p.valign = ui::VAlign::Center;
    l.position(p, 0.f, 0.f);
    CHECK(near(l.lines()[0].originY, 0.f));
}

TEST_CASE(textlayout_justify_spreads_the_slack_over_gaps_and_spaces) {
    const Font f = makeFont();
    TextLayoutParams p = params(f);
    p.wrap = true;
    p.wordWrap = true;
    p.align = TextAlign::Justified;

    TextLayout l;
    l.shape("ab cd", p, 30.f, {}, {});      // строка 1 = "ab " шириной 25, broken
    l.position(p, 40.f, 0.f);

    // Запас 15: сначала по одному лишнему пробелу (5) на каждый пробел, остаток 10
    // равномерно на 2 промежутка между 3 символами.
    const auto &line = l.lines()[0];
    CHECK(near(line.glyphs[0].penX, 0.f));
    CHECK(near(line.glyphs[1].penX, 15.f));
    CHECK(near(line.glyphs[2].penX, 30.f));

    // Последняя строка не выключается — она не broken.
    CHECK(!l.lines()[1].broken);
    CHECK(near(l.lines()[1].glyphs[0].penX, 0.f));
}

TEST_CASE(textlayout_right_to_left_walks_the_pen_backwards) {
    const Font f = makeFont();
    TextLayoutParams p = params(f);
    p.rightToLeft = true;

    TextLayout l;
    l.shape("ab", p, 0.f, {}, {});
    l.position(p, 0.f, 0.f);
    // Перо стартует у правого края минус собственный advance первого символа и идёт влево.
    CHECK(near(l.lines()[0].glyphs[0].penX, 10.f));
    CHECK(near(l.lines()[0].glyphs[1].penX, 0.f));
}

TEST_CASE(textlayout_range_colors_are_frozen_per_glyph) {
    const Font f = makeFont();
    const TextLayoutParams p = params(f);
    const core::Color red{1.f, 0.f, 0.f, 1.f};

    TextLayout l;
    // (start, stop] в 1-based кодпоинтах: красным становится только второй символ.
    l.shape("abc", p, 0.f, {{1, 2, red}}, core::Color{1.f, 1.f, 1.f, 1.f});
    const auto &g = l.lines()[0].glyphs;
    CHECK(!g[0].hasColor);
    CHECK(g[1].hasColor);
    CHECK(near(g[1].color.r, 1.f) && near(g[1].color.g, 0.f));
    CHECK(!g[2].hasColor);
}

TEST_CASE(textlayout_glyph_quads_follow_the_pen_and_bearings) {
    const Font f = makeFont();
    const TextLayoutParams p = params(f);

    TextLayout l;
    l.shape("ab", p, 0.f, {}, {});
    l.position(p, 0.f, 0.f);
    const auto &g = l.lines()[0].glyphs;
    CHECK(near(g[1].x, 10.f));
    CHECK(near(g[1].w, 10.f));
    CHECK(near(g[1].h, 10.f));
    CHECK_EQ(l.glyphCount(), 2);
    CHECK(l.glyphAtIndex(1) != nullptr);
    CHECK(l.glyphAtIndex(5) == nullptr);
}
