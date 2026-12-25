#include "BaseWidget.hpp"

#include <algorithm>

#include "render/IRenderer.hpp"

namespace ui {
    BaseWidget *BaseWidget::parent() const {
        return m_parent;
    }

    BaseWidget *BaseWidget::child(const std::string &name) const {
        for (auto &c: m_children) {
            if (c->m_name == name) return c.get();
        }
        return nullptr;
    }

    BaseWidget *BaseWidget::childAt(int index) const {
        if (index >= 0 && index < static_cast<int>(m_children.size()))
            return m_children[index].get();
        return nullptr;
    }

    std::shared_ptr<BaseWidget> BaseWidget::sharedChild(const std::string &name) const {
        for (auto &c : m_children) {
            if (c->m_name == name) return c;
        }
        return nullptr;
    }

    std::shared_ptr<BaseWidget> BaseWidget::sharedChildAt(int index) const {
        if (index >= 0 && index < static_cast<int>(m_children.size()))
            return m_children[index];
        return nullptr;
    }

    void BaseWidget::setParent(BaseWidget *p) {
        m_parent = p;
    }

    void BaseWidget::addChild(std::shared_ptr<BaseWidget> child) {
        child->m_parent = this;
        child->shiftLayerRecursive(m_layer);
        m_children.push_back(std::move(child));
    }

    void BaseWidget::draw(render::IRenderer &r, float offsetX, float offsetY, float scale, float parentAlpha) {
        if (!m_visible) return;

        const float effectiveAlpha = m_alpha * parentAlpha;
        const float absX = offsetX + m_rect.x * scale;
        const float absY = offsetY + m_rect.y * scale;

        drawWidget(r, absX, absY, scale, effectiveAlpha);

        std::vector<BaseWidget *> sorted;
        sorted.reserve(m_children.size());
        for (auto &child: m_children) sorted.push_back(child.get());
        std::ranges::stable_sort(sorted,
                                 [](const BaseWidget *a, const BaseWidget *b) {
                                     return a->m_layer < b->m_layer;
                                 });

        const bool clipping = m_clip && m_rect.w > 0 && m_rect.h > 0;

        if (clipping)
            r.pushScissor(absX, absY, m_rect.w * scale, m_rect.h * scale);

        for (BaseWidget *child: sorted) {
            const bool rotated = child->m_rotationDeg != 0.f;
            if (clipping && rotated)
                r.popScissor();

            child->draw(r, absX, absY, scale, effectiveAlpha);

            if (clipping && rotated)
                r.pushScissor(absX, absY, m_rect.w * scale, m_rect.h * scale);
        }

        if (clipping)
            r.popScissor();
    }

    void BaseWidget::collect(std::vector<DrawCmd> &out, float offsetX, float offsetY,
                             float scale, float parentAlpha,
                             bool inClip, float cx, float cy, float cw, float ch) {
        if (!m_visible) return;

        const float effectiveAlpha = m_alpha * parentAlpha;
        const float absX = offsetX + m_rect.x * scale;
        const float absY = offsetY + m_rect.y * scale;

        // A rotated quad can't be clipped by an axis-aligned scissor, so (like the
        // recursive draw(), which pops the ancestor scissor around rotated children)
        // this widget and its subtree render unclipped.
        const bool rotated = m_rotationDeg != 0.f;
        const bool ownClip = inClip && !rotated;

        out.push_back({this, absX, absY, scale, effectiveAlpha, m_layer,
                       ownClip, cx, cy, cw, ch});

        // Resolve the scissor handed to the children: intersect this widget's own
        // clip rect (if it clips) with the inherited one.
        bool childClip = ownClip;
        float ncx = cx, ncy = cy, ncw = cw, nch = ch;
        if (!rotated && m_clip && m_rect.w > 0.f && m_rect.h > 0.f) {
            const float wx = absX, wy = absY, ww = m_rect.w * scale, wh = m_rect.h * scale;
            if (childClip) {
                const float nx = std::max(wx, cx);
                const float ny = std::max(wy, cy);
                const float nx2 = std::min(wx + ww, cx + cw);
                const float ny2 = std::min(wy + wh, cy + ch);
                ncx = nx; ncy = ny;
                ncw = std::max(0.f, nx2 - nx);
                nch = std::max(0.f, ny2 - ny);
            } else {
                ncx = wx; ncy = wy; ncw = ww; nch = wh;
            }
            childClip = true;
        }

        for (auto &child: m_children)
            if (child)
                child->collect(out, absX, absY, scale, effectiveAlpha,
                               childClip, ncx, ncy, ncw, nch);
    }

