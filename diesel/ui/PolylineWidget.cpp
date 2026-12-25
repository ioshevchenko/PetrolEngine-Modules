#include "PolylineWidget.hpp"
#include "render/IRenderer.hpp"
#include <cmath>

namespace ui {
    void PolylineWidget::drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) {
        if (m_points.size() < 2) return;

        core::Color c = m_color;
        c.a *= effectiveAlpha;
        if (c.a <= 0.001f) return;

        size_t count = m_points.size();
        size_t segments = m_closed ? count : count - 1;

        for (size_t i = 0; i < segments; ++i) {
            float x0 = m_points[i].first * scale + absX;
            float y0 = m_points[i].second * scale + absY;
            float x1 = m_points[(i + 1) % count].first * scale + absX;
            float y1 = m_points[(i + 1) % count].second * scale + absY;

            float dx = x1 - x0;
            float dy = y1 - y0;
            float len = std::sqrt(dx * dx + dy * dy);
            if (len < 0.001f) continue;

            float angle = std::atan2(dy, dx) * 180.f / 3.14159265f;
            float lw = m_lineWidth * scale;
            float midX = (x0 + x1) * 0.5f;
            float midY = (y0 + y1) * 0.5f;

            r.fillRect(midX - len * 0.5f, midY - lw * 0.5f, len, lw, c, angle);
        }
    }

    void PolylineWidget::setPoints(const std::vector<std::pair<float, float>> &pts) { m_points = pts; }
    const std::vector<std::pair<float, float>> &PolylineWidget::points() const { return m_points; }

    void PolylineWidget::setLineWidth(float w) { m_lineWidth = w; }
    float PolylineWidget::lineWidth() const { return m_lineWidth; }

    void PolylineWidget::setClosed(bool v) { m_closed = v; }
    bool PolylineWidget::closed() const { return m_closed; }
}
