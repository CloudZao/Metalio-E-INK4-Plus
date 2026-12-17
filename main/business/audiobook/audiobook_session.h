#pragma once

#include <atomic>
#include <functional>
#include <string>
#include "business/reader/reader_types.h"

/** @brief 听书会话状态 */
enum class AudiobookSessionState : uint8_t {
    Idle = 0,
    Connecting,
    Playing,
    TurningPage,
    Error,
};

/**
 * @brief 从当前页数据拼接屏幕正文（阅读顺序、仅文本项）。
 * @return trim 后的 UTF-8 正文；无正文返回空串
 */
std::string AudiobookCollectPageText(const Page* page);

/** @brief 是否正在听书（偏好开且会话未空闲） */
bool AudiobookSessionIsActive();

/** @brief 当前会话状态 */
AudiobookSessionState AudiobookSessionGetState();

/** @brief 最近一次错误文案（可能为空） */
const char* AudiobookSessionLastError();

/**
 * @brief 开启听书：连接 WS，合成当前页。
 * @param get_page_text 在工作线程调用，返回当前屏正文
 * @param request_next_page 在工作线程登记翻页请求，由 UI 轮询提交；返回 false 表示无法继续
 * @param wait_page_ready 翻页后等待新页可读；返回 false 表示取消
 * @param still_wanted 会话仍应继续时返回 true
 */
bool AudiobookSessionStart(std::function<std::string()> get_page_text,
                           std::function<bool()> request_next_page,
                           std::function<bool()> wait_page_ready,
                           std::function<bool()> still_wanted);

/** @brief 作废听书会话；后台退出后断开连接，不修改偏好开关 */
void AudiobookSessionStop();

/** @brief 查询是否需要在翻页完成后续播（内部标志） */
bool AudiobookSessionWantsResume();

/** @brief 查询后台会话是否已释放资源 */
bool AudiobookSessionSettled();

/** @brief 保存实际输出帧所属句子的恢复位置 */
void AudiobookSessionPreservePosition();

/** @brief 清除听书恢复位置 */
void AudiobookSessionForgetPosition();