    void BaseWidget::addAnimation(std::function<bool(float)> tick) {
        if (tick) m_animations.push_back(std::move(tick));
    }

    void BaseWidget::updateAnimations(float dt) {
        if (!m_animations.empty()) {
            // Swap the list out so tickers that register new animations on this same
            // widget (a coroutine calling animate) append to a fresh list instead of
            // mutating the one we iterate.
            std::vector<std::function<bool(float)>> active;
            active.swap(m_animations);

            std::vector<std::function<bool(float)>> survivors;
            survivors.reserve(active.size());
            for (auto &tick: active) {
                if (tick && tick(dt))
                    survivors.push_back(std::move(tick));
            }
            // Keep animations registered during this tick, after the survivors.
            for (auto &added: m_animations) survivors.push_back(std::move(added));
            m_animations.swap(survivors);
        }

        // Snapshot children as shared_ptr so a ticker that removes a child from the tree
        // does not free it mid-traversal — it stays alive until this frame's walk ends.
        std::vector<std::shared_ptr<BaseWidget>> snap(m_children);
        for (auto &c: snap)
            if (c) c->updateAnimations(dt);
    }

    void BaseWidget::stopAnimations() {
        m_animations.clear();
    }

    void BaseWidget::setColor(const core::Color &c) { m_color = c; }
    const core::Color &BaseWidget::color() const { return m_color; }

    void BaseWidget::setVisible(bool v) { m_visible = v; }
    bool BaseWidget::visible() const { return m_visible; }

    void BaseWidget::setAlpha(float v) { m_alpha = v; }
    float BaseWidget::alpha() const { return m_alpha; }

    void BaseWidget::setLayer(int v) {
        int absolute = m_parent ? m_parent->m_layer + v : v;
        int delta = absolute - m_layer;
        m_layer = absolute;
        if (delta != 0) {
            for (auto &c : m_children)
                c->shiftLayerRecursive(delta);
        }
    }

    int BaseWidget::layer() const {
        if (m_parent) return m_layer - m_parent->m_layer;
        return m_layer;
    }

    int BaseWidget::worldLayer() const { return m_layer; }

    void BaseWidget::shiftLayerRecursive(int delta) {
        m_layer += delta;
        for (auto &c : m_children)
            c->shiftLayerRecursive(delta);
    }

    void BaseWidget::setName(const std::string &v) { m_name = v; }
    const std::string &BaseWidget::name() const { return m_name; }

    float BaseWidget::width() const { return m_rect.w; }
    float BaseWidget::height() const { return m_rect.h; }

    float BaseWidget::x() const { return m_rect.x; }
    float BaseWidget::y() const { return m_rect.y; }

    std::tuple<float, float> BaseWidget::size() const { return {m_rect.w, m_rect.h}; }
    std::tuple<float, float> BaseWidget::position() const { return {m_rect.x, m_rect.y}; }

    void BaseWidget::removeChild(BaseWidget *child) {
        m_children.erase(
            std::remove_if(m_children.begin(), m_children.end(),
                           [child](const std::shared_ptr<BaseWidget> &c) { return c.get() == child; }),
            m_children.end());
    }

    void BaseWidget::clearChildren() { m_children.clear(); }

    core::math::Quaternion BaseWidget::rotation() const { return m_rotation; }
    void BaseWidget::setRotation(core::math::Quaternion rotation) { m_rotation = rotation; }
    void BaseWidget::setRotationDeg(float deg) { m_rotationDeg = deg; }
    float BaseWidget::rotationDeg() const { return m_rotationDeg; }

    void BaseWidget::setHAlign(HAlign a) { m_halign = a; }
    HAlign BaseWidget::halign() const { return m_halign; }
    void BaseWidget::setVAlign(VAlign a) { m_valign = a; }
    VAlign BaseWidget::valign() const { return m_valign; }

    bool BaseWidget::alive() const { return m_alive; }
    void BaseWidget::hide() { m_visible = false; }
    void BaseWidget::show() { m_visible = true; }

    float BaseWidget::centerX() const { return m_rect.x + m_rect.w / 2; }
    float BaseWidget::centerY() const { return m_rect.y + height() / 2; }
    std::tuple<float, float> BaseWidget::center() const { return {centerX(), centerY()}; }

    float BaseWidget::right() const { return m_rect.x + m_rect.w; }
    float BaseWidget::bottom() const { return m_rect.y + height(); }
    float BaseWidget::top() const { return m_rect.y; }
    float BaseWidget::left() const { return m_rect.x; }

    bool BaseWidget::hasScript() const { return m_hasScript; }

