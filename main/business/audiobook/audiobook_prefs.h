#pragma once

#include <string>

inline constexpr int kAudiobookTimerMaxMinutes = 23 * 60 + 59; // 自定义定时上限，分钟

/** @brief 首次访问时从 NVS 加载听书偏好到 RAM */
void AudiobookPrefsEnsureLoaded();

/** @brief 听书开关（仅偏好；真正启停由会话控制） */
bool AudiobookPrefsEnabled();

/** @brief 更新运行期开关并保存；保存失败时运行期开关仍生效 */
bool AudiobookPrefsSetEnabled(bool enabled);

/** @brief 获取当前音色编码的线程安全快照 */
std::string AudiobookPrefsVoiceSnapshot();

/**
 * @brief 保存音色；name 可空，空时尽量从音色表补中文名。
 * @note 同时写入 NVS 的 per 与 name，未拉表时 UI 可显示缓存中文名。
 */
bool AudiobookPrefsSetPer(const char* per, const char* name = nullptr);

/** @brief 当前语速 0–15 */
int AudiobookPrefsSpeed();

/** @brief 保存语速，超出范围时限制到有效区间 */
bool AudiobookPrefsSetSpeed(int speed);

/** @brief 听书定时：0 关闭，1–kAudiobookTimerMaxMinutes 分钟；预设30/60及自定义 */
int AudiobookPrefsTimerMinutes();

/** @brief 保存预设停止时间并退出自定义定时模式 */
bool AudiobookPrefsSetTimerMinutes(int minutes);

/** @brief 恢复默认：关开关、spd=5、定时关、per/name 默认音色 */
bool AudiobookPrefsRestoreDefaults();

/** @brief 当前音色显示名；优先音色表，其次 NVS 缓存中文名，最后回退 per */
std::string AudiobookPrefsVoiceName();

/** @brief 查询是否使用自定义停止时间 */
bool AudiobookPrefsTimerCustom();

/** @brief 获取已保存的自定义时长，单位分钟 */
int AudiobookPrefsCustomTimerMinutes();

/** @brief 保存自定义时长并启用自定义定时模式 */
bool AudiobookPrefsSetCustomTimerMinutes(int minutes);
