#pragma once

#include <string>
#include <vector>

/** @brief 保存铃声 basename；空表示「无」；非空须位于 RingtoneMusic 且为 .mp3 */
bool RingtoneSetSelected(const std::string& basename);

/**
 * @brief 当前有效铃声；已选文件不在 RingtoneMusic 时视为「无」，并清掉无效偏好
 * @return 可用 basename，空表示「无」
 */
std::string RingtoneEffectiveSelected();

/** @brief 来电震动开关，默认开启 */
bool RingtoneVibrationIsEnabled();

/** @brief 写入来电震动开关 */
bool RingtoneVibrationSetEnabled(bool enabled);

/** @brief 扫描 RingtoneMusic 目录下的 MP3 basename，按文件名排序 */
std::vector<std::string> RingtoneListMp3();

/** @brief 去掉扩展名后的展示名 */
std::string RingtoneDisplayName(const std::string& basename);

/** @brief AppAudio 用的 SD 相对路径（相对 SD_APP_ROOT） */
std::string RingtoneRelativePath(const std::string& basename);