    bool BaseWidget::inside(float px, float py) const {
        const float wx = worldX();
        const float wy = worldY();
        return px >= wx && px <= wx + m_rect.w && py >= wy && py <= wy + height();
    }

    int BaseWidget::numChildren() const { return static_cast<int>(m_children.size()); }

    int BaseWidget::maxChildLayer() const {
        int max = m_layer;
        for (auto &c: m_children)
            if (c->m_layer > max) max = c->m_layer;
        return max;
    }

    void BaseWidget::setShape(float x, float y, float w, float h) {
        m_rect.x = x;
        m_rect.y = y;
        setW(w);
        setH(h);
    }

    std::tuple<float, float, float, float> BaseWidget::shape() const {
        return {m_rect.x, m_rect.y, m_rect.w, m_rect.h};
    }

    void BaseWidget::setW(float v) {
        const float old = m_rect.w;
        const float delta = v - old;
        m_rect.w = v;
        const float ratio = old != 0.f ? v / old : 1.f;
        for (auto &c: m_children) {
            if (c->m_scaleH && old != 0.f) {
                // halign "scale": child position and size scale with the parent.
                c->setX(c->m_rect.x * ratio);
                c->setW(c->m_rect.w * ratio);
            } else if (c->m_layoutGrowH) {
                // "grow" fills the parent's full extent (Diesel), so reset the offset too —
                // not just the width. A grow child created with a non-zero x (e.g. the
                // perk-deck "(equipped)" subtitle at x=5) otherwise stays shifted and its
                // right edge overflows the parent's clip, scissoring the last glyph.
                c->m_rect.x = 0.f;
                c->setW(v);
            } else if (delta != 0.f) {
                if (c->m_halign == HAlign::Right) c->m_rect.x += delta;
                else if (c->m_halign == HAlign::Center) c->m_rect.x += delta * 0.5f;
            }
        }
    }

    void BaseWidget::setH(float v) {
        const float old = m_rect.h;
        const float delta = v - old;
        m_rect.h = v;
        const float ratio = old != 0.f ? v / old : 1.f;
        for (auto &c: m_children) {
            if (c->m_scaleV && old != 0.f) {
                // valign "scale": child position and size scale with the parent.
                c->setY(c->m_rect.y * ratio);
                c->setH(c->m_rect.h * ratio);
            } else if (c->m_layoutGrowV) {
                // Unlike the horizontal case, keep the child's y offset here: text widgets
                // are created with a small top padding (y=5) plus valign="grow", and that
                // padding is what visually centres a single text line inside its box (5px
                // above + 5px below in an M_FONT_SIZE+10 tall panel). Zeroing it pinned the
                // text to the very top of the selection brackets (perk-deck name looked
                // top-aligned). Only the height grows to fill the parent.
                c->setH(v);
            } else if (delta != 0.f) {
                if (c->m_valign == VAlign::Bottom) c->m_rect.y += delta;
                else if (c->m_valign == VAlign::Center) c->m_rect.y += delta * 0.5f;
            }
        }
    }

    void BaseWidget::setWidth(float v) { m_rect.w = v; }
    void BaseWidget::setHeight(float v) { m_rect.h = v; }
    void BaseWidget::setX(float v) { m_rect.x = v; }
    void BaseWidget::setY(float v) { m_rect.y = v; }

    void BaseWidget::setGrow(float x, float y) {
        setW(m_rect.w + x);
        setH(m_rect.h + y);
    }

    void BaseWidget::setRenderTemplate(const std::string &t) { m_renderTemplate = t; }
    const std::string &BaseWidget::renderTemplate() const { return m_renderTemplate; }

    void BaseWidget::setLayoutGrowH(bool v) { m_layoutGrowH = v; }
    void BaseWidget::setLayoutGrowV(bool v) { m_layoutGrowV = v; }
    void BaseWidget::setClip(bool v) { m_clip = v; }
    bool BaseWidget::clip() const { return m_clip; }

    float BaseWidget::worldX() const {
        float wx = m_rect.x;
        for (auto *p = m_parent; p; p = p->m_parent) wx += p->m_rect.x;
        return wx;
    }

    float BaseWidget::worldY() const {
        float wy = m_rect.y;
        for (auto *p = m_parent; p; p = p->m_parent) wy += p->m_rect.y;
        return wy;
    }

    void BaseWidget::onMouseMove(float x, float y) {
        if (m_onMouseMove) (m_onMouseMove)(this, x, y);
    }

    void BaseWidget::onMousePress(int button, float x, float y) {
        if (m_onMousePress) (m_onMousePress)(this, button, x, y);
    }

