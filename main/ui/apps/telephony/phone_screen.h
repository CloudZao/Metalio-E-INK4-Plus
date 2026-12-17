#pragma once

#include <string>
#include <lvgl.h>

class PhoneScreen {
   public:
    /** @brief 创建电话页面，默认显示拨号键盘。 */
    static lv_obj_t* Create();

    /** @brief 电话页是否为当前页面，仅在 UI 线程调用。 */
    static bool IsActive();

    /** @brief 使用通讯页面共用外壳创建短信入口。 */
    static lv_obj_t* CreateSms();

    /** @brief 查询当前短信入口是否显示指定会话。 */
    static bool IsViewingSmsThread(const std::string& number);

    /** @brief 打开短信会话，按既有导航流程处理唤醒和返回。 */
    static void OpenSmsThread(const std::string& number);
};
