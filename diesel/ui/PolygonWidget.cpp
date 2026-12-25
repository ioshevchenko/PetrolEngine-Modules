#include "PolygonWidget.hpp"

#include <algorithm>
#include <cmath>

#include "render/IRenderer.hpp"

namespace ui {
    void PolygonWidget::drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) {
        if (m_points.size() < 3) return;

        core::Color c = m_color;
        c.a *= effectiveAlpha;
        if (c.a <= 0.001f) return;

        // Points to screen space first, so the scanlines land on whole device pixels.
        std::vector<std::pair<float, float>> pts;
        pts.reserve(m_points.size());
        float minY = 0.f, maxY = 0.f;
        for (size_t i = 0; i < m_points.size(); ++i) {
            const float x = absX + m_points[i].first * scale;
            const float y = absY + m_points[i].second * scale;
            pts.emplace_back(x, y);
            if (i == 0) { minY = maxY = y; }
            else { minY = std::min(minY, y); maxY = std::max(maxY, y); }
        }

        const int y0 = static_cast<int>(std::floor(minY));
        const int y1 = static_cast<int>(std::ceil(maxY));
        // A runaway point list (or a NaN) must not turn into an unbounded loop.
        if (y1 <= y0 || y1 - y0 > 8192) return;

        std::vector<float> crossings;
        for (int y = y0; y < y1; ++y) {
            const float sy = static_cast<float>(y) + 0.5f;
            crossings.clear();
            for (size_t i = 0, n = pts.size(); i < n; ++i) {
                const auto &a = pts[i];
                const auto &b = pts[(i + 1) % n];
                // Half-open edge test: a vertex counts for the edge below it only, so a
                // scanline through a vertex produces one crossing, not two.
                if ((a.second <= sy && b.second > sy) || (b.second <= sy && a.second > sy)) {
                    const float t = (sy - a.second) / (b.second - a.second);
                    crossings.push_back(a.first + t * (b.first - a.first));
                }
            }
            if (crossings.size() < 2) continue;
            std::ranges::sort(crossings);
            for (size_t i = 0; i + 1 < crossings.size(); i += 2) {
                const float xa = crossings[i];
                const float xb = crossings[i + 1];
                if (xb - xa > 0.001f)
                    r.fillRect(xa, static_cast<float>(y), xb - xa, 1.f, c);
            }
        }
    }
}
