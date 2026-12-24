#pragma once

#include <lvgl.h>

/** @brief 构建设置→来电与通知页（铃声、来电震动与短信震动） */
void SettingsIncomingTab_Build(lv_obj_t* page);

/** @brief 重置来电与通知页；停止试听并清理子页状态 */
void SettingsIncomingTab_Reset();

/** @brief 铃声子页返回来电与通知页；未在子页时返回 false */
bool SettingsIncomingTab_Back();
