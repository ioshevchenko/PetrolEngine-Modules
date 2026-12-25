#include "Workspace.hpp"

#include <algorithm>

namespace ui::gui {
    int Workspace::s_next_key = 0;

    bool Workspace::pixelToWorld(float out16[16]) const {
        if (!m_linked || !m_linkXform) return false;

        core::math::Vector3 pos;
        core::math::Quaternion rot;
        if (!m_linkXform(pos, rot)) return false; // link source gone (unit unloaded)

        // Quad placement in world space (mirrors the original set_world basis):
        // origin + (px/w)*xAxis + (py/h)*yAxis, all rotated into the object's frame.
        core::math::Vector3 origin = pos + rot.rotate(m_linkOffset);
        core::math::Vector3 wx = rot.rotate(m_linkX);
        core::math::Vector3 wy = rot.rotate(m_linkY);
        // Mirroring flips an edge axis and slides the origin to the opposite corner, so the
        // quad keeps its place and only the pixel mapping reverses.
        if (m_mirrorX) { origin = origin + wx; wx = wx * -1.f; }
        if (m_mirrorY) { origin = origin + wy; wy = wy * -1.f; }
        const float invW = m_virtual_w != 0.f ? 1.f / m_virtual_w : 0.f;
        const float invH = m_virtual_h != 0.f ? 1.f / m_virtual_h : 0.f;
        const core::math::Vector3 rx = wx * invW;          // per-pixel X edge
        const core::math::Vector3 ry = wy * invH;          // per-pixel Y edge
        core::math::Vector3 n = wx.cross(wy);
        if (n.length() > 1e-6f) n = n.normalize();

        // Row-major, applied as mul((px,py,0,1), M): rows are the basis, row3 origin.
        out16[0]  = rx.x; out16[1]  = rx.y; out16[2]  = rx.z; out16[3]  = 0.f;
        out16[4]  = ry.x; out16[5]  = ry.y; out16[6]  = ry.z; out16[7]  = 0.f;
        out16[8]  = n.x;  out16[9]  = n.y;  out16[10] = n.z;  out16[11] = 0.f;
        out16[12] = origin.x; out16[13] = origin.y; out16[14] = origin.z; out16[15] = 1.f;
        return true;
    }

    bool Workspace::worldCorners(core::math::Vector3 out[4]) const {
        float m[16];
        if (!pixelToWorld(m)) return false;
        // Rows 0/1 are the per-pixel edge vectors, row 3 the origin, so the corners are just
        // the origin plus whole-panel spans of each.
        const core::math::Vector3 ex{m[0] * m_virtual_w, m[1] * m_virtual_w, m[2] * m_virtual_w};
        const core::math::Vector3 ey{m[4] * m_virtual_h, m[5] * m_virtual_h, m[6] * m_virtual_h};
        const core::math::Vector3 o{m[12], m[13], m[14]};
        out[0] = o;                 // lefttop
        out[1] = o + ex;            // righttop
        out[2] = o + ex + ey;       // rightbottom
        out[3] = o + ey;            // leftbottom
        return true;
    }

    bool Workspace::localToWorld(float px, float py, core::math::Vector3 &out) const {
        float m[16];
        if (!pixelToWorld(m)) return false;
        out = {m[12] + m[0] * px + m[4] * py,
               m[13] + m[1] * px + m[5] * py,
               m[14] + m[2] * px + m[6] * py};
        return true;
    }

    bool Workspace::worldToLocal(const core::math::Vector3 &world, float &px, float &py) const {
        float m[16];
        if (!pixelToWorld(m)) return false;
        const core::math::Vector3 rx{m[0], m[1], m[2]};   // world units per pixel along X
        const core::math::Vector3 ry{m[4], m[5], m[6]};
        const core::math::Vector3 d{world.x - m[12], world.y - m[13], world.z - m[14]};
        // The two edge axes are orthogonal in every case the engine builds (set_world takes
        // a quad), so projecting onto each and dividing by its own squared length inverts
        // the mapping without a full matrix inverse.
        const float lx = rx.x * rx.x + rx.y * rx.y + rx.z * rx.z;
        const float ly = ry.x * ry.x + ry.y * ry.y + ry.z * ry.z;
        px = lx > 1e-12f ? (rx.x * d.x + rx.y * d.y + rx.z * d.z) / lx : 0.f;
        py = ly > 1e-12f ? (ry.x * d.x + ry.y * d.y + ry.z * d.z) / ly : 0.f;
        return true;
    }

    void Workspace::updateHover(BaseWidget *root, float wx, float wy) {
        if (!root->visible()) return;
        const bool inside = root->inside(wx, wy);
        if (inside != root->isHovered()) {
            root->setHovered(inside);
            if (inside) root->onMouseEnter();
            else root->onMouseLeave();
        }
        std::vector<std::shared_ptr<BaseWidget>> snapshot(root->children());
        for (auto& child : snapshot) {
            if (child) updateHover(child.get(), wx, wy);
        }
    }

