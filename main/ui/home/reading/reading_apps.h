#pragma once
#include <lvgl.h>

constexpr int kReadingAppsPerPage = 15; // 三列五行

/** @brief 创建阅读主题应用页，复用首页的应用登记和翻页逻辑。 */
void HomeReadingBuildApps(lv_obj_t* screen, int status_height);

/** @brief 用当前页的内置和已安装应用更新宫格。 */
void HomeReadingFillApps();
