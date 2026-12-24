#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include "download_gate.h"
#include "infra/storage/storage_error.h"

void HttpDownloadConfigureActivity(void (*begin)(),
                                   void (*end)());  // 在启动工作任务前绑定下载活动协作，两个回调须成对提供

using HttpDownloadProgressFn = void (*)(int percent, void* user);

enum class HttpDownloadIdentity { Device, Anonymous };

/**
 * @brief HTTP 落盘下载（边收边写 SD；PSRAM 大块缓冲）
 * @param identity 外部资源使用 Anonymous，避免发送设备标识。
 * @param expected_sha256 空或 nullptr 则跳过比较；哈希值不一致仅警告，不阻止保存
 * @param expected_total 推送长度，仅用于进度与差异警告；HTTP Content-Length 用于长度校验并优先用于进度
 */
bool DownloadHttpToFile(const char* url, const char* tmp_path, const char* expected_sha256, uint64_t expected_total,
                        HttpDownloadProgressFn on_progress, void* progress_user, std::string& err_out,
                        DownloadGate* gate, StorageError* storage_error = nullptr,
                        HttpDownloadIdentity identity = HttpDownloadIdentity::Device);
