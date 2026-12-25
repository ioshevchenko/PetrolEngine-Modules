#pragma once
#include <memory>

#include "BitmapWidget.hpp"
#include "video/VideoDecoder.hpp"

namespace ui {
    // A bitmap whose texture is a decoded video frame. Mirrors Diesel's video
    // GuiObject (binkw32-backed there; FFmpeg/Bink here). The decoded frame is
    // pushed into the renderer as a dynamic texture each frame and drawn through
    // the normal BitmapWidget path. See src/video/VideoDecoder.hpp.
    class VideoWidget : public BitmapWidget {
        std::unique_ptr<video::VideoDecoder> m_decoder;
        std::string m_videoPath;
        std::string m_texName;   // synthetic texture name registered in the renderer
        double m_time = 0.0;     // playback position, seconds
        bool m_playing = false;
        bool m_tickerRegistered = false;
        bool m_useBinkWait = false;
        bool m_uploaded = false; // has the current frame been pushed to the GPU yet
        float m_volumeGain = 1.f;
        int m_loopCount = 0;

    public:
        VideoWidget();
        ~VideoWidget() override;

        void drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) override;

        void play();
        void pause();
        void rewind();
        void gotoFrame(int frame);
        void gotoTime(float t);
        void setVideo(const std::string &path);

        [[nodiscard]] float videoWidth() const;
        [[nodiscard]] float videoHeight() const;
        [[nodiscard]] float length() const;
        [[nodiscard]] int frames() const;
        [[nodiscard]] int frameNum() const;
        [[nodiscard]] int currentFrame() const;
        [[nodiscard]] int loopCount() const { return m_loopCount; }
        void setVolumeGain(float g) { m_volumeGain = g; }
        void setUseBinkWait(bool v) { m_useBinkWait = v; }
    };
}
