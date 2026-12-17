#pragma once
#include <cstdint>
#include <memory>
#include <vector>

enum class CallLogDirection : uint8_t {
    Outgoing,  // 已拨
    Incoming,  // 已接
    Missed,    // 未接
};

struct CallLogEntry {
    CallLogDirection direction = CallLogDirection::Outgoing;  // 呼叫方向
    char number[24] = {};     // 呼叫号码，包含字符串结束符
    int64_t start_epoch = 0;  // 呼叫发起的 UTC 秒；系统时间无效时为 0
    uint32_t duration_s = 0;  // 接通后时长，未接通为 0
};

using CallLogList = std::shared_ptr<const std::vector<CallLogEntry>>;

inline constexpr int64_t kCallLogMinValidEpoch = 1704067200;  // 2024-01-01，早于此视为未对时

/** @brief 后台加载 SD 卡上的通话记录，已加载且无待保存数据时不重复读取。 */
void CallLogRequestLoad();

/** @brief 追加一条记录并在后台写回 SD 卡，最多保留最近 100 条；可在任意任务调用。 */
void CallLogAppend(const CallLogEntry& entry);

/**
 * @brief 按当前快照下标删除若干条记录并后台写回；下标可乱序，无效下标忽略。
 * @return 至少删除一条时为 true。
 */
bool CallLogRemove(const size_t* indices, size_t count);

/** @brief 获取记录快照，最新的在前。 */
CallLogList CallLogGet();

/** @brief 快照变化计数，界面据此判断是否需要重建列表。 */
uint32_t CallLogVersion();
