#include "Gui.hpp"
#include "render/IRenderer.hpp"
#include <algorithm>

namespace ui::gui {

    Workspace* Gui::createScreenWorkspace() {
        m_workspaces.push_back(std::make_shared<Workspace>());
        m_workspaces.back()->attachGui(this);
        return m_workspaces.back().get();
    }

    Workspace* Gui::createScaledScreenWorkspace() {
        m_workspaces.push_back(std::make_shared<Workspace>());
        m_workspaces.back()->attachGui(this);
        return m_workspaces.back().get();
    }

    Workspace* Gui::createLinkedWorkspace(float w, float h) {
        m_workspaces.push_back(std::make_shared<Workspace>());
        m_workspaces.back()->attachGui(this);
        m_workspaces.back()->setLinked(w, h);
        return m_workspaces.back().get();
    }

    void Gui::destroyWorkspace(Workspace* ws) {
        if (m_dispatching > 0) {
            for (auto& p : m_workspaces)
                if (p.get() == ws) { p.reset(); return; }
        } else {
            std::erase_if(m_workspaces,
                          [ws](const std::shared_ptr<Workspace>& p) { return p.get() == ws; });
        }
    }

    void Gui::flushPendingDestroys() {
        std::erase_if(m_workspaces,
                      [](const std::shared_ptr<Workspace>& p) { return !p; });
    }

    void Gui::update(float dt) {
        // Mirror the input-dispatch guard: a ticking animation may create/destroy
        // workspaces, so snapshot and defer destroys until the walk completes.
        ++m_dispatching;
        std::vector<std::shared_ptr<Workspace>> snap(m_workspaces);
        for (auto& ws : snap)
            if (ws) ws->panel()->updateAnimations(dt);
        if (--m_dispatching == 0) flushPendingDestroys();
    }

    void Gui::draw(render::IRenderer& r) const {
        // The original engine renders every GUI atom in ONE global layer order
        // (dsl_gui::AtomMerger), not workspace-by-workspace: a widget's absolute
        // layer alone decides its z, regardless of which workspace it lives in.
        // That is why a fullscreen blur backdrop at layer 50 sits below dialog
        // content at higher layers (in a different workspace), and the
        // MOUSE_LAYER (1200) cursor — whose workspace is created early at boot —
        // still lands on top without special-casing. So: collect every widget
        // across all (non-linked) workspaces with its absolute transform/clip,
        // stable-sort by layer, then draw in that order. See the engine notes.
        std::vector<BaseWidget::DrawCmd> cmds;
        for (auto& ws : m_workspaces) {
            if (!ws || !ws->visible() || ws->isLinked()) continue;
            auto* panel = ws->panel();
            if (!panel->visible()) continue;
            panel->collect(cmds, ws->screenX(), ws->screenY(), ws->scale(), 1.0f,
                           false, 0.f, 0.f, 0.f, 0.f);
        }

        std::ranges::stable_sort(cmds,
                                 [](const BaseWidget::DrawCmd& a, const BaseWidget::DrawCmd& b) {
                                     return a.layer < b.layer;
                                 });
        for (auto& c : cmds) {
            if (c.clip) r.pushScissor(c.clipX, c.clipY, c.clipW, c.clipH);
            c.widget->drawWidget(r, c.absX, c.absY, c.scale, c.alpha);
            if (c.clip) r.popScissor();
        }
    }

    void Gui::drawLinked(render::IRenderer& r, const float viewProj16[16]) const {
        // clip = pixelToWorld * viewProj (row-major, mul(v, M) convention — same as the
        // mesh MVP = model * viewProj used by the scene geometry).
        auto mat4mul = [](const float* A, const float* B, float* O) {
            for (int row = 0; row < 4; ++row)
                for (int col = 0; col < 4; ++col)
                    O[row * 4 + col] =
                        A[row * 4 + 0] * B[0 * 4 + col] +
                        A[row * 4 + 1] * B[1 * 4 + col] +
                        A[row * 4 + 2] * B[2 * 4 + col] +
                        A[row * 4 + 3] * B[3 * 4 + col];
        };

        for (auto& ws : m_workspaces) {
            if (!ws || !ws->isLinked() || !ws->visible()) continue;
            if (!ws->panel()->visible()) continue;
            float p2w[16];
            if (!ws->pixelToWorld(p2w)) continue;
            float clip[16];
            mat4mul(p2w, viewProj16, clip);
            r.pushTransform(clip);
            // These panels sit in the world, so they have to be occluded by it. Screen GUI keeps
            // depth testing off, which is why this is scoped to the linked pass only.
            r.setWorldSpaceGui(true);
            ws->draw(r);
            r.setWorldSpaceGui(false);
            r.popTransform();
        }
    }

    void Gui::feedMousePosition(const float x, const float y) {
        ++m_dispatching;
        std::vector<std::shared_ptr<Workspace>> snap(m_workspaces);
        for (auto& ws : snap)
            if (ws && ws->hasConnectedMouse()) ws->feedMousePosition(x, y);
        if (--m_dispatching == 0) flushPendingDestroys();
    }

    void Gui::feedMousePressed(const uint64_t hash) {
        ++m_dispatching;
        std::vector<std::shared_ptr<Workspace>> snap(m_workspaces);
        for (auto& ws : snap)
            if (ws && ws->hasConnectedMouse()) ws->feedMousePressed(hash);
        if (--m_dispatching == 0) flushPendingDestroys();
    }

    void Gui::feedMouseReleased(const uint64_t hash) {
        ++m_dispatching;
        std::vector<std::shared_ptr<Workspace>> snap(m_workspaces);
        for (auto& ws : snap)
            if (ws && ws->hasConnectedMouse()) ws->feedMouseReleased(hash);
        if (--m_dispatching == 0) flushPendingDestroys();
    }

    void Gui::feedKeyPressed(const uint64_t hash) {
        ++m_dispatching;
        std::vector<std::shared_ptr<Workspace>> snap(m_workspaces);
        for (auto& ws : snap)
            if (ws && ws->hasConnectedKeyboard()) ws->feedKeyPressed(hash);
        if (--m_dispatching == 0) flushPendingDestroys();
    }

    void Gui::feedKeyReleased(const uint64_t hash) {
        ++m_dispatching;
        std::vector<std::shared_ptr<Workspace>> snap(m_workspaces);
        for (auto& ws : snap)
            if (ws && ws->hasConnectedKeyboard()) ws->feedKeyReleased(hash);
        if (--m_dispatching == 0) flushPendingDestroys();
    }

    void Gui::feedEnterText(const std::string& text) {
        ++m_dispatching;
        std::vector<std::shared_ptr<Workspace>> snap(m_workspaces);
        for (auto& ws : snap)
            if (ws && ws->hasConnectedKeyboard()) ws->feedEnterText(text);
        if (--m_dispatching == 0) flushPendingDestroys();
    }
}
