#pragma once

#include <cstddef>
#include <cstdint>

// 封面旁路保存完整图，供各显示区域生成缩略图。
constexpr int kCoverSidecarTargetW = 320;
constexpr int kCoverSidecarTargetH = 428;  // 约 3:4

/** @brief 判断完整显示源图时能否在不放大的情况下贴齐目标框的一条边。 */
inline bool RasterCoversNeed(int src_w, int src_h, int need_w, int need_h) {
    if (src_w <= 0 || src_h <= 0 || need_w <= 0 || need_h <= 0) {
        return false;
    }
    const float sx = static_cast<float>(need_w) / static_cast<float>(src_w);
    const float sy = static_cast<float>(need_h) / static_cast<float>(src_h);
    const float s = sx < sy ? sx : sy;
    return s <= 1.001f;
}
