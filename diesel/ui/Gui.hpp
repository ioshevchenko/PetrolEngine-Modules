#pragma once
#include <memory>
#include <vector>
#include "Workspace.hpp"
#include "world/ISceneGui.hpp"

namespace render { class IRenderer; }

namespace ui::gui {

    class Gui : public core::ISceneGui {
        std::vector<std::shared_ptr<Workspace>> m_workspaces;
        int m_dispatching = 0;

        void flushPendingDestroys();

    public:
        Workspace* createScreenWorkspace();
        Workspace* createScaledScreenWorkspace();
        // Workspace anchored to a 3D object; built and owned like any other but
        // rendered in world space, so it's excluded from the 2D screen draw pass.
        Workspace* createLinkedWorkspace(float w, float h);
        void destroyWorkspace(Workspace* ws);

        // Per-frame tick: advances every workspace's widget animations by dt.
        void update(float dt) override;

        void draw(render::IRenderer& r) const;
        // Draw the linked (world-anchored) workspaces. Called from the scene pass with
        // the camera's view-projection (16 floats, row-major). Each panel is mapped onto
        // its world quad via pixelToWorld × viewProj and drawn through the renderer's
        // transform stack, so it gets scene depth/perspective. Skipped by draw().
        void drawLinked(render::IRenderer& r, const float viewProj16[16]) const override;
        void reset() override { m_workspaces.clear(); }
        void feedMousePosition(float x, float y);
        void feedMousePressed(uint64_t hash);
        void feedMouseReleased(uint64_t hash);
        void feedKeyPressed(uint64_t hash);
        void feedKeyReleased(uint64_t hash);
        void feedEnterText(const std::string& text);
    };
}
