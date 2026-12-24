#pragma once
#include <cstdint>
#include <string>

enum class SmsSendResult : uint8_t {
    Ok,
    InvalidNumber,
    EmptyText,
    NeedCellular,
    CellularOff,
    SimNotReady,
    ModemBusy,
    Failed,
    StartFailed,
    StoreFailed, // 模组已发送，历史记录保存失败，不应自动重发
};

enum class SmsModemPhase : uint8_t {
    Idle,
    Syncing,
    Sending,
};

struct SmsModemSnapshot {
    SmsModemPhase phase = SmsModemPhase::Idle;
    SmsSendResult last_send = SmsSendResult::Ok;
    bool truncated = false; // 实际发送正文是否已截断
    uint32_t sequence = 0; // 最近完成结果的版本，开始下一任务不清除结果
};

/** @brief 在模组启动前注册短信通知，板级重建时保留注册。 */
void SmsModemInit();

/** @brief 后台发送短信；接纳时写回对应的完成版本，已有待发请求时返回忙，不覆盖请求。 */
SmsSendResult SmsModemSend(const std::string& number, const std::string& text, uint32_t& completion);

/** @brief 进入短信应用时拉取模组收件箱并写入本地存储。 */
bool SmsModemRequestSync();

/** @brief 读取模组工作状态快照。 */
SmsModemSnapshot SmsModemGetSnapshot();

/** @brief 新短信入库后的 UI 提醒回调（可在任意线程触发，回调须自行切到 UI）。 */
using SmsIncomingUiNotify = void (*)(const char* number, const char* text);

/** @brief 注册由后台交付的新短信通知；UI 操作须投递至 UI 线程。 */
void SmsSetIncomingUiNotify(SmsIncomingUiNotify callback);
