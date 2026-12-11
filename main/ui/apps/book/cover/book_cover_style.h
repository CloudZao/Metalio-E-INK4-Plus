#pragma once

#include <lvgl.h>

/**
 * @brief 绘制统一的封面轮廓，在 470 上只为实际封面启用遮罩。
 * @param has_cover 当前外框中是否显示封面图片
 */
void StyleBookCoverFrame(lv_obj_t* obj, bool has_cover);
