#include "BitmapWidget.hpp"

#include <algorithm>

#include "render/IRenderer.hpp"

namespace ui {
    void BitmapWidget::drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) {
        core::Color c = m_color;
        c.a *= effectiveAlpha;

        if (m_renderTemplate.find("Blur") != std::string::npos) {
            if (!m_texture.empty()) r.loadTexture(m_texture);
            r.drawBlur(absX, absY, m_rect.w * scale, m_rect.h * scale, c, m_texture);
        } else if (!m_texture.empty()) {
            r.loadTexture(m_texture);

            float drawW = m_rect.w;
            float drawH = m_rect.h;
            if (drawW == 0 && drawH == 0) {
                auto texSz = r.textureSize(m_texture);
                drawW = texSz.x;
                drawH = texSz.y;
            }

            r.drawBitmap(absX, absY, drawW * scale, drawH * scale, m_texture, c, m_texture_rect, m_wrapMode, m_rotationDeg, m_renderTemplate, m_blendMode);
        }
    }

    void BitmapWidget::setTexture(const std::string &texture) {
        if (texture != m_texture) { m_textureW = 0.f; m_textureH = 0.f; } // invalidate cached source size
        m_texture = texture;
    }
    const std::string &BitmapWidget::texture() const { return m_texture; }

    void BitmapWidget::setTextureRect(const gui::Rect &rect) { m_texture_rect = rect; }
    gui::Rect BitmapWidget::textureRect() const { return m_texture_rect; }

    void BitmapWidget::setTextureCoordinates(float tlX, float tlY, float trX, float trY,
                                              float blX, float blY, float brX, float brY) {
        float minX = std::min({tlX, trX, blX, brX});
        float minY = std::min({tlY, trY, blY, brY});
        float maxX = std::max({tlX, trX, blX, brX});
        float maxY = std::max({tlY, trY, blY, brY});
        m_texture_rect = {minX, minY, maxX - minX, maxY - minY};
        m_hasTextureCoords = true;
    }

    // Report the texture's source size (cached on assignment), matching Diesel's
    // native getter which reads the texture resource, not the display rect. Fall
    // back to the rect only when the source size is unknown.
    float BitmapWidget::textureWidth() const { return m_textureW > 0.f ? m_textureW : m_rect.w; }
    float BitmapWidget::textureHeight() const { return m_textureH > 0.f ? m_textureH : m_rect.h; }
}
