#pragma once
#include <atomic>
#include <memory>
#include <vector>
#include "business/cloud/push_resources_library.h"
#include "infra/network/http/download_gate.h"

enum class CloudResourceOperation : uint8_t { Fetch, Acknowledge, Download };
enum class CloudResourceStage : uint8_t { Queued, Running, Processing, Syncing, Conflict, Finished };
enum class CloudSaveChoice : uint8_t { kAsk, kReplace, kKeepBoth, kSkip };
enum class CloudResourceOutcome : uint8_t { Pending, Saved, Acknowledged, Skipped, Failed };

struct CloudResourceRequest {
    CloudResourceOperation operation = CloudResourceOperation::Fetch;
    std::atomic<CloudResourceStage> stage{CloudResourceStage::Queued};
    std::atomic<bool> completed{false}; // 发布后才能读取列表、结果及错误
    std::atomic<int> percent{0};
    CloudPushResource resource; // 接纳后不再修改的单项输入
    std::vector<CloudPushResource> items; // 拉取结果
    CloudResourceOutcome outcome = CloudResourceOutcome::Pending;
    bool failed = false;
    char error[96] = {};
    DownloadGate gate; // 能力持有请求和取消，不借用页面状态
};

using CloudResourceRequestPtr = std::shared_ptr<CloudResourceRequest>;

/** @brief 提交列表请求；忙碌或执行通道未接纳时返回空。 */
CloudResourceRequestPtr CloudFetchResources();

/** @brief 提交单项下载回执；保留一次失败重试，不依赖页面存活。 */
CloudResourceRequestPtr CloudAcknowledgeResource(const CloudPushResource& resource);

/** @brief 提交单项下载；冲突时归还执行通道，等待用户选择。 */
CloudResourceRequestPtr CloudDownloadResource(const CloudPushResource& resource,
                                             CloudSaveChoice choice = CloudSaveChoice::kAsk);

/** @brief 提交当前冲突的处理选择；投递失败保留冲突及原请求责任。 */
bool CloudResolveSaveConflict(const CloudResourceRequestPtr& request, CloudSaveChoice choice);

/** @brief 请求取消；已提交的文件及成功回执保留，阻塞HTTP由清理通道中断。 */
void CloudCancelResourceRequest(const CloudResourceRequestPtr& request);

/** @brief 查询云资源能力是否仍持有在途作业或冲突等待。 */
bool CloudResourcesBusy();
