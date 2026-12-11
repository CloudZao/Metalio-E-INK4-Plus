#pragma once
#include <atomic>
#include <memory>

enum class TimeSyncResult {
    Ok, Failed, NetworkTimeout, WifiOff, CellularOff, ConfigMode, Cancelled,
};

struct TimeSyncRequest {
    std::atomic<bool> done{false}; // 发布结果后置位，页面销毁不取消后台作业
    TimeSyncResult result = TimeSyncResult::Failed; // done 为真后读取
};

struct AutoTimeSettingRequest {
    std::atomic<bool> done{false}; // 后台保存结束后发布，页面销毁不取消保存
    bool ok = false; // done 为真后读取保存结果
};

/** @brief 发布网络授时成功并通知板级写回 RTC */
void TimeServiceCommitNetworkTime();

/** @brief 自动补校及失败重试，仅使用已连接的网络，不主动联网 */
bool TimeServiceSyncNetwork();

/** @brief 提交页面校时请求，允许连接已开启的网络；force 表示忽略自动开关执行一次 */
std::shared_ptr<const TimeSyncRequest> TimeServiceRequestNetworkSync(bool force);

/** @brief 立即更新自动校时开关并异步保存；投递失败返回空，运行期修改仍可能已生效 */
std::shared_ptr<const AutoTimeSettingRequest> TimeServiceSetAutoTimeEnabledAsync(bool enabled);
