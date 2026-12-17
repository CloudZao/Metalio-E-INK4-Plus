#pragma once

#include <lvgl.h>
#include "business/reader/reader_types.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"

/**
 * @brief 将阅读位图挂到槽位控件
 * @param role 位图的显示用途，插图居中显示，正文保留页面排版位置
 */
void AttachPageImageToSlot(lv_obj_t* slot, RasterImage* heap_img, EpdContentRole role);

/** @brief 启动页图解码与逐项预取，非零方向更新阅读方向，零值沿用上次方向。 */
void StartPageImageWorker(int direction = 0);
