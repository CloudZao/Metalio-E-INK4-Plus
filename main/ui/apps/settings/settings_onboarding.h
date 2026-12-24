#pragma once

#include "lvgl.h"

/** @brief 开机引导：语言、网络、绑定与完成页。 */
class OnboardingScreen {
public:
    /** @brief 启动未完成的首次引导，禁止从语言页返回。 */
    static lv_obj_t* CreateFromBoot();

    /** @brief 从设置打开引导，允许返回设置。 */
    static lv_obj_t* Create();

    /** @brief 按当前步骤与语言重建引导页。 */
    static lv_obj_t* CreateCurrent();
};

/** @brief 在共享配置导入后读取引导完成状态。 */
void OnboardingLoadFromNvs();

/** @brief 查询开机引导是否已完成。 */
bool OnboardingIsDone();

/** @brief 当前启动是否仍需强制引导，出厂临时跳过不改变完成状态。 */
bool OnboardingRequired();
