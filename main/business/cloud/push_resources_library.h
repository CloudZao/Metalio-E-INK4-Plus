#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "business/cloud/book_cloud_library.h"

enum class PushResourceType : uint8_t {
    kUnknown = 0,
    kBook = 1,
    kBadge = 2,
    kFont = 3,
};

struct CloudPushResource {
    PushResourceType type = PushResourceType::kUnknown;
    std::string task_id;
    std::string resource_id;
    std::string name;             // 列表展示名（接口 name）
    std::string download_url;     // 下载 URL
    uint64_t file_size = 0;       // 文件大小
    std::string sha256;           // 校验
    std::string format;           // 格式

    /** @brief 获取当前语言的文件类型标签 */
    const char* TypeLabel() const;

    /** @brief 本地落盘路径 */
    std::string LocalPath() const;
};

/** @brief 拉取推送资源列表 */
bool FetchPushResources(std::vector<CloudPushResource>& out, std::string& err_out, DownloadGate* gate = nullptr);

/** @brief 下载单条推送资源 */
bool DownloadPushResource(const CloudPushResource& item, std::string& err_out,
                          CloudDownloadProgressFn on_progress = nullptr, void* progress_user = nullptr,
                          DownloadGate* gate = nullptr, const char* save_path = nullptr, bool overwrite = false);

/** @brief 删除已下载的远端任务，确认文件已接收 */
bool AckPushResourceDownloaded(const CloudPushResource& item, std::string& err_out, DownloadGate* gate = nullptr);
