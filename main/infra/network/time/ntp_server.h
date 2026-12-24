#pragma once

#include <atomic>
#include <ctime>
#include <mutex>
#include <string>
#include <sys/time.h>

class NtpServer {
public:
    /** @brief 获取网络校时单例 */
    static NtpServer& GetInstance();

    /** @brief 在恢复 RTC 前加载已保存的时区偏移 */
    void Initialize();

    /**
     * @brief 通过 NTP 获取 UTC 时间，不改写系统时间或时区
     * @param result 成功时返回接收到的 UTC 时间
     * @return NTP 成功返回 true
     */
    bool SyncTime(timeval& result);

    /** @brief 保存并应用手动或已保存的时区偏移 */
    bool SetTimezone(int offset_seconds, const std::string& timezone = "");

    /** @brief 获取当前 UTC 偏移秒数，未配置时使用北京时间 */
    int UtcOffset() const {
        return offset_seconds_.load();
    }

private:
    NtpServer() = default;
    bool SetTimezoneLocked(int offset_seconds, const std::string& timezone);
    std::mutex mutex_;
    std::mutex sync_mutex_;
    std::atomic<int> offset_seconds_{8 * 60 * 60};
};
