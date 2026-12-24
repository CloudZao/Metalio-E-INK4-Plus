#pragma once

/** @brief 按当前偏好启停听书会话；开时从当前屏页全文开始合成 */
void BookAudiobookApplyEnabled(bool enabled);

/** @brief 阅读页切换后：手动翻页时重开听书；自动翻页续听由会话内部驱动 */
void BookAudiobookNotifyPageChanged(bool from_audiobook_auto);

/** @brief 离开阅读页时停止听书会话（保留偏好开关） */
void BookAudiobookLeaveReader();

/** @brief 正文页就绪后，若听书开关已开则补启会话 */
void BookAudiobookMaybeResume();

/** @brief 听书定时变更后，按当前会话重开倒计时 */
void BookAudiobookOnTimerChanged();

/** @brief 阅读页轮询：同步禁待机、处理定时到期 */
void BookAudiobookPoll();

/** @brief 合并语速变更，等待旧会话退出后从当前句续播 */
void BookAudiobookOnSettingsChanged();

/** @brief 暂停正文并播放指定音色的试听 */
void BookAudiobookPreviewVoice(const char* per);

/** @brief 进入音色列表：暂停听书并记住续播意图（不自动试听） */
void BookAudiobookOnVoicePickerOpened();

/** @brief 离开音色列表：停止试听；若进入前在听书则自动续播 */
void BookAudiobookOnVoicePickerClosed();
