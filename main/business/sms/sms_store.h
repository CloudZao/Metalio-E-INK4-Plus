#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

enum class SmsDirection : uint8_t {
    Incoming,  // 收件
    Outgoing,  // 发件
};

struct SmsMessage {
    SmsDirection direction = SmsDirection::Incoming;
    std::string number;   // 对端号码
    std::string text;     // UTF-8 正文
    int64_t time_epoch = 0;
    bool read = true;
    std::string receipt; // 模组存储索引与原始时间，用于重试去重，不作为显示正文
};

struct SmsThread {
    std::string number;
    std::string preview;
    int64_t time_epoch = 0;
    uint32_t unread = 0;
};

using SmsThreadList = std::shared_ptr<const std::vector<SmsThread>>;
using SmsMessageList = std::shared_ptr<const std::vector<SmsMessage>>;

inline constexpr int64_t kSmsMinValidEpoch = 1704067200;  // 2024-01-01
inline constexpr size_t kSmsMaxMessages = 500;
inline constexpr size_t kSmsMaxTextChars = 70;  // 单条 UCS2 上限

/** @brief 后台加载 SD 卡短信数据。 */
void SmsStoreRequestLoad();

/** @brief 在后台调用线程追加消息，等待原子写盘完成后返回；禁止在 UI 线程调用。 */
bool SmsStoreAppend(const SmsMessage& message);

/** @brief 将会话内收件标为已读。 */
bool SmsStoreMarkThreadRead(const std::string& number);

/** @brief 删除指定号码的会话及其全部消息。 */
bool SmsStoreDeleteThread(const std::string& number);

/** @brief 会话列表快照，最新在前。 */
SmsThreadList SmsStoreGetThreads();

/** @brief 指定号码的消息快照，时间升序（对话气泡用）。 */
SmsMessageList SmsStoreGetThreadMessages(const std::string& number);

/** @brief 数据变化计数。 */
uint32_t SmsStoreVersion();

/** @brief 按号码查找通讯录显示名；无匹配返回空串。 */
std::string SmsResolveDisplayName(const std::string& number);

/** @brief 查询指定会话的全部正文是否包含关键词。 */
bool SmsStoreThreadMatches(const std::string& number, const std::string& query);
