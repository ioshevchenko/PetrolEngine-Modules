#pragma once
#include "BaseWidget.hpp"
#include <vector>

namespace ui {
    class PolylineWidget : public BaseWidget {
        std::vector<std::pair<float, float>> m_points;
        float m_lineWidth = 1.f;
        bool m_closed = false;

    public:
        void drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) override;

        void setPoints(const std::vector<std::pair<float, float>> &pts);
        [[nodiscard]] const std::vector<std::pair<float, float>> &points() const;

        void setLineWidth(float w);
        [[nodiscard]] float lineWidth() const;

        void setClosed(bool v);
        [[nodiscard]] bool closed() const;
    };
}
