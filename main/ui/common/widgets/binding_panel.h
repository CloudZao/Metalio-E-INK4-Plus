#pragma once
#include <lvgl.h>

/** @brief 创建绑定面板，绑定完成后在 UI 线程通知页面 */
lv_obj_t* YunxinBindingCreatePanel(lv_obj_t* parent, void (*on_bound)() = nullptr);

/** @brief 登记绑定页面工厂，供各业务页面返回原入口。 */
void BindingSetPageFactory(lv_obj_t* (*factory)());

/** @brief 已确认未绑定时显示带跳转按钮的提示并返回 true，仅供前台操作使用。 */
bool BindingPromptIfNeeded();