    void BaseWidget::onMouseRelease(int button, float x, float y) {
        if (m_onMouseRelease) (m_onMouseRelease)(this, button, x, y);
    }

    void BaseWidget::onMouseClick(int button, float x, float y) {
        if (m_onMouseClick) (m_onMouseClick)(this, button, x, y);
    }

    void BaseWidget::onMouseDoubleClick(int button, float x, float y) {
        if (m_onMouseDoubleClick) (m_onMouseDoubleClick)(this, button, x, y);
    }

    void BaseWidget::onMouseEnter() {
        if (m_onMouseEnter) (m_onMouseEnter)(this);
    }

    void BaseWidget::onMouseLeave() {
        if (m_onMouseLeave) (m_onMouseLeave)(this);
    }

    void BaseWidget::onAxisMove(float dx, float dy) {
        if (m_onAxisMove) (m_onAxisMove)(this, dx, dy);
    }

    bool BaseWidget::isHovered() const {
        return m_hovered;
    }

    void BaseWidget::setHovered(bool v) {
        m_hovered = v;
    }

    void BaseWidget::setOnMouseMoveCallback(std::function<void(BaseWidget *, float, float)> f) {
        m_onMouseMove = std::move(f);
    }

    void BaseWidget::setOnMousePressCallback(std::function<void(BaseWidget *, int, float, float)> f) {
        m_onMousePress = std::move(f);
    }

    void BaseWidget::setOnMouseReleaseCallback(std::function<void(BaseWidget *, int, float, float)> f) {
        m_onMouseRelease = std::move(f);
    }

    void BaseWidget::setOnMouseClickCallback(std::function<void(BaseWidget *, int, float, float)> f) {
        m_onMouseClick = std::move(f);
    }

    void BaseWidget::setOnMouseDoubleClickCallback(std::function<void(BaseWidget *, int, float, float)> f) {
        m_onMouseDoubleClick = std::move(f);
    }

    void BaseWidget::setOnMouseEnterCallback(std::function<void(BaseWidget *)> f) {
        m_onMouseEnter = std::move(f);
    }

    void BaseWidget::setOnMouseLeaveCallback(std::function<void(BaseWidget *)> f) {
        m_onMouseLeave = std::move(f);
    }

    void BaseWidget::setOnAxisMoveCallback(std::function<void(BaseWidget *, float, float)> f) {
        m_onAxisMove = std::move(f);
    }

    void BaseWidget::onKeyPress(uint64_t key) {
        if (m_onKeyPress) (m_onKeyPress)(this, key);
    }

    void BaseWidget::onKeyRelease(uint64_t key) {
        if (m_onKeyRelease) (m_onKeyRelease)(this, key);
    }

    void BaseWidget::onKeyClick(uint64_t key) {
        if (m_onKeyClick) (m_onKeyClick)(this, key);
    }

    void BaseWidget::onButtonPress(uint64_t button) {
        if (m_onButtonPress) (m_onButtonPress)(this, button);
    }

    void BaseWidget::onButtonRelease(uint64_t button) {
        if (m_onButtonRelease) (m_onButtonRelease)(this, button);
    }

    void BaseWidget::onButtonClick(uint64_t button) {
        if (m_onButtonClick) (m_onButtonClick)(this, button);
    }

    void BaseWidget::setOnButtonPressCallback(std::function<void(BaseWidget *, uint64_t)> f) {
        m_onButtonPress = std::move(f);
    }

    void BaseWidget::setOnButtonReleaseCallback(std::function<void(BaseWidget *, uint64_t)> f) {
        m_onButtonRelease = std::move(f);
    }

    void BaseWidget::setOnButtonClickCallback(std::function<void(BaseWidget *, uint64_t)> f) {
        m_onButtonClick = std::move(f);
    }

    void BaseWidget::onEnterText(const std::string& text) {
        if (m_onEnterText) (m_onEnterText)(this, text);
    }

    void BaseWidget::setOnKeyPressCallback(std::function<void(BaseWidget *, uint64_t)> f) {
        m_onKeyPress = std::move(f);
    }

    void BaseWidget::setOnKeyReleaseCallback(std::function<void(BaseWidget *, uint64_t)> f) {
        m_onKeyRelease = std::move(f);
    }

    void BaseWidget::setOnKeyClickCallback(std::function<void(BaseWidget *, uint64_t)> f) {
        m_onKeyClick = std::move(f);
    }

    void BaseWidget::setOnEnterTextCallback(std::function<void(BaseWidget *, const std::string&)> f) {
        m_onEnterText = std::move(f);
    }
}
