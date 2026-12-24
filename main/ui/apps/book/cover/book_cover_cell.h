#pragma once

#include <memory>
#include <string>
#include <vector>
#include <lvgl.h>
#include "business/reader/reader_types.h"

/** @brief 按当前字体计算阅读主题书名和进度条的预留高度。 */
lv_coord_t ReadingCoverCaptionHeight();

/** @brief 在阅读主题封面底部创建书名及进度，进度单位为千分之一，负值只显示标题。 */
lv_obj_t* CreateReadingCoverCaption(lv_obj_t* parent, const std::string& title, lv_coord_t width, int pct_x10,
                                     bool directory = false);

/** @brief 在异步加载阅读进度后更新封面标题区，不重绘封面图。 */
void UpdateReadingCoverProgress(lv_obj_t* caption, int pct_x10);

/** @brief 创建封面占位槽并标记后台加载请求 */
lv_obj_t* CreateCoverSlot(lv_obj_t* parent, const BookInfo& info, lv_coord_t w, lv_coord_t h, bool directory = false);

/** @brief 创建带标题的封面格子 */
lv_obj_t* CreateBookCoverCell(lv_obj_t* parent, const BookInfo& info, int index, lv_coord_t cell_w, lv_coord_t cover_h,
                              std::vector<std::unique_ptr<RasterImage>>& cover_store, bool long_press_delete,
                              lv_coord_t title_gap, bool show_title, bool directory = false);
