#include "RectWidget.hpp"

#include "render/IRenderer.hpp"

namespace ui {
    void RectWidget::drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) {
        core::Color c = m_color;
        c.a *= effectiveAlpha;
        if (c.a <= 0.001f) return;

        if (!m_gradientPoints.empty()) {
            const float totalH = m_rect.h * scale;
            constexpr int kStrips = 24;
            for (int i = 0; i < kStrips; ++i) {
                float t0 = static_cast<float>(i) / kStrips;
                float t1 = static_cast<float>(i + 1) / kStrips;
                float tMid = (t0 + t1) * 0.5f;
                core::Color lerpColor = m_gradientPoints[0].second;
                for (size_t j = 1; j < m_gradientPoints.size(); ++j) {
                    if (tMid <= m_gradientPoints[j].first) {
                        float localT = (tMid - m_gradientPoints[j - 1].first) /
                            (m_gradientPoints[j].first - m_gradientPoints[j - 1].first);
                        const auto &a = m_gradientPoints[j - 1].second;
                        const auto &b = m_gradientPoints[j].second;
                        lerpColor = core::Color(
                            a.r + (b.r - a.r) * localT,
                            a.g + (b.g - a.g) * localT,
                            a.b + (b.b - a.b) * localT,
                            a.a + (b.a - a.a) * localT
                        );
                        break;
                    }
                }
                lerpColor.a *= effectiveAlpha;
                r.fillRect(absX, absY + t0 * totalH, m_rect.w * scale, (t1 - t0) * totalH + 0.5f, lerpColor, m_rotationDeg);
            }
        } else {
            r.fillRect(absX, absY, m_rect.w * scale, m_rect.h * scale, c, m_rotationDeg);
        }
    }

    void RectWidget::setGradientPoints(const std::vector<std::pair<float, core::Color>> &pts) {
        m_gradientPoints = pts;
    }

    const std::vector<std::pair<float, core::Color>> &RectWidget::gradientPoints() const {
        return m_gradientPoints;
    }
}
