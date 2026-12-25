#pragma once
#include <utility>
#include <vector>

#include "BaseWidget.hpp"

namespace ui {
    // gui::Polygon — a filled shape from an arbitrary point list (Diesel's
    // dsl_gui::WorkspacePolygon). The engine triangulates it and emits real triangles; our
    // renderer has no arbitrary-triangle path yet, so the fill is rasterised as horizontal
    // spans (exact for convex and concave outlines alike, at one draw call per scanline —
    // fine for the handful of polygons the UI actually uses, and the place to revisit once
    // the renderer gains a triangle API).
    class PolygonWidget : public BaseWidget {
        std::vector<std::pair<float, float>> m_points;

    public:
        void drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) override;

        void setPoints(const std::vector<std::pair<float, float>> &pts) { m_points = pts; }
        void addPoint(float x, float y) { m_points.emplace_back(x, y); }
        void clearPoints() { m_points.clear(); }
        [[nodiscard]] const std::vector<std::pair<float, float>> &points() const { return m_points; }
    };
}
