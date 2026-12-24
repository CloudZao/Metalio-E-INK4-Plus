#pragma once

#include <lvgl.h>

/** @brief 壁纸项是否已选 */
bool WpItemSelected(int idx);

/** @brief 刷新壁纸底栏模式 */
void RefreshWpFooterMode();

/** @brief 壁纸多选取消 */
void OnWpMultiCancel(lv_event_t* e);

/** @brief 壁纸多选全选 */
void OnWpMultiSelectAll(lv_event_t* e);

/** @brief 壁纸多选删除 */
void OnWpMultiRemove(lv_event_t* e);

/** @brief 长按壁纸列表空白区域进入多选 */
void Wallpaper_OnBlankLongPressed(lv_event_t* e);

/** @brief 壁纸行长按 */
void Wallpaper_OnRowLongPressed(lv_event_t* e);

/** @brief 壁纸行点击 */
void Wallpaper_OnRowClicked(lv_event_t* e);
