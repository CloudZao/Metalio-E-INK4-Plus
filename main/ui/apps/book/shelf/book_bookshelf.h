#pragma once

#include <cstdint>
#include <string>
#include <lvgl.h>
#include "business/reader/reader.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/widgets/screen_layout.h"

// 源值对齐 397 book_screen；经 UiSx/UiSy 同比例到 470
constexpr lv_coord_t kShelfCheckSize = UiSx(24);       // 封面角勾选
constexpr lv_coord_t kShelfCoverCheckSize = UiSx(40);  // 封面右上跨边圆圈
constexpr uint64_t kShelfCheckPaintDebounceUs = 280000;
constexpr int kShelfCols = 3;
constexpr int kShelfRows = 3;  // 每页固定 3×3
constexpr lv_coord_t kShelfColGap = UiSx(12);
constexpr lv_coord_t kShelfRowGap = UiSy(16);    // 上下两排间距
constexpr lv_coord_t kShelfListRowH = UiSy(52);  // 列表行高（含底部分隔线）
constexpr lv_coord_t kShelfListColGap = UiSx(10);
constexpr lv_coord_t kShelfListTailGap = UiSx(8);   // 文件名与右侧大小/> 间距
constexpr lv_coord_t kShelfViewToggleH = UiSy(34);  // 切换外框高度
constexpr lv_coord_t kShelfViewBtnW = UiSx(80);     // 单侧按钮宽，容纳中英文文案
constexpr lv_coord_t kShelfViewBtnH = UiSy(32);     // 单侧按钮高度

/** @brief 退出阅读主题的书架搜索、返回父目录或离开根目录。 */
void NavigateBackFromShelf();

/** @brief 创建书架网格页 */
lv_obj_t* CreateBookshelfScreen();

/** @brief 渲染书架当前页 */
bool RenderBookshelfPage();

/** @brief 按当前书架布局计算列表和封面区域的内容宽度。 */
lv_coord_t ShelfContentWidth();

/** @brief 异步打开书架 */
void OpenBookshelfAsync(void* user_data);

// 列表/删除/多选：见 book_shelf_ops.h
