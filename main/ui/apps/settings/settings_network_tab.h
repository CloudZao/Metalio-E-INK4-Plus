#pragma once

#include <string>
#include "lvgl.h"

/** @brief 创建蜂窝网络开关、SIM 卡选择及网络信息页面。 */
void SettingsNetworkTab_BuildCellular(lv_obj_t* page);

/** @brief 构建 Wi-Fi 开关行并订阅现有网络开关状态。 */
void SettingsNetworkTab_BuildWifi(lv_obj_t* page);

/** @brief 关闭浮层并解除页面更新与结果接收，网络操作独立完成。 */
void SettingsNetworkTab_Reset();

/** @brief 获取蜂窝网络连接状态或当前 Wi-Fi 名称。 */
std::string SettingsNetworkTab_Status(bool cellular);

/** @brief 判断当前是否使用蜂窝网络模式，与是否已联网无关。 */
bool SettingsNetworkTab_IsCellular();

/** @brief 在指定控件存活且页面未暂停时保网，并在网络开关开启时尝试恢复连接。 */
void SettingsNetworkTab_KeepConnected(lv_obj_t* owner);
