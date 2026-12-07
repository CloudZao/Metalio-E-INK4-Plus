#pragma once

/** @brief SD 挂载后导入或迁移用户配置，须早于配置缓存和硬件参数初始化。 */
void UserConfigInitialize();

/** @brief 在现有 Storage 任务内同步待写配置；其他任务调用时合并投递，并在重新挂载后优先导入 JSON。 */
void UserConfigRetry();

/** @brief 在 Storage 任务内恢复共享及本机默认值，保留其他设备；无卡时先恢复 NVS 并登记待写回，成功后须重启。 */
bool UserConfigRestoreDefaults();
