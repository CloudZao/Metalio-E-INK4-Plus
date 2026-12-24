#pragma once
#include <lvgl.h>

/** @brief 创建带实时绑定状态的设置行。 */
lv_obj_t* DeviceBindingCreateRow(lv_obj_t* parent, const char* title, lv_event_cb_t click, intptr_t data = 0);

/** @brief 在设备绑定页或引导页构建设备绑定内容。 */
void DeviceBindingBuild(lv_obj_t* parent, lv_event_cb_t connect);
