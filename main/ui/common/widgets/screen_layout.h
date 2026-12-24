#pragma once

#include <lvgl.h>
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_layout.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"

constexpr lv_coord_t kScreenListPad = UiSx(16);
constexpr lv_coord_t kScreenListSideInset = UiSx(8) + kScreenListPad - 6; // 设置列表和阅读主题的左右边距
constexpr lv_coord_t kScreenListContentWidth = DISPLAY_CONTENT_W - 2 * kScreenListSideInset;
constexpr lv_coord_t kScreenListHeaderH = UiSy(38);
constexpr lv_coord_t kScreenListGap = UiSy(8);
constexpr lv_coord_t kScreenListContentTop = kScreenListHeaderH + kScreenListGap; // 首项距状态栏底部的距离
constexpr lv_coord_t kScreenListFooterH = UiSy(36);
constexpr lv_coord_t kScreenBackButtonWidth = UiSx(48);
constexpr lv_coord_t kScreenTitleSide = kScreenListSideInset + kScreenBackButtonWidth; // 带返回键的居中标题单侧留白

static inline lv_coord_t ScreenPageInset(lv_coord_t normal) {
    return UiThemeIsReading() ? kScreenListSideInset : normal;
}

static inline const lv_font_t* ScreenListTitleFont() {
    const auto* font = UiFont(UiFontRole::TitleEmphasis);
    return font ? font : UiFont(UiFontRole::Large);
}

/** @brief 在纵向弹性列表中创建标题行，标题与操作按钮垂直居中。 */
lv_obj_t* ScreenCreateListHeader(lv_obj_t* body, lv_coord_t width, lv_flex_align_t align);

/** @brief 在状态栏下方创建与父容器内容等宽的标题栏，top 为相对父容器的起点。 */
lv_obj_t* ScreenCreatePageHeader(lv_obj_t* parent, lv_coord_t top);

/** @brief 创建居中单行标题，左右各预留 side 像素供操作按钮使用。 */
lv_obj_t* ScreenCreatePageTitle(lv_obj_t* header, const char* text, lv_coord_t side = kScreenListSideInset);

/** @brief 创建当前主题的返回图标按钮，位置由所属页管理。 */
lv_obj_t* ScreenCreateBackButton(lv_obj_t* parent, lv_event_cb_t callback);

/**
 * @brief 完成当前布局后取得父容器逻辑内容尺寸，不重复扣除内边距；隐藏容器可能为零。
 * @note 须在LVGL线程或持有UI锁时调用。
 */
static inline UiSize ScreenContentSize(lv_obj_t* parent) {
    lv_obj_update_layout(parent);
    return {static_cast<int>(lv_obj_get_content_width(parent)), static_cast<int>(lv_obj_get_content_height(parent))};
}
