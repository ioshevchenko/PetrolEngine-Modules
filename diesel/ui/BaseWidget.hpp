#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "core/Color.hpp"
#include "Rect.hpp"
#include "core/Math/Quaternion.hpp"

namespace render {
    class IRenderer;
}

namespace ui {
    enum class HAlign { Left, Center, Right };

    enum class VAlign { Top, Center, Bottom };

    class BaseWidget {
    protected:
        BaseWidget *m_parent = nullptr;
        void shiftLayerRecursive(int delta);

        int m_layer = 0;
        bool m_visible = true;
        float m_alpha = 1.f;
        gui::Rect m_rect;
        core::math::Quaternion m_rotation;
        float m_rotationDeg = 0.f;
        std::string m_name;
        std::string m_renderTemplate;
        bool m_layoutGrowH = false;
        bool m_layoutGrowV = false;
        // Diesel halign/valign "scale": on a parent resize the child's position AND
        // size scale by the parent's size ratio (distinct from "grow", which forces the
        // child to the parent's full extent). See setW/setH.
        bool m_scaleH = false;
        bool m_scaleV = false;
        bool m_clip = true;
        core::Color m_color{1.f, 1.f, 1.f, 1.f};
        HAlign m_halign = HAlign::Left;
        VAlign m_valign = VAlign::Top;
        std::vector<std::shared_ptr<BaseWidget> > m_children;
        bool m_alive = true;
        bool m_hasScript = false;

        std::function<void(BaseWidget *, float, float)> m_onMouseMove;
        std::function<void(BaseWidget *)> m_onMouseEnter;
        std::function<void(BaseWidget *)> m_onMouseLeave;
        std::function<void(BaseWidget *, int, float, float)> m_onMousePress;
        std::function<void(BaseWidget *, int, float, float)> m_onMouseRelease;
        std::function<void(BaseWidget *, int, float, float)> m_onMouseClick;
        std::function<void(BaseWidget *, int, float, float)> m_onMouseDoubleClick;
        std::function<void(BaseWidget *, float, float)> m_onAxisMove;
        std::function<void(BaseWidget *, uint64_t)> m_onKeyPress;
        std::function<void(BaseWidget *, uint64_t)> m_onKeyRelease;
        std::function<void(BaseWidget *, uint64_t)> m_onKeyClick;
        std::function<void(BaseWidget *, const std::string&)> m_onEnterText;
        // Controller buttons travel the same idstring path as keys in Diesel, but through
        // their own callback set (button_press/release/click on the panel binding).
        std::function<void(BaseWidget *, uint64_t)> m_onButtonPress;
        std::function<void(BaseWidget *, uint64_t)> m_onButtonRelease;
        std::function<void(BaseWidget *, uint64_t)> m_onButtonClick;

        bool m_hovered = false;

        // Active per-frame animations. Each ticker is resumed once per frame with the
        // frame dt and returns true while still running, false when finished (so it is
        // dropped). Stored as type-erased std::function so the ui module stays free of
        // sol2 — the scripting layer wraps a Lua coroutine inside one of these. Lifetime
        // is tied to the widget: destroying the widget drops its animations.
        std::vector<std::function<bool(float)>> m_animations;

    public:
        virtual ~BaseWidget() = default;

        [[nodiscard]] BaseWidget *parent() const;

        [[nodiscard]] BaseWidget *child(const std::string &name) const;

        [[nodiscard]] BaseWidget *childAt(int index) const;

        [[nodiscard]] std::shared_ptr<BaseWidget> sharedChild(const std::string &name) const;

        [[nodiscard]] std::shared_ptr<BaseWidget> sharedChildAt(int index) const;

        void setParent(BaseWidget *p);

        void addChild(std::shared_ptr<BaseWidget> child);

        void draw(render::IRenderer &r, float offsetX, float offsetY, float scale, float parentAlpha);

        // Flattened draw record produced by collect(): one widget with its absolute
        // transform, alpha, sort layer and resolved (already-intersected) scissor.
        struct DrawCmd {
            BaseWidget *widget;
            float absX, absY, scale, alpha;
            int layer;
            bool clip;
            float clipX, clipY, clipW, clipH;
        };

        // Append this subtree's widgets to `out` (depth-first) with absolute
        // transform/alpha and the resolved scissor, instead of drawing. The caller
        // stable-sorts the whole list by `layer` and issues drawWidget in that order,
        // so every GUI atom across all workspaces shares ONE global layer order — as
        // the original engine does (a fullscreen blur at layer 50 sits below content
        // at higher layers no matter which workspace each lives in, and the
        // MOUSE_LAYER cursor lands on top without special-casing). See
        // the engine notes Rotated widgets opt out of the axis-aligned scissor.
        void collect(std::vector<DrawCmd> &out, float offsetX, float offsetY,
                     float scale, float parentAlpha,
                     bool inClip, float clipX, float clipY, float clipW, float clipH);

        // Register a per-frame animation ticker on this widget (see m_animations).
        void addAnimation(std::function<bool(float)> tick);

        // Tick this widget's animations with dt, dropping finished ones, then recurse
        // into children (each kept alive for the call so a ticker may safely remove it).
        void updateAnimations(float dt);

        // Drop all animations on this widget (panel:stop()).
        void stopAnimations();

