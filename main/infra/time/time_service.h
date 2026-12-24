#pragma once

#include <cstdint>
#include <sys/time.h>

/** @brief 获取公历月份天数，月份无效时返回零 */
int TimeServiceDaysInMonth(int year, int month);

/** @brief 恢复 RTC 到系统 UTC，并处理旧版当地时间格式兼容 */
bool TimeServiceRestoreRtc();

/** @brief 将系统 UTC 写入 RTC，并保存时间格式标记 */
bool TimeServiceStoreRtc();

/** @brief 按锁定的 UTC 偏移写入当地日期时间并尝试写回 RTC；秒归零，RTC 失败时系统时间仍可能已更新 */
bool TimeServiceSetLocalCivilTime(int year, int month, int day, int hour, int minute, int offset_seconds,
                                  bool* rtc_ok = nullptr);

/** @brief 读取自动校准时间，默认开启 */
bool TimeServiceAutoTimeEnabled();

/** @brief 更新运行期自动校准开关，使在途旧请求失效 */
void TimeServiceSetAutoTimeEnabled(bool enabled);

/** @brief 获取校时请求的设置版本，开关变化或手动改时后旧请求失效 */
uint64_t TimeServiceClockRevision();

/** @brief 在设置版本仍有效且允许校时的情况下应用网络 UTC；force 表示用户主动校准 */
bool TimeServiceApplyNetworkTime(const timeval& value, uint64_t revision, bool force = false);

/** @brief 保存当前自动校时开关到统一配置；须从允许写 Flash 的后台任务调用 */
bool TimeServiceSaveAutoTimeSetting();