    void Workspace::broadcastMouseMove(BaseWidget *root, float x, float y) {
        if (!root->visible()) return;
        root->onMouseMove(x, y);
        std::vector<std::shared_ptr<BaseWidget>> snapshot(root->children());
        for (auto& child : snapshot) {
            if (child) broadcastMouseMove(child.get(), x, y);
        }
    }

    void Workspace::broadcastMouseButton(BaseWidget *root, void (BaseWidget::*method)(int, float, float),
                                         int button, float x, float y) {
        if (!root->visible()) return;
        (root->*method)(button, x, y);
        std::vector<std::shared_ptr<BaseWidget>> snapshot(root->children());
        for (auto& child : snapshot) {
            if (child) broadcastMouseButton(child.get(), method, button, x, y);
        }
    }

    Workspace::Workspace() : m_key(++s_next_key) {
        m_panel.setShape(0.f, 0.f, 1920.f, 1080.f);
    }

    void Workspace::feedMousePosition(float x, float y) {
        float vx = (x - m_screen_x) / m_scale;
        float vy = (y - m_screen_y) / m_scale;
        vx = std::clamp(vx, 0.0f, m_virtual_w);
        vy = std::clamp(vy, 0.0f, m_virtual_h);
        m_mouse_position = {vx, vy, 0};

        // Original order: broadcast move first, then resolve
        // per-widget enter/exit transitions.
        broadcastMouseMove(&m_panel, vx, vy);
        updateHover(&m_panel, vx, vy);
    }

    void Workspace::feedMousePressed(uint64_t buttonHash) {
        int btn = input::MouseController::buttonIndexFromHash(buttonHash);
        if (btn < 0) return;
        float x = m_mouse_position.x;
        float y = m_mouse_position.y;

        broadcastMouseButton(&m_panel, &BaseWidget::onMousePress, btn, x, y);
    }

    void Workspace::feedMouseReleased(uint64_t buttonHash) {
        int btn = input::MouseController::buttonIndexFromHash(buttonHash);
        if (btn < 0) return;
        float x = m_mouse_position.x;
        float y = m_mouse_position.y;

        broadcastMouseButton(&m_panel, &BaseWidget::onMouseRelease, btn, x, y);
        // Wheel buttons (8/9) are not clicks.
        if (btn != 8 && btn != 9)
            broadcastMouseButton(&m_panel, &BaseWidget::onMouseClick, btn, x, y);
    }

    float Workspace::mouseX() const {
        return m_mouse_position.x;
    }

    float Workspace::mouseY() const {
        return m_mouse_position.y;
    }

    void Workspace::connectMouse(input::MouseController *mouse_controller) {
        m_mouse = mouse_controller;
    }

    void Workspace::disconnectMouse() {
        m_mouse = nullptr;
    }

    void Workspace::connectKeyboard() {
        m_keyboardConnected = true;
    }

    void Workspace::disconnectKeyboard() {
        m_keyboardConnected = false;
    }

    static void broadcastKeyEvent(BaseWidget* root, void (BaseWidget::*method)(uint64_t), uint64_t key) {
        if (!root->visible()) return;
        (root->*method)(key);
        std::vector<std::shared_ptr<BaseWidget>> snapshot(root->children());
        for (auto& child : snapshot) {
            if (child) broadcastKeyEvent(child.get(), method, key);
        }
    }

    static void broadcastEnterText(BaseWidget* root, const std::string& text) {
        if (!root->visible()) return;
        root->onEnterText(text);
        std::vector<std::shared_ptr<BaseWidget>> snapshot(root->children());
        for (auto& child : snapshot) {
            if (child) broadcastEnterText(child.get(), text);
        }
    }

    void Workspace::feedKeyPressed(uint64_t keyHash) {
        broadcastKeyEvent(&m_panel, &BaseWidget::onKeyPress, keyHash);
    }

    void Workspace::feedKeyReleased(uint64_t keyHash) {
        broadcastKeyEvent(&m_panel, &BaseWidget::onKeyRelease, keyHash);
        broadcastKeyEvent(&m_panel, &BaseWidget::onKeyClick, keyHash);
    }

    void Workspace::feedEnterText(const std::string& text) {
        broadcastEnterText(&m_panel, text);
    }

    static void broadcastAxis(BaseWidget* root, float dx, float dy) {
        if (!root->visible()) return;
        root->onAxisMove(dx, dy);
        std::vector<std::shared_ptr<BaseWidget>> snapshot(root->children());
        for (auto& child : snapshot) {
            if (child) broadcastAxis(child.get(), dx, dy);
        }
    }

    void Workspace::feedAxis(float dx, float dy) {
        broadcastAxis(&m_panel, dx, dy);
    }

    void Workspace::feedButtonPressed(uint64_t buttonHash) {
        broadcastKeyEvent(&m_panel, &BaseWidget::onButtonPress, buttonHash);
    }

    void Workspace::feedButtonReleased(uint64_t buttonHash) {
        // Release also produces a click, mirroring the key path (and Diesel's own
        // press/release/click triple, which has no press-target validation).
        broadcastKeyEvent(&m_panel, &BaseWidget::onButtonRelease, buttonHash);
        broadcastKeyEvent(&m_panel, &BaseWidget::onButtonClick, buttonHash);
    }
}
