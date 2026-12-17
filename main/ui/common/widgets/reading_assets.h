#pragma once
#include <cstdint>
#include <lvgl.h>
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/screen_layout.h"

/** @brief 将阅读主题设计稿的横向坐标换算为面板可绘区坐标。 */
constexpr int ReadingX(int x) {
    return (x * DISPLAY_CONTENT_W + 342) / 684;
}

/** @brief 将阅读主题设计稿的纵向坐标换算为面板可绘区坐标。 */
constexpr int ReadingY(int y) {
    return (y * DISPLAY_CONTENT_H + 608) / 1216;
}

extern const lv_image_dsc_t kReadingLandscape;
extern const lv_image_dsc_t kReadingBamboo;
extern const lv_image_dsc_t kReadingPlus;
extern const lv_image_dsc_t kReadingMore;
extern const lv_image_dsc_t kReadingSearch;
extern const lv_image_dsc_t kReadingBack;
extern const lv_image_dsc_t kReadingFirst;
extern const lv_image_dsc_t kReadingPrev;
extern const lv_image_dsc_t kReadingNext;
extern const lv_image_dsc_t kReadingLast;
extern const lv_image_dsc_t kReadingAppFrame;
extern const lv_image_dsc_t kReadingAppWallpaper;
extern const lv_image_dsc_t kReadingAppAi;
extern const lv_image_dsc_t kReadingAppTransfer;
extern const lv_image_dsc_t kReadingAppNote;
extern const lv_image_dsc_t kReadingAppBuddy;
extern const lv_image_dsc_t kReadingAppFiles;
extern const lv_image_dsc_t kReadingAppStore;
extern const lv_image_dsc_t kReadingNavHome;
extern const lv_image_dsc_t kReadingNavShelf;
extern const lv_image_dsc_t kReadingNavApps;
extern const lv_image_dsc_t kReadingNavSettings;

constexpr int kShelfTopDensity = 8; // 单色屏书架顶面与阅读主题背景每 16 个像素中的墨点数
constexpr uint8_t kShelfBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

/** @brief 根据书架底座的 Bayer 网点密度判断当前位置是否着墨。 */
static constexpr bool ShelfDitherInk(int x, int y, int density) {
    return kShelfBayer[y & 3][x & 3] < density;
}

enum class ReadingSurface {
    Standard,
    FolderTitle,
    FolderPreview,
};

/** @brief 设置阅读主题灰底，文件夹名称和预览区依次减浅。 */
void ReadingSetSurface(lv_obj_t* panel, ReadingSurface surface = ReadingSurface::Standard);

/** @brief 创建使用应用分区内嵌蒙版的主题图像，尺寸由当前屏幕规格决定。 */
lv_obj_t* ReadingImage(lv_obj_t* parent, const lv_image_dsc_t& source);

/** @brief 按原生字号在指定区域内垂直居中绘制单行文字，超宽时显示省略号。 */
lv_obj_t* ReadingLine(lv_obj_t* parent, const char* text, UiFontRole role, int x, int y, int w, int h,
                      lv_text_align_t align = LV_TEXT_ALIGN_LEFT);
