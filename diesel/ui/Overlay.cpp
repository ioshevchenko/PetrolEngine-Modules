#include "Overlay.hpp"
#include "render/Camera.hpp"
#include <memory>
#include <vector>

namespace ui::gui {

    static std::vector<std::shared_ptr<render::Camera>> s_cameras;

    Overlay& Overlay::instance() {
        static Overlay inst;
        return inst;
    }

    void Overlay::reset() {
        m_gui.reset();
        s_cameras.clear();
    }

    void Overlay::feedMousePosition(const float x, const float y) {
        m_gui.feedMousePosition(x, y);
    }

    void Overlay::feedMousePressed(const uint64_t hash) {
        m_gui.feedMousePressed(hash);
    }

    void Overlay::feedMouseReleased(const uint64_t hash) {
        m_gui.feedMouseReleased(hash);
    }

    void Overlay::feedKeyPressed(const uint64_t hash) {
        m_gui.feedKeyPressed(hash);
    }

    void Overlay::feedKeyReleased(const uint64_t hash) {
        m_gui.feedKeyReleased(hash);
    }

    void Overlay::feedEnterText(const std::string& text) {
        m_gui.feedEnterText(text);
    }

    render::Camera* Overlay::createCamera() {
        s_cameras.push_back(std::make_shared<render::Camera>());
        return s_cameras.back().get();
    }
}
