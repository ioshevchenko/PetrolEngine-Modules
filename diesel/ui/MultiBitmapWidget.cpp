#include "MultiBitmapWidget.hpp"

#include <algorithm>

namespace ui {
    void MultiBitmapWidget::syncTexture() {
        if (m_images.empty()) return;
        const int idx = std::clamp(m_frame, 0, static_cast<int>(m_images.size()) - 1);
        setTexture(m_images[static_cast<size_t>(idx)]);
    }

    void MultiBitmapWidget::ensureTick() {
        if (m_tickRegistered) return;
        m_tickRegistered = true;
        // The ticker outlives nothing: animations are owned by this widget and dropped with
        // it, so capturing `this` is safe. It stays registered while the widget lives and
        // simply does nothing while paused.
        addAnimation([this](const float dt) {
            if (!m_playing || m_images.size() < 2) return true;
            m_accum += dt;
            const float step = 1.f / m_fps;
            while (m_accum >= step) {
                m_accum -= step;
                ++m_frame;
                if (m_frame >= static_cast<int>(m_images.size())) {
                    m_frame = 0;
                    ++m_loopsDone;
                    if (m_loopCount > 0 && m_loopsDone >= m_loopCount) {
                        m_frame = static_cast<int>(m_images.size()) - 1;
                        m_playing = false;
                        break;
                    }
                }
            }
            syncTexture();
            return true;
        });
    }

    void MultiBitmapWidget::setImages(std::vector<std::string> images) {
        m_images = std::move(images);
        m_frame = 0;
        m_accum = 0.f;
        m_loopsDone = 0;
        syncTexture();
        ensureTick();
    }

    void MultiBitmapWidget::gotoFrame(const int frame) {
        if (m_images.empty()) { m_frame = 0; return; }
        m_frame = std::clamp(frame, 0, static_cast<int>(m_images.size()) - 1);
        m_accum = 0.f;
        syncTexture();
    }

    void MultiBitmapWidget::gotoTime(const float seconds) {
        if (m_images.empty()) return;
        gotoFrame(static_cast<int>(seconds * m_fps));
    }

    void MultiBitmapWidget::play() {
        m_playing = true;
        m_loopsDone = 0;
        ensureTick();
    }

    void MultiBitmapWidget::pause() { m_playing = false; }

    void MultiBitmapWidget::rewind() {
        m_frame = 0;
        m_accum = 0.f;
        m_loopsDone = 0;
        syncTexture();
    }
}
