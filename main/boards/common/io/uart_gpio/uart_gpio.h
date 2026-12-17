#pragma once
#include <esp_err.h>

/** @brief 持有串口事务锁时暂停扩展 IO 采样，停止发送 GPIO 命令。 */
void UartGpioPause();

/** @brief 重新确认协议版本并恢复输入中断和后台采样。 */
esp_err_t UartGpioResume();

/** @brief 同步更新输入快照，供浅睡唤醒后锁存按键。 */
esp_err_t UartGpioRefreshInputs();
