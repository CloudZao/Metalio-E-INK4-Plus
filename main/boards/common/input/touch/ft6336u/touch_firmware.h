#pragma once
#include <stdbool.h>

/**
 * @brief 在网络初始化前复位 FT6336U、按需升级固件并设置中断模式
 * @return 芯片可用于触摸采样时返回 true
 */
bool TouchFirmware_PrepareOnBoot();
