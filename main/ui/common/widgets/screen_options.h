#pragma once
#include <cstdint>
#include <lvgl.h>
#include "ui/common/drawing/font/fontpack_lvgl.h"
#include "ui/common/drawing/ui_layout.h"
#include "ui/common/drawing/ui_scale.h"

constexpr lv_coord_t kScreenProgressSliderH = UiSy(16); // 阅读与前光进度轨道高度
constexpr lv_coord_t kScreenProgressKnobSize = UiSx(30); // 进度圆形滑块的目标直径
constexpr lv_coord_t kScreenOptionH = UiSy(48);    // 可选中选项行高
constexpr lv_coord_t kScreenOptionGap = UiSy(12);  // 选项间距
constexpr lv_coord_t kScreenBorderW = UiSx(2);     // 描边宽度
constexpr lv_coord_t kScreenOptionRadius = UiSx(8);
constexpr lv_coord_t kScreenOptionPad = UiSx(8);
constexpr lv_coord_t kScreenFooterUnderlinePad = UiSx(5);
constexpr lv_coord_t kScreenFooterDotSize = UiSx(6);

/** @brief 设置阅读进度与前光共用的描边轨道和圆形滑块。 */
void ScreenStyleProgressSlider(lv_obj_t* slider);

/** @brief 按当前明暗模式设置选中配色及系统字体字重，不改变调用方布局。 */
void ScreenStyleSelectable(lv_obj_t* button, lv_obj_t* label, bool selected);

/** @brief 应用主题背景、描边和圆角操作按钮样式。 */
void ScreenStyleOutlineButton(lv_obj_t* button);

/** @brief 应用统一的描边单行输入容器样式。 */
void ScreenStyleOutlineInputContainer(lv_obj_t* container);

/** @brief 创建公共描边按钮。title 为空指针时由调用方添加图标等内容。 */
lv_obj_t* ScreenCreateOutlineButton(lv_obj_t* parent, const char* title, lv_coord_t width, lv_coord_t height,
                                    lv_event_cb_t callback, intptr_t user_data = 0,
                                    lv_coord_t horizontal_padding = 0, bool fit_label = true);

/** @brief 创建底栏使用的带下划线文字操作。 */
lv_obj_t* ScreenCreateFooterTextAction(lv_obj_t* parent, const char* text, lv_coord_t height,
                                       const lv_font_t* font, lv_event_cb_t callback, lv_coord_t padding = 4);

/** @brief 在底栏文字操作之间放置圆点。 */
void ScreenAddFooterActionDot(lv_obj_t* parent);

constexpr lv_coord_t kScreenSyncButtonHeight = UiSy(32);
struct ScreenSyncFooter {
    lv_obj_t* container;
    lv_obj_t* page_label;
    lv_obj_t* refresh_button;
};

ScreenSyncFooter ScreenCreateSyncFooter(lv_obj_t* list_frame, const char* refresh_text, lv_event_cb_t on_refresh);

/** @brief 在菜单按钮中央绘制 WorkBuddy 同款竖向三点。 */
void ScreenAddVerticalMenuDots(lv_obj_t* button);

/** @brief 创建由整行处理点击的列表勾选框。 */
lv_obj_t* ScreenCreateSelectionCheckbox(lv_obj_t* parent, lv_coord_t size, const lv_font_t* font,
                                        bool selected);

/** @brief 更新勾选框里的勾号，由调用方管理外框和选中状态。 */
void ScreenSetSelectionCheckMark(lv_obj_t* checkbox, const lv_font_t* font, bool selected);

/** @brief 创建按可用宽度和系统字体分列的选项组。 */
lv_obj_t* ScreenCreateOptionGrid(lv_obj_t* parent, int maximum_columns);

/** @brief 创建使用本机系统字体的选项按钮，尺寸和事件由所属页面管理。 */
lv_obj_t* ScreenCreateSelectableOption(lv_obj_t* parent, const char* title, lv_event_cb_t callback, intptr_t user_data);

/** @brief 创建初始隐藏的取消、全选与删除操作栏，事件由所属页面处理。 */
lv_obj_t* ScreenCreateMultiSelectBar(lv_obj_t* parent, const lv_font_t* font, lv_event_cb_t on_cancel,
                                    lv_event_cb_t on_select_all, lv_event_cb_t on_remove);

/** @brief 计算文件列表图标的占位宽度和可见高度。 */
UiSize ScreenFileIconSize(lv_coord_t text_height, lv_coord_t available_height);

/** @brief 在列表行首绘制文件夹或文件图标。 */
void ScreenAddFileIcon(lv_obj_t* row, bool directory, UiSize size);
