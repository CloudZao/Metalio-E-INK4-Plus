#pragma once

#include <cstdint>
#include <string>
#include "infra/network/http/download_gate.h"

struct CloudBookTask {
    std::string book_id;
    std::string name;  // 接口原始 name，如「三国志.ebook」
    std::string format;
    std::string download_url;
    uint64_t file_size = 0;
    std::string sha256;

    /** @brief 任务文件扩展名（小写） */
    std::string FileExtension() const;

    /** @brief 本地落盘路径 */
    std::string LocalPath() const;
};

using CloudDownloadProgressFn = void (*)(int percent, void* user);

/** @brief 下载云书籍到本地，并从书籍内容生成旁路封面 */
bool DownloadCloudBook(const CloudBookTask& task, std::string& err_out, CloudDownloadProgressFn on_progress = nullptr,
                       void* progress_user = nullptr, DownloadGate* gate = nullptr,
                       const char* save_path = nullptr, bool overwrite = false);
