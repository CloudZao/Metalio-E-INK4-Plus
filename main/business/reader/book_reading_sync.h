#pragma once

class DownloadGate;

enum class BookReadingSyncResult : int {
    Ok = 0,
    Cancelled = -2,
    // HTTP 错误直接使用 100～599 的状态码，设备端错误从 1001 开始。
    InvalidClock = 1001,
    ProgressSaveTimeout = 1002,
    DeviceSnapshotUnavailable = 1003,
    MetadataUnreadable = 1004,
    ProgressUnreadable = 1005,
    ReadingRecordsUnreadable = 1006,
    MediaChanged = 1007,
    HttpUnavailable = 1008,
    HttpRequestFailed = 1009,
    NoMemory = 1010,
    SubmitFailed = 1011,
    NetworkUnavailable = 1012, // 手动同步沿用状态栏的网络提示
};

/** @brief 联网后收集阅读快照并上传，由后台任务调用。 */
BookReadingSyncResult RunBookReadingSync(DownloadGate& gate);
