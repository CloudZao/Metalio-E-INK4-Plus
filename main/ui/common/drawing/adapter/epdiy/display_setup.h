#pragma once

#include "ui/common/drawing/display.h"

/**
 * @brief 创建 EPDiy LVGL 显示并画出欢迎页
 * @param cellular_hardware 板级已确认的蜂窝硬件能力
 * @return Display*（LvAdapterEpdiy），由 Board 持有
 */
Display* DisplaySetup_Create(bool cellular_hardware);

/**
 * @brief 标记系统准备完成并刷新顶部状态（无 Display 时为 no-op）
 */
void DisplaySetup_SetSystemReady(Display* display);
