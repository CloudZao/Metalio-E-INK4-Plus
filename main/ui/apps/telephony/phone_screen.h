#pragma once

#include <lvgl.h>

class PhoneScreen {
   public:
    /** @brief 创建电话页面，默认显示拨号键盘。 */
    static lv_obj_t* Create();
};
