#pragma once

#include <cstdint>
#include "font_loader.h"

/**
 * @brief 内置 IPA 国际音标回退字形查询（来自 MiSans-Light 25/30@2bpp 与 MiSans-Semibold 30@4bpp）。
 * @note 仅在 Flash font_data 主字库未命中时调用，零拷贝指向 Flash .rodata，不占用 SRAM 或 SD I/O。
 */
bool FontIpaFallbackGetGlyph(uint32_t codepoint, uint16_t size, uint16_t bpp, GlyphInfo* out_glyph);
