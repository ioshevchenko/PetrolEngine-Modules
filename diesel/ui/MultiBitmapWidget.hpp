#pragma once
#include <string>
#include <vector>

#include "BitmapWidget.hpp"

namespace ui {
    // gui::MultiBitmap — a bitmap over a list of images with frame playback
    // (dsl_gui::WorkspaceMultiBitmap). Diesel drives it off the gui's own clock; we drive
    // it off the widget animation tick, which Gui::update already runs once per frame.
    class MultiBitmapWidget : public BitmapWidget {
        std::vector<std::string> m_images;
        int m_frame = 0;
        float m_fps = 30.f;
        float m_accum = 0.f;
        bool m_playing = false;
        int m_loopCount = 0;      // 0 = loop forever
        int m_loopsDone = 0;
        bool m_tickRegistered = false;

        void syncTexture();
        void ensureTick();

    public:
        void setImages(std::vector<std::string> images);
        [[nodiscard]] const std::vector<std::string> &images() const { return m_images; }
        [[nodiscard]] int frames() const { return static_cast<int>(m_images.size()); }

        [[nodiscard]] int currentFrame() const { return m_frame; }
        void gotoFrame(int frame);
        void gotoTime(float seconds);

        void play();
        void pause();
        void rewind();
        [[nodiscard]] bool playing() const { return m_playing; }

        void setFrameRate(float fps) { m_fps = fps > 0.f ? fps : 30.f; }
        [[nodiscard]] float frameRate() const { return m_fps; }

        void setLoopCount(int n) { m_loopCount = n; m_loopsDone = 0; }
        [[nodiscard]] int loopCount() const { return m_loopCount; }
    };
}
