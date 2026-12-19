#pragma once
#include "config.h"

// 国内版和国际版分别保存语言、开机引导状态与对话偏好，无卡启动时也只读取当前版本。
#if CONFIG_PRODUCT_GLOBAL
inline constexpr char kBoardUiNvsNamespace[] = "ui_global";
inline constexpr char kChatCloudNvsNamespace[] = "chat_cloud_gl";
#else
inline constexpr char kBoardUiNvsNamespace[] = "ui_cn";
inline constexpr char kChatCloudNvsNamespace[] = "chat_cloud_cn";
#endif

// 首页主题编号同时用于 NVS 和 SD 卡配置，已有编号保持不变。
enum HomeCardStyle : int {
    kHomeStyleWhite = 0,
    kHomeStyleGray = 1,
    kHomeStyleBorder = 2,
    kHomeStyleSlash = 3,
    kHomeStylePixel = 4,
    kHomeStyleReading = 5,
    kHomeStyleCount,
};

/** @brief 判断共享配置中的首页主题能否在当前板型上使用。 */
static constexpr bool HomeStyleSupported(int style) {
    return style >= kHomeStyleWhite && style < kHomeStyleCount &&
           (style != kHomeStyleReading || BOARD_SUPPORTS_READING_THEME);
}

/** @brief SD 挂载后导入或迁移用户配置，须早于配置缓存和硬件参数初始化。 */
void UserConfigInitialize();

/** @brief 在现有 Storage 任务内同步待写配置；其他任务调用时合并投递，并在重新挂载后优先导入 JSON。 */
void UserConfigRetry();

/** @brief 在存储任务内恢复默认值、清理本机和确认时挂载的卡上的个人数据，并请求重启。
 * @param generation 显示确认框时的 SD 挂载代次，介质切换后取消操作。
 */
bool UserConfigRestoreDefaults(unsigned generation);
