#pragma once
#include <algorithm>

constexpr int kCoverFrameBorder = 4;  // Solid cover outline, shared by layout and drawing.

inline int BookCoverCornerRadius(int width, int height) {
    const int maximum = std::min(width, height) / 2 - 2;
    return maximum > 0 ? std::min(std::max(10, width / 6), maximum) : 0;
}
