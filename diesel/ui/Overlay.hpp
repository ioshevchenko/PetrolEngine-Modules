#pragma once
#include "Gui.hpp"

namespace render { class Camera; class IRenderer; }

namespace ui::gui {

    class Overlay {
        Gui m_gui;

    public:
        static Overlay& instance();

        Gui* gui() { return &m_gui; }
        Gui* newgui() { return &m_gui; }
        render::Camera* createCamera();
        void deleteCamera(render::Camera*) {}

        void update(float dt) { m_gui.update(dt); }

        void draw(render::IRenderer& r) { m_gui.draw(r); }

        void reset();

        void feedMousePosition(float x, float y);
        void feedMousePressed(uint64_t hash);
        void feedMouseReleased(uint64_t hash);
        void feedKeyPressed(uint64_t hash);
        void feedKeyReleased(uint64_t hash);
        void feedEnterText(const std::string& text);
    };
}
