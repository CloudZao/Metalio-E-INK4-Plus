#pragma once

#include <cstdint>
#include "lvgl.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/drawing/font/fontpack_lvgl.h"
#include "ui/common/drawing/ui_scale.h"

// 设置控件使用公共逻辑尺寸，经 UiSx/UiSy 适配板型。
constexpr lv_coord_t kSettingsContentPad = UiSx(14);  // 内容区内边距
constexpr lv_coord_t kSettingsSectionGap = UiSy(17);  // 不同功能分区之间的间距

constexpr lv_coord_t kSettingsBrightnessButtonW = UiSx(51);
constexpr lv_coord_t kSettingsBrightnessButtonH = UiSy(48);
constexpr lv_coord_t kSettingsRoundButtonSize = kScreenProgressKnobSize + UiSx(4); // 略大于进度滑块的圆形操作按钮
constexpr lv_coord_t kSettingsBrightnessSliderGap = UiSx(14);

/** @brief 返回当前主题的设置底栏高度，供覆盖在设置页上的子页预留空间。 */
lv_coord_t SettingsNavigationHeight();

/** @brief 为独立设置页面添加当前主题的底部导航，返回需预留的高度。 */
lv_coord_t SettingsCreateNavigation(lv_obj_t* screen);

/** @brief 为已有子标签的亮度按钮设置统一尺寸、边框、主题及字体样式。 */
void SettingsStyleBrightnessButton(lv_obj_t* button);

/** @brief 创建与内容左侧对齐的全宽换行文本。 */
lv_obj_t* SettingsCreateText(lv_obj_t* parent, const char* text, const lv_font_t* font);

/** @brief 创建设置分区标题。 */
void SettingsCreateSectionTitle(lv_obj_t* page, const char* text);

/** @brief 创建可自动换行的设置说明。 */
lv_obj_t* SettingsCreateSectionHint(lv_obj_t* page, const char* text);

/** @brief 创建功能分区，标题、选项与说明紧凑排列，分区间距由父页统一设置。 */
lv_obj_t* SettingsCreateSection(lv_obj_t* page, const char* title = nullptr);

/**
 * @brief 按实际文字宽度分配左右信息，空间不足时换行，可选点击操作和右箭头
 * @param show_arrow 为 false 时不显示箭头，并保留可动态更新的右侧状态列。
 */
lv_obj_t* SettingsCreateListRow(lv_obj_t* parent, const char* title, const char* value,
                               lv_event_cb_t callback = nullptr, intptr_t data = 0, bool show_arrow = true);

/** @brief 更新列表选项右侧的圆圈实心点选中标记。 */
void SettingsSetListRowCurrent(lv_obj_t* row, bool current);

/** @brief 沿指定方向按视口翻动内容；实际位置变化时返回 true。 */
bool SettingsScrollPage(lv_obj_t* page, int direction);

/** @brief 处理上一页、下一页短按；consume_boundary 为 true 时在顶部仍消费上一页键。 */
bool SettingsHandleScrollKey(lv_obj_t* page, const char* key, bool consume_boundary = false);

/** @brief 将列表滚到选中行所在的一页；首行保留上方分组标题。 */
void SettingsScrollToListRow(lv_obj_t* viewport, lv_obj_t* row);

/** @brief 为设置内容容器配置对称留白、滚动条和按视口翻动的手势。 */
void SettingsAttachPagedScroll(lv_obj_t* page);

/**
 * @brief 设置离散分页范围，翻页和指示条使用同一页码；单页模式保留普通设置滚动
 * @param index 从 0 开始的当前可视页
 * @param count 已知页数，目录计数完成前可包含已发现的下一页；0 表示固定页面，关闭分页与指示条
 */
void SettingsSetPagedRange(lv_obj_t* page, int index, int count);

/** @brief 按选项数量和文字宽度创建等宽独立方块，指定列数时按该列数排列。 */
lv_obj_t* SettingsCreateOptionGrid(lv_obj_t* parent, int count, int columns = 0);

/** @brief 创建带标签的开关行，返回原生开关控件。 */
lv_obj_t* SettingsCreateToggle(lv_obj_t* parent, const char* title, lv_event_cb_t callback);

/** @brief 创建带圆角边框的列表分组，组内各行保持左右排列。 */
lv_obj_t* SettingsCreateListGroup(lv_obj_t* page);

/** @brief 在功能说明中创建带顶部留白的分组标题。 */
void SettingsCreateHelpHeading(lv_obj_t* parent, const char* title);

/** @brief 在功能说明中创建带底部分隔线的标题与正文条目。 */
void SettingsCreateHelpItem(lv_obj_t* parent, const char* title, const char* body);

/** @brief 显示可翻页的功能说明窗口，由调用方填充正文，返回或离页时关闭。 */
void SettingsShowFunctionHelp(lv_obj_t* owner, const char* title, void (*build_content)(lv_obj_t*));

/** @brief 打开补全官方字体说明，正文版式与按键功能说明相同。 */
void SettingsShowBookFontHelp(lv_obj_t* owner);
