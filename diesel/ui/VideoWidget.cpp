#include "VideoWidget.hpp"

#include <atomic>
#include <cstdio>

#include "render/IRenderer.hpp"
#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"

namespace ui {
    // Monotonic id so each setVideo() gets a fresh dynamic-texture name (the frame
    // size may differ between videos; a unique name avoids stale cache entries).
    static std::atomic<uint64_t> s_videoTexCounter{0};

    VideoWidget::VideoWidget() = default;
    VideoWidget::~VideoWidget() = default;

    void VideoWidget::setVideo(const std::string &path) {
        m_videoPath = path;
        m_time = 0.0;
        m_loopCount = 0;
        m_uploaded = false;
        m_decoder = std::make_unique<video::VideoDecoder>();
        std::printf("[video] setVideo('%s')\n", path.c_str());

        // .movie resources live in the bundles, keyed by Hash64(name)/Hash64("movie").
        auto *pm = core::manager::PackageManager::instance();
        if (pm) {
            const uint64_t pathHash = core::math::Hash64::hashString(path, 0);
            const uint64_t extHash = core::math::Hash64::hashString("movie", 0);
            auto bytes = pm->read(pathHash, extHash);
            if (!bytes || bytes->empty()) {
                std::printf("[video]   no bytes for '%s' (ext 'movie' / bundle not loaded?)\n",
                            path.c_str());
            } else if (m_decoder->open(*bytes)) {
                m_texName = "__video__" + std::to_string(s_videoTexCounter++);
                setTexture(m_texName);
                setTextureSourceSize(static_cast<float>(m_decoder->width()),
                                     static_cast<float>(m_decoder->height()));
                std::printf("[video]   opened %dx%d, %d frames, %.2fs @ %.2ffps\n",
                            m_decoder->width(), m_decoder->height(), m_decoder->frameCount(),
                            m_decoder->duration(), m_decoder->fps());
            } else {
                std::printf("[video]   %zu bytes read but decode/open failed "
                            "(ffmpeg bink decoder missing or not raw Bink)\n", bytes->size());
            }
        }

        if (!m_decoder->valid()) {
            m_decoder.reset();
            return;
        }

        // Drive playback time from the per-frame animation tick (the engine's dt
        // source). Registered once; the closure is dropped when the widget dies.
        if (!m_tickerRegistered) {
            m_tickerRegistered = true;
            addAnimation([this](float dt) -> bool {
                if (m_playing && m_decoder) {
                    m_time += dt;
                    const double dur = m_decoder->duration();
                    if (dur > 0.0 && m_time >= dur) {
                        // Loop: wrap and count, matching the menu's looping videos.
                        m_time -= dur;
                        if (m_time < 0.0 || m_time >= dur) m_time = 0.0;
                        ++m_loopCount;
                    }
                }
                return true; // persist for the widget's lifetime
            });
        }
    }

    void VideoWidget::drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) {
        if (m_decoder && m_decoder->valid()) {
            // Decode/seek to the current playback time, then push the frame as a
            // dynamic texture (decode + GPU upload both happen on the render thread).
            const bool changed = m_decoder->frameAt(m_time);
            if ((changed || !m_uploaded) && m_decoder->rgba()) {
                r.updateDynamicTexture(m_texName, m_decoder->width(), m_decoder->height(),
                                       m_decoder->rgba());
                m_uploaded = true;
            }
        }
        BitmapWidget::drawWidget(r, absX, absY, scale, effectiveAlpha);
    }

    void VideoWidget::play() { m_playing = true; }
    void VideoWidget::pause() { m_playing = false; }

    void VideoWidget::rewind() {
        m_time = 0.0;
        if (m_decoder) m_decoder->rewind();
    }

    void VideoWidget::gotoFrame(int frame) {
        if (m_decoder && m_decoder->fps() > 0.0)
            m_time = frame / m_decoder->fps();
    }

    void VideoWidget::gotoTime(float t) { m_time = t; }

    float VideoWidget::videoWidth() const {
        return m_decoder ? static_cast<float>(m_decoder->width()) : width();
    }
    float VideoWidget::videoHeight() const {
        return m_decoder ? static_cast<float>(m_decoder->height()) : height();
    }
    float VideoWidget::length() const {
        return m_decoder ? static_cast<float>(m_decoder->duration()) : 0.f;
    }
    int VideoWidget::frames() const { return m_decoder ? m_decoder->frameCount() : 0; }
    int VideoWidget::frameNum() const { return m_decoder ? m_decoder->currentFrame() : 0; }
    int VideoWidget::currentFrame() const { return m_decoder ? m_decoder->currentFrame() : 0; }
}
