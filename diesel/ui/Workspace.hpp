#pragma once
#include <functional>
#include "PanelWidget.hpp"
#include "core/Math/Vector3.hpp"
#include "core/Math/Quaternion.hpp"
#include "input/MouseController.hpp"
#include "input/KeyboardController.hpp"

namespace render { class IRenderer; }

namespace ui::gui {

    class Gui;

    class Workspace {
        static int s_next_key;
        int m_key;
        PanelWidget m_panel;
        Gui* m_gui = nullptr;
        float m_screen_x = 0.f;
        float m_screen_y = 0.f;
        float m_scale = 1.f;
        float m_virtual_w = 1920.f;
        float m_virtual_h = 1080.f;
        bool m_visible = true;
        bool m_linked = false;
        std::function<bool(core::math::Vector3&, core::math::Quaternion&)> m_linkXform;
        core::math::Vector3 m_linkOffset;
        core::math::Vector3 m_linkX{1, 0, 0};
        core::math::Vector3 m_linkY{0, 1, 0};
        int m_billboard = 0;
        // Diesel mirrors a linked panel by flipping its pixel->world basis (a sign in the
        // set_world matrix), which is exactly where we apply it. Screen workspaces have no
        // mirrored path yet — the flags are stored and reported, nothing more.
        bool m_mirrorX = false;
        bool m_mirrorY = false;
        input::MouseController* m_mouse = nullptr;
        bool m_keyboardConnected = false;
        bool m_controllerConnected = false;
        bool m_relativeMouse = false;

        core::math::Vector3 m_mouse_position = {0, 0, 0};

        // Per-widget hover: matches the original engine, which AABB-tests the
        // cursor against every registered widget independently and keeps a
        // per-widget hovered flag (offset 0x98), firing enter/exit on
        // transition. See the engine notes.
        static void updateHover(BaseWidget* root, float x, float y);
        static void broadcastMouseMove(BaseWidget* root, float x, float y);
        static void broadcastMouseButton(BaseWidget* root, void (BaseWidget::*method)(int, float, float),
                                         int button, float x, float y);

    public:
        Workspace();

        void setScreen(float w, float h, float x, float y, float sw) {
            m_virtual_w = w;
            m_virtual_h = h;
            m_screen_x = x;
            m_screen_y = y;
            m_scale = sw / w;
            m_panel.setShape(0, 0, w, h);
        }

        // A linked workspace is anchored to a 3D object (Gui:create_linked_workspace)
        // and renders on a quad in world space, not in screen space. Until that 3D
        // pass exists, Gui::draw skips linked workspaces so their panel doesn't paint
        // across the whole screen as a flat overlay.
        void setLinked(float w, float h) {
            m_linked = true;
            m_virtual_w = w;
            m_virtual_h = h;
            m_scale = 1.f;
            m_panel.setShape(0, 0, w, h);
        }
        [[nodiscard]] bool isLinked() const { return m_linked; }

        // Anchor this linked workspace to a 3D object. xform yields the object's
        // current world position/rotation each frame; offset/xAxis/yAxis define the
        // quad in the object's local frame (origin = pos + rot*offset, edges = the
        // two axes). billboard mirrors the original BILLBOARD_* modes (0 = none).
        // Kept as a callback so this module stays decoupled from the world types.
        void setLink(std::function<bool(core::math::Vector3&, core::math::Quaternion&)> xform,
                     const core::math::Vector3& offset,
                     const core::math::Vector3& xAxis,
                     const core::math::Vector3& yAxis,
                     int billboard) {
            m_linkXform = std::move(xform);
            m_linkOffset = offset;
            m_linkX = xAxis;
            m_linkY = yAxis;
            m_billboard = billboard;
        }

        // Build the pixel→world matrix (16 floats, row-major, applied as mul(v,M))
        // mapping panel coords (0..w, 0..h) onto the anchored quad. Returns false if
        // not linked or no transform source is set. Multiply by the scene camera's
        // view-projection to get the clip transform for the GUI quad path.
        bool pixelToWorld(float out16[16]) const;