        void setColor(const core::Color &c);

        [[nodiscard]] const core::Color &color() const;

        void setVisible(bool v);

        [[nodiscard]] bool visible() const;

        void setAlpha(float v);

        [[nodiscard]] float alpha() const;

        void setLayer(int v);

        [[nodiscard]] int layer() const;

        [[nodiscard]] int worldLayer() const;

        void setName(const std::string &v);

        [[nodiscard]] const std::string &name() const;

        [[nodiscard]] float width() const;

        [[nodiscard]] virtual float height() const;

        [[nodiscard]] float x() const;

        [[nodiscard]] float y() const;

        [[nodiscard]] std::tuple<float, float> size() const;

        [[nodiscard]] std::tuple<float, float> position() const;

        void removeChild(BaseWidget *child);

        void clearChildren();

        [[nodiscard]] core::math::Quaternion rotation() const;

        void setRotation(core::math::Quaternion rotation);

        void setRotationDeg(float deg);

        [[nodiscard]] float rotationDeg() const;

        void setHAlign(HAlign a);

        [[nodiscard]] HAlign halign() const;

        void setVAlign(VAlign a);

        [[nodiscard]] VAlign valign() const;

        [[nodiscard]] bool alive() const;

        void hide();

        void show();

        [[nodiscard]] float centerX() const;

        [[nodiscard]] float centerY() const;

        [[nodiscard]] std::tuple<float, float> center() const;

        [[nodiscard]] float right() const;

        [[nodiscard]] float bottom() const;

        [[nodiscard]] float top() const;

        [[nodiscard]] float left() const;

        [[nodiscard]] bool hasScript() const;
        // Marks that this widget (a <gui> root panel) carries a Lua <script>. HUDManager:setup/load_hud
        // gate on panel:has_script() before invoking the script's setup()/get_bounding_box_list(), so
        // this must be true for HUD .gui scripts to run (e.g. mission briefing setup).
        void setHasScript(bool b) { m_hasScript = b; }

        [[nodiscard]] bool inside(float px, float py) const;

        [[nodiscard]] int numChildren() const;
        [[nodiscard]] const std::vector<std::shared_ptr<BaseWidget>>& children() const { return m_children; }

        [[nodiscard]] int maxChildLayer() const;

        void setShape(float x, float y, float w, float h);

        [[nodiscard]] std::tuple<float, float, float, float> shape() const;

        virtual void setW(float v);

        virtual void setH(float v);

        void setWidth(float v);

        void setHeight(float v);

        void setX(float v);

        void setY(float v);

        void setGrow(float x, float y);

        void setRenderTemplate(const std::string &t);

        [[nodiscard]] const std::string &renderTemplate() const;

        void setLayoutGrowH(bool v);

        void setLayoutGrowV(bool v);

        void setScaleH(bool v) { m_scaleH = v; }

        void setScaleV(bool v) { m_scaleV = v; }

        void setClip(bool v);

        [[nodiscard]] bool clip() const;

        [[nodiscard]] float worldX() const;

        [[nodiscard]] float worldY() const;

        virtual void drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) = 0;

        void onMouseMove(float x, float y);

        void onMousePress(int button, float x, float y);

        void onMouseRelease(int button, float x, float y);

        void onMouseClick(int button, float x, float y);

        void onMouseDoubleClick(int button, float x, float y);

        void onMouseEnter();

        void onMouseLeave();

        void onAxisMove(float dx, float dy);

        void onKeyPress(uint64_t key);
        void onKeyRelease(uint64_t key);
        void onKeyClick(uint64_t key);
        void onEnterText(const std::string& text);

        void onButtonPress(uint64_t button);
        void onButtonRelease(uint64_t button);
        void onButtonClick(uint64_t button);

        bool isHovered() const;

        void setHovered(bool v);

        void setOnMouseMoveCallback(std::function<void(BaseWidget *, float, float)> f);

        void setOnMousePressCallback(std::function<void(BaseWidget *, int, float, float)> f);

        void setOnMouseReleaseCallback(std::function<void(BaseWidget *, int, float, float)> f);

        void setOnMouseClickCallback(std::function<void(BaseWidget *, int, float, float)> f);

        void setOnMouseDoubleClickCallback(std::function<void(BaseWidget *, int, float, float)> f);

        void setOnMouseEnterCallback(std::function<void(BaseWidget *)> f);

        void setOnMouseLeaveCallback(std::function<void(BaseWidget *)> f);

        void setOnAxisMoveCallback(std::function<void(BaseWidget *, float, float)> f);

        void setOnKeyPressCallback(std::function<void(BaseWidget *, uint64_t)> f);
        void setOnKeyReleaseCallback(std::function<void(BaseWidget *, uint64_t)> f);
        void setOnKeyClickCallback(std::function<void(BaseWidget *, uint64_t)> f);
        void setOnEnterTextCallback(std::function<void(BaseWidget *, const std::string&)> f);
        void setOnButtonPressCallback(std::function<void(BaseWidget *, uint64_t)> f);
        void setOnButtonReleaseCallback(std::function<void(BaseWidget *, uint64_t)> f);
        void setOnButtonClickCallback(std::function<void(BaseWidget *, uint64_t)> f);
    };
}
