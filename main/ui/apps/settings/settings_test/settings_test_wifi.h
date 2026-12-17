#pragma once

#include "lvgl.h"

/** @brief 创建自动测试页的 Wi-Fi 行和重连按钮，并连接指定网络。 */
void SettingsTestWifi_BuildRow(lv_obj_t* parent);

/** @brief 作废在途连接，并归还测试模块占用的 Wi-Fi 驱动。 */
void SettingsTestWifi_Teardown();
