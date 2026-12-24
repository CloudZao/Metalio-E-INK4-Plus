#pragma once

#include <cstdint>

/** @brief 将 L8 图片灰度按固定 5 级（gamma 2.0）压暗，保持黑白端点 */
inline uint8_t DarkenImagePixel(uint8_t value) {
    return static_cast<uint8_t>((unsigned(value) * value + 127) / 255);
}
