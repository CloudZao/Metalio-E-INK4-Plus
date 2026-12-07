#pragma once
#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include "infra/network/http/download_gate.h"

struct DictionaryDownloadRequest {
    std::atomic<bool> completed{false}; // 发布完成后读取结果
    std::atomic<int> percent{0}; // 完整校验及提交前不超过 99
    DownloadGate gate; // 工作任务持有 HTTP，界面仅请求取消
    unsigned mount = 0; // 接纳下载时的 SD 挂载代次
    bool saved = false; // 词表已校验并提交
    std::string file_name; // 从清单选择的文件名
    std::string destination; // 调用方指定的固定本地位置
    bool (*validate)(FILE*) = nullptr; // 由所属词典提供格式校验
    char error[160] = {}; // 有界失败说明，不包含上游响应
};

/** @brief 在 UI 线程提交词典下载；未联网、忙碌或未接纳时返回空并提供提示。 */
std::shared_ptr<DictionaryDownloadRequest> StartDictionaryDownload(const char* file_name, const char* destination,
                                                               bool (*validate)(FILE*), const char*& error);

/** @brief 请求取消词典下载，由现有清理通道中断网络并等待工作任务收尾。 */
void CancelDictionaryDownload(const std::shared_ptr<DictionaryDownloadRequest>& request);
