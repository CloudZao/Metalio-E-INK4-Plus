#pragma once

/** @brief 展示新短信提醒；任意线程可调用，内部投递到 UI；约 3 秒自动消失。 */
void SmsIncomingNotifyShow(const char* number, const char* text);
