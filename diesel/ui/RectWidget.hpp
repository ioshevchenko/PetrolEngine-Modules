#pragma once
#include "BaseWidget.hpp"

namespace ui {
    class RectWidget : public BaseWidget {
        std::vector<std::pair<float, core::Color>> m_gradientPoints;

    public:
        void drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) override;

        void setGradientPoints(const std::vector<std::pair<float, core::Color>> &pts);
        [[nodiscard]] const std::vector<std::pair<float, core::Color>> &gradientPoints() const;
    };
}
