#pragma once

/** @brief 短信来信震动开关，默认开启；与系统触感开关独立。 */
bool SmsVibrationIsEnabled();

/** @brief 写入短信来信震动开关。 */
bool SmsVibrationSetEnabled(bool enabled);
