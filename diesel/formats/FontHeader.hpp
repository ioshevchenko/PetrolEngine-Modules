#ifndef PETROLENGINE_FONTHEADER_HPP
#define PETROLENGINE_FONTHEADER_HPP
#include <cstdint>

namespace diesel {
    struct FontHeader {
        uint32_t charCount;
        uint32_t charCount_dup;
        uint32_t fontRectPos;
        uint32_t u1;
        uint32_t u2;
        uint32_t count;
        uint32_t count_dup;
        uint32_t asciiCharsPos;
        uint32_t u3;
        uint32_t u4;
        uint16_t u5;
        uint16_t base;
        uint32_t kernings;
        uint32_t kernings_dup;
        uint32_t kerningPos;
        uint32_t u6;
        uint32_t u7;
        uint32_t u8;
        uint32_t endPos;
        int32_t lineHeight;
        uint32_t textureWidth;
        uint32_t textureHeight;
        uint32_t u9;
        int32_t renderLineHeight;
    };
}

#endif