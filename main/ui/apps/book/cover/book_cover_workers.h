#pragma once

#include <lvgl.h>
#include "business/reader/reader_types.h"

/** @brief 将可见项属性及可选封面请求入队；slot 为空时只读取属性，由后台准备后提交 UI */
void EnqueueListCoverFill(const BookInfo& info, int max_w, int max_h, lv_obj_t* host, RasterImage* slot);

/** @brief 以单个任务处理当前可见页的补充内容。 */
void ScheduleListCoverFill();