        void setMirrorX(bool v) { m_mirrorX = v; }
        void setMirrorY(bool v) { m_mirrorY = v; }
        [[nodiscard]] bool mirrorX() const { return m_mirrorX; }
        [[nodiscard]] bool mirrorY() const { return m_mirrorY; }

        // The workspace's footprint on screen, in screen pixels.
        [[nodiscard]] std::tuple<float, float, float, float> screenRect() const {
            return {m_screen_x, m_screen_y, m_scale * m_virtual_w, m_scale * m_virtual_h};
        }

        // Panel pixel (px, py) -> world point on the anchored quad. False when the
        // workspace is not linked or its transform source is gone.
        bool localToWorld(float px, float py, core::math::Vector3& out) const;
        // Scene point -> panel pixel, by projecting onto the quad's two edge axes. The
        // result is unclamped, so callers can tell how far outside the panel a point is.
        bool worldToLocal(const core::math::Vector3& world, float& px, float& py) const;
        // The quad's four corners in world space (lefttop, righttop, rightbottom,
        // leftbottom) — the input to screen_hull once a camera projects them.
        bool worldCorners(core::math::Vector3 out[4]) const;

        PanelWidget* panel() { return &m_panel; }
        [[nodiscard]] const PanelWidget* panel() const { return &m_panel; }
        [[nodiscard]] float width() const { return m_virtual_w; }
        [[nodiscard]] float height() const { return m_virtual_h; }
        [[nodiscard]] float w() const { return m_virtual_w; }
        [[nodiscard]] float h() const { return m_virtual_h; }
        void setVisible(bool v) { m_visible = v; }
        void show() { m_visible = true; }
        void hide() { m_visible = false; }
        [[nodiscard]] bool visible() const { return m_visible; }
        [[nodiscard]] int key() const { return m_key; }
        [[nodiscard]] float screenX() const { return m_screen_x; }
        [[nodiscard]] float screenY() const { return m_screen_y; }
        [[nodiscard]] float screenWidth() const { return m_scale * m_virtual_w; }
        [[nodiscard]] float scale() const { return m_scale; }
        Gui* gui() { return m_gui; }
        [[nodiscard]] bool alive() const { return true; }

        void draw(render::IRenderer& r) {
            if (!m_visible) return;
            m_panel.draw(r, m_screen_x, m_screen_y, m_scale, 1.0f);
        }

        void attachGui(Gui* g) { m_gui = g; }

        void feedMousePosition(float x, float y);
        void feedMousePressed(uint64_t buttonHash);
        void feedMouseReleased(uint64_t buttonHash);
        float mouseX() const;
        float mouseY() const;
        [[nodiscard]] bool hasConnectedMouse() const { return m_mouse != nullptr; }
        void connectMouse(input::MouseController* mouse_controller);
        void disconnectMouse();

        [[nodiscard]] bool hasConnectedKeyboard() const { return m_keyboardConnected; }
        void connectKeyboard();
        void disconnectKeyboard();
        void feedKeyPressed(uint64_t keyHash);
        void feedKeyReleased(uint64_t keyHash);
        void feedEnterText(const std::string& text);

        // Diesel's absolute/relative mouse modes: absolute feeds a cursor position,
        // relative feeds deltas. We always receive absolute positions from the platform,
        // so the flag is recorded for scripts that read it back.
        void setRelativeMouse(bool v) { m_relativeMouse = v; }
        [[nodiscard]] bool relativeMouse() const { return m_relativeMouse; }

        void connectController() { m_controllerConnected = true; }
        void disconnectController() { m_controllerConnected = false; }
        [[nodiscard]] bool hasConnectedController() const { return m_controllerConnected; }
        void feedAxis(float dx, float dy);
        void feedButtonPressed(uint64_t buttonHash);
        void feedButtonReleased(uint64_t buttonHash);
    };
}
