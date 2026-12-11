#pragma once

#include <lvgl.h>

class PhoneScreen {
   public:
    /** @brief 创建电话页面，默认显示拨号键盘。 */
    static lv_obj_t* Create();

    /** @brief 电话页是否为当前页面，仅在 UI 线程调用。 */
    static bool IsActive();
};
