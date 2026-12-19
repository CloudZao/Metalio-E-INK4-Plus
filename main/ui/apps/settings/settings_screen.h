#pragma once

#include "lvgl.h"

// 分组设置首页及独立功能页；各功能沿用对应模块的状态和生命周期。
class SettingsScreen {
public:
    /** @brief 创建分组设置首页 */
    static lv_obj_t* Create();

    /** @brief 从功能提示直接打开绑定页，返回原功能。 */
    static lv_obj_t* CreateBinding();

    /** @brief 创建设置→网络子页入口 */
    static lv_obj_t* CreateNetwork();

    /** @brief 从引导进入当前模式对应的网络设置，返回时恢复引导步骤。 */
    static lv_obj_t* CreateGuideNetwork();

    /** @brief 创建设置→翻页器子页入口 */
    static lv_obj_t* CreatePager();

    /** @brief 创建设置→蓝牙子页入口 */
    static lv_obj_t* CreateBluetooth();

    /** @brief 创建设置→测试子页入口 */
    static lv_obj_t* CreateTest();

    /** @brief 创建设置页并打开按键与手势。 */
    static lv_obj_t* CreateKeys();

    /** @brief 按当前主题与语言重建设置页，保留子页及列表位置。 */
    static lv_obj_t* CreateCurrent();

    /** @brief 更新当前设置子页的导航标题。 */
    static void SetTitle(const char* title);

    /** @brief 配网成功后返回原引导或绑定页，普通设置停留在 Wi-Fi 列表。 */
    static void OnWifiConnected();

    /** @brief 切换 Wi-Fi 列表与详情的导航标题和首页控件，空标题表示返回列表。 */
    static void SetWifiDetail(const char* title);
};

/** @brief 进入待机时暂停设置页实时刷新（前光等） */
void SettingsScreen_OnEnterStandby();

/** @brief 退出待机后恢复设置页实时刷新（前光等） */
void SettingsScreen_OnResumeFromStandby();
