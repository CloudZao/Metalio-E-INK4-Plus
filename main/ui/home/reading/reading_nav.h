#pragma once
#include <string>
#include <lvgl.h>
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/widgets/screen_layout.h"

constexpr lv_coord_t kReadingNavigationHeight = UiSy(76); // 底部导航及上下留白

constexpr lv_coord_t kReadingPagerHeight = UiSy(40); // 页码和翻页按钮共用的行高
constexpr lv_coord_t kReadingListFooterHeight = kScreenListFooterH + kScreenListGap + kReadingPagerHeight;

enum class ReadingTab {
    Home,
    Shelf,
    Apps,
    Settings,
};

/** @brief 创建阅读主题底部导航，页面布局自行预留底栏高度。 */
void ReadingCreateNavigation(lv_obj_t* screen, ReadingTab selected);

/** @brief 将页码居中放在翻页箭头之间，在上方预留独立的多选操作栏。 */
void ReadingSetupPager(lv_obj_t* label, lv_obj_t* actions, lv_event_cb_t on_page);

/** @brief 根据当前页下标和已知页数刷新页码及四个翻页按钮。 */
void ReadingUpdatePager(lv_obj_t* label, int index, int pages, bool counted);

/** @brief 将翻页按钮事件转换为相对当前页的偏移量。 */
int ReadingPageDelta(lv_event_t* event, int index, int pages);

/** @brief 从首页直接打开指定的最近阅读书籍。 */
void ReadingOpenRecent(const std::string& path);

/** @brief 从首页打开书架。 */
void ReadingOpenShelf();
