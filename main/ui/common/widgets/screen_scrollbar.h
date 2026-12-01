#pragma once

#include <cstdint>
#include <lvgl.h>

struct ScreenScrollbarRangeStyle {
    int width; // 指示条宽度，单位像素
    int right_inset; // 右侧内缩，单位像素
    int minimum_length; // 最短指示条长度，单位像素
};

/**
 * @brief 按逻辑范围绘制分页指示条，沿用公共显示时限
 * @param position 当前偏移，单位与 maximum、visible_extent 一致
 * @param maximum 最大偏移；离散分页传总页数减一
 * @param visible_extent 可视范围；离散分页传 1，连续滚动传视口高度
 */
void ScreenScrollbarDrawRange(lv_event_t* event, int64_t position, int64_t maximum, int visible_extent,
                              const ScreenScrollbarRangeStyle& style);

/** @brief 为自行绘制的分页滚动条接入统一显示时限，重复调用会重新显示。 */
void ScreenScrollbarAttach(lv_obj_t* viewport);

/** @brief 翻页或滚动后重新显示滚动条，三秒无操作后隐藏。 */
void ScreenScrollbarShow(lv_obj_t* viewport);

/** @brief 查询自绘滚动条是否处于显示时段；未能分配状态时保持显示。 */
bool ScreenScrollbarVisible(lv_obj_t* viewport);

/** @brief 在 UI 任务中发现当前页面的原生滚动条并处理统一隐藏时限。 */
void ScreenScrollbarPoll();
