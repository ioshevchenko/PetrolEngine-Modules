#pragma once
#include "BaseWidget.hpp"
#include "render/IRenderer.hpp"

namespace ui {
    class BitmapWidget : public BaseWidget {
        std::string m_texture;
        gui::Rect m_texture_rect;
        bool m_hasTextureCoords = false;
        bool m_wrapMode = false;
        render::BlendMode m_blendMode = render::BlendMode::Normal;
        // The texture's source pixel size, cached when the texture is assigned.
        // texture_width()/texture_height() report this (the texture, like Diesel's
        // native getter), not the display rect — menu fit code reads them after the
        // widget has already been resized.
        float m_textureW = 0.f;
        float m_textureH = 0.f;

    public:
        void setTextureSourceSize(float w, float h) { m_textureW = w; m_textureH = h; }
        [[nodiscard]] float textureSourceWidth() const { return m_textureW; }
        [[nodiscard]] float textureSourceHeight() const { return m_textureH; }

        void drawWidget(render::IRenderer &r, float absX, float absY, float scale, float effectiveAlpha) override;

        void setTexture(const std::string &texture);
        [[nodiscard]] const std::string &texture() const;

        void setTextureRect(const gui::Rect &rect);
        [[nodiscard]] gui::Rect textureRect() const;

        void setTextureCoordinates(float tlX, float tlY, float trX, float trY,
                                   float blX, float blY, float brX, float brY);

        [[nodiscard]] float textureWidth() const;
        [[nodiscard]] float textureHeight() const;

        void setWrapMode(bool wrap) { m_wrapMode = wrap; }
        [[nodiscard]] bool wrapMode() const { return m_wrapMode; }

        void setBlendMode(render::BlendMode b) { m_blendMode = b; }
        [[nodiscard]] render::BlendMode blendMode() const { return m_blendMode; }

        // Diesel picks the shader variant for a bitmap from a material config plus a
        // channel list, and both are part of the atom batching key. We keep them as
        // properties (scripts set and read them back) and feed the material config into
        // the existing render-template slot, which is our analogue of the variant choice.
        void setMaterialConfiguration(const std::string &m) { m_materialConfig = m; setRenderTemplate(m); }
        [[nodiscard]] const std::string &materialConfiguration() const { return m_materialConfig; }

        void setChannels(std::vector<std::string> ch) { m_channels = std::move(ch); }
        [[nodiscard]] const std::vector<std::string> &channels() const { return m_channels; }

        // Diesel's texture_name() returns the resource name of the bound image.
        [[nodiscard]] const std::string &textureName() const { return m_texture; }

    private:
        std::string m_materialConfig;
        std::vector<std::string> m_channels;
    };
}
