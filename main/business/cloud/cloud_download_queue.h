#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

enum class CloudDownloadState : uint8_t {
    Waiting,
    Downloading,
    Cancelling,
    Cancelled,
    Failed,
    Downloaded,
    SyncPending,
};

struct CloudDownloadEntry {
    CloudDownloadState state = CloudDownloadState::Waiting;
    bool saved = false; // 文件已落盘，后续重试仅补远端回执
    std::string error; // 当前任务的失败说明
};

class CloudDownloadQueue {
public:
    /** @brief 重建队列并按列表顺序加入全部任务，仅在旧请求完成后调用 */
    void Reset(size_t count);

    /** @brief 将取消、失败或待同步的任务加入队尾 */
    bool Enqueue(size_t index);

    /** @brief 取出下一项，返回当前项下标；没有任务时返回 -1 */
    int StartNext();

    /** @brief 取消等待项或标记当前项正在取消，当前请求由调用方终止 */
    bool Cancel(size_t index);

    /** @brief 取消全部等待项并标记当前项正在取消 */
    void Stop();

    /** @brief 发布当前任务的落盘与回执结果，取消不覆盖已落盘结果 */
    void Finish(bool saved, bool acknowledged, const char* error);

    /** @brief 获取只由 UI 调度线程访问的条目状态 */
    const CloudDownloadEntry& Entry(size_t index) const;

    /** @brief 获取当前任务下标，没有任务时返回 -1 */
    int Current() const;

    /** @brief 获取等待下载任务数，不含当前项及仅补同步的任务 */
    size_t WaitingCount() const;

    /** @brief 获取已落盘任务数，包含待同步项 */
    size_t DownloadedCount() const;

private:
    std::vector<CloudDownloadEntry> entries_;
    std::vector<size_t> pending_;
    int current_ = -1;
};
