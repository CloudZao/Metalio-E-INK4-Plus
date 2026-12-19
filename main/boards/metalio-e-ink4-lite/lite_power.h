#pragma once
#include <cstdint>
#include <vector>
#include <esp_lcd_panel_ops.h>

/** @brief 通过复用的 BCLK 引脚发送蓝牙芯片 唤醒脉冲。 */
esp_err_t LitePulseBtChipWake();

/** @brief 接收共享串口的蓝牙休眠应答。 */
void LitePowerOnUartData(const std::vector<uint8_t>& data);

/** @brief 绑定屏幕句柄和触摸唤醒通知，供 P10 恢复后使用。 */
void LitePowerBindPanel(esp_lcd_panel_handle_t panel, void (*after_touch_wake)());

/** @brief 设置触摸复位引脚电平。 */
esp_err_t LiteSetTouchReset(int level);

/** @brief 确保 P10 已供电并复位触摸控制器。 */
esp_err_t LiteWakeTouch();

enum class LiteChargeState : uint8_t { Unavailable, Discharging, Charging, Full };

/** @brief 在启动电量采样前初始化充电检测。 */
void LiteChargeInit();

/** @brief 由电量采样任务读取供电和充满状态。 */
LiteChargeState LiteChargeGetStatus();
