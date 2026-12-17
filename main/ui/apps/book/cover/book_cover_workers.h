#pragma once

#include <lvgl.h>
#include "business/reader/reader_types.h"

/** @brief 将可见项加入后台队列。尺寸为零时只补属性，目录预览不占用单本书的封面槽。 */
void EnqueueListCoverFill(const BookInfo& info, int max_w, int max_h, lv_obj_t* host, RasterImage* slot);

/** @brief 以单个任务处理当前可见页的补充内容。 */
void ScheduleListCoverFill();
