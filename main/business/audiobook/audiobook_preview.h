#pragma once

#include <atomic>
#include <memory>

struct AudiobookPreviewResult {
    std::atomic<bool> completed{false};
    bool ok = false;
    char error[96]{};
};

using AudiobookPreviewRequest = std::shared_ptr<AudiobookPreviewResult>;

/**
 * @brief 启动一次后台音色试听，调用前须等待旧试听释放资源
 * @param per 音色编码
 * @param spd 语速
 * @return 试听结果句柄；无法分配结果时返回空指针
 */
AudiobookPreviewRequest AudiobookPreviewPlay(const char* per, int spd);

/** @brief 停止当前试听播放 */
void AudiobookPreviewStop();

/** @brief 查询试听任务是否已经释放下载和播放资源 */
bool AudiobookPreviewSettled();
