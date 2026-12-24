#pragma once

#include "lvgl.h"

// 首页：状态栏 + Hero + 应用宫格；支持多种卡片样式。
class HomeScreen {
public:
    /** @brief 创建首页 */
    static lv_obj_t* Create();

    /** @brief 创建阅读主题的应用列表。 */
    static lv_obj_t* CreateApps();

    /** @brief 异步返回首页第一页；已在首页时仅切换应用页，投递成功返回 true。 */
    static bool GoToFirstPage();

    /** @brief 读取首页卡片样式，当前板型不支持时使用默认样式。 */
    static int LoadCardStyle();

    /** @brief 仅应用当前板型支持的样式并请求后台保存，写入失败保留 RAM 状态。 */
    static void SaveCardStyle(int style);
};
