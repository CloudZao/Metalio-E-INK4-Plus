#pragma once

#include <lvgl.h>

/** @brief 构建设置→日期与时间页 */
void SettingsDateTimeTab_Build(lv_obj_t* page);

/** @brief 释放日期与时间页 UI 引用，保留已提交的后台保存 */
void SettingsDateTimeTab_Reset();

/** @brief 从日期或时区编辑返回主视图；已处理时返回 true */
bool SettingsDateTimeTab_Back();
