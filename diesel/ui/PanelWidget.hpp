#ifndef PETROLENGINE_PANELWIDGET_HPP
#define PETROLENGINE_PANELWIDGET_HPP
#include "BaseWidget.hpp"

namespace ui {
    class PanelWidget : public BaseWidget {
    public:
        PanelWidget() = default;
        void drawWidget(render::IRenderer &r, float offsetX, float offsetY, float scale, float parentAlpha) override;
    };
}

#endif