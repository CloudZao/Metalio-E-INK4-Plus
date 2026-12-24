#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 初始化 PCF8563，并使用有效的 RTC 日历恢复系统时间。 */
void RtcService_Init(void);

#ifdef __cplusplus
}
#endif
