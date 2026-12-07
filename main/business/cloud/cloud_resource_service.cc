#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <new>
#include <mutex>
#include <utility>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sys/stat.h>
#include "cloud_resource_service.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/storage/sd_access.h"
#include "infra/storage/sd_paths.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "CloudResources";
static std::mutex s_mutex;
static std::weak_ptr<CloudResourceRequest> s_request; // 执行闭包持有工作，等待冲突时允许接收者放弃

static void FinishRequest(CloudResourceRequest& request) {
    request.stage.store(CloudResourceStage::Finished, std::memory_order_release);
    request.completed.store(true, std::memory_order_release);
}

static void DownloadProgress(int percent, void* context) {
    auto* request = static_cast<CloudResourceRequest*>(context);
    request->percent.store(std::clamp(percent, 0, 100), std::memory_order_release);
    if (percent >= 100) {
        request->stage.store(CloudResourceStage::Processing, std::memory_order_release);
    }
}

static bool ResolveDestination(const CloudPushResource& item, CloudSaveChoice choice,
                               std::string& path, bool& conflict) {
    conflict = false;
    path = item.LocalPath();
    struct stat info{};
    const int found = stat(path.c_str(), &info);
    if (found == 0 && choice == CloudSaveChoice::kAsk) {
        conflict = true;
        return false;
    }
    if (found != 0 && errno != ENOENT) {
        return false;
    }
    if (found == 0 && choice == CloudSaveChoice::kReplace && !S_ISREG(info.st_mode)) {
        return false;
    }
    if (found != 0 || choice != CloudSaveChoice::kKeepBoth) {
        return true;
    }
    const size_t slash = path.find_last_of('/');
    const size_t dot = path.find_last_of('.');
    const size_t split = dot != std::string::npos && dot > slash + 1 ? dot : path.size();
    const std::string stem = path.substr(0, split), extension = path.substr(split);
    for (unsigned n = 1; n <= 9999; ++n) {
        path = stem + "-" + std::to_string(n) + extension;
        if (path.size() - slash - 1 > SD_FILE_NAME_MAX_BYTES) {
            return false;
        }
        if (stat(path.c_str(), &info) != 0) {
            return errno == ENOENT;
        }
    }
    return false;
}

static bool RunDownload(CloudResourceRequest& request, CloudSaveChoice choice) {
    if (request.gate.IsCancelled()) {
        return false;
    }
    if (choice == CloudSaveChoice::kSkip) {
        request.outcome = CloudResourceOutcome::Skipped;
        return false;
    }
    SdAccessTransaction transaction;
    std::string destination;
    bool conflict = false;
    if (!transaction || !ResolveDestination(request.resource, choice, destination, conflict)) {
        if (conflict) {
            return true;
        }
        request.failed = true;
        request.outcome = CloudResourceOutcome::Failed;
        std::snprintf(request.error, sizeof(request.error), "%s", LangString_CLOUD_SAVE_FAIL);
        ESP_LOGE(TAG, "operation=download stage=destination result=failed errno=%d", errno);
        return false;
    }
    std::string error;
    if (!DownloadPushResource(request.resource, error, DownloadProgress, &request, &request.gate,
                              destination.c_str(), choice == CloudSaveChoice::kReplace)) {
        if (!request.gate.IsCancelled() && error != LangString_CLOUD_CANCELLED) {
            request.failed = true;
            request.outcome = CloudResourceOutcome::Failed;
            std::snprintf(request.error, sizeof(request.error), "%s",
                          error.empty() ? LangString_CLOUD_DOWNLOAD_FAIL : error.c_str());
            ESP_LOGE(TAG, "operation=download stage=save result=failed");
        }
        return false;
    }
    // 文件已提交，随后取消仍需尝试交付该文件的回执。
    request.stage.store(CloudResourceStage::Syncing, std::memory_order_release);
    request.outcome = CloudResourceOutcome::Saved;
    std::string error_ack;
    if (AckPushResourceDownloaded(request.resource, error_ack)) {
        request.outcome = CloudResourceOutcome::Acknowledged;
    } else {
        ESP_LOGW(TAG, "operation=download stage=ack result=failed action=keep_file");
    }
    return false;
}

static void RunRequest(const CloudResourceRequestPtr& request, CloudSaveChoice choice) {
    bool conflict = false;
    {
        PowerNeedHold network(PowerNeed::OtaDownload);
        request->stage.store(CloudResourceStage::Running, std::memory_order_release);
        try {
            if (!request->gate.IsCancelled()) {
                if (request->operation == CloudResourceOperation::Fetch) {
                    std::string error;
                    if (!FetchPushResources(request->items, error, &request->gate) && !request->gate.IsCancelled()) {
                        request->failed = true;
                        std::snprintf(request->error, sizeof(request->error), "%s",
                                      error.empty() ? LangString_CLOUD_SYNC_FAIL : error.c_str());
                        ESP_LOGW(TAG, "operation=fetch result=failed");
                    }
                } else if (request->operation == CloudResourceOperation::Download) {
                    conflict = RunDownload(*request, choice);
                } else {
                    std::string error;
                    bool ok = AckPushResourceDownloaded(request->resource, error, &request->gate);
                    if (!ok && !request->gate.IsCancelled()) {
                        vTaskDelay(pdMS_TO_TICKS(400));
                        ok = AckPushResourceDownloaded(request->resource, error, &request->gate);
                    }
                    if (ok) {
                        request->outcome = CloudResourceOutcome::Acknowledged;
                    } else if (!request->gate.IsCancelled()) {
                        request->outcome = CloudResourceOutcome::Failed;
                        request->failed = true;
                        std::snprintf(request->error, sizeof(request->error), "%s",
                                      error.empty() ? LangString_CLOUD_SYNC_FAIL : error.c_str());
                        ESP_LOGW(TAG, "operation=acknowledge result=failed");
                    }
                }
            }
        } catch (const std::bad_alloc&) {
            request->failed = true;
            std::snprintf(request->error, sizeof(request->error), "%s", LangString_COMMON_MEMORY_RETRY);
            ESP_LOGE(TAG, "operation=run kind=%u stage=allocate result=no_memory", unsigned(request->operation));
        }
    }
    if (conflict) {
        request->stage.store(CloudResourceStage::Conflict, std::memory_order_release);
        if (!request->gate.IsCancelled()) {
            return;
        }
    }
    FinishRequest(*request);
}

static bool ScheduleRequest(const CloudResourceRequestPtr& request, CloudSaveChoice choice) {
    const auto domain = request->operation == CloudResourceOperation::Download ? TaskDomain::Transfer : TaskDomain::NetworkIo;
    return TaskExecutor::Schedule([request, choice] { RunRequest(request, choice); }, domain);
}

static CloudResourceRequestPtr SubmitRequest(CloudResourceRequestPtr request, CloudSaveChoice choice) {
    std::lock_guard<std::mutex> lock(s_mutex);
    const auto previous = s_request.lock();
    if (previous && !previous->completed.load(std::memory_order_acquire)) {
        return {};
    }
    if (!ScheduleRequest(request, choice)) {
        ESP_LOGW(TAG, "operation=submit kind=%u stage=schedule result=rejected", unsigned(request->operation));
        return {};
    }
    s_request = request;
    return request;
}

CloudResourceRequestPtr CloudFetchResources() try {
    return SubmitRequest(std::make_shared<CloudResourceRequest>(), CloudSaveChoice::kAsk);
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=fetch stage=submit result=no_memory");
    return {};
}

CloudResourceRequestPtr CloudAcknowledgeResource(const CloudPushResource& resource) try {
    auto request = std::make_shared<CloudResourceRequest>();
    request->operation = CloudResourceOperation::Acknowledge;
    request->resource = resource;
    return SubmitRequest(std::move(request), CloudSaveChoice::kAsk);
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=acknowledge stage=submit result=no_memory");
    return {};
}

CloudResourceRequestPtr CloudDownloadResource(const CloudPushResource& resource, CloudSaveChoice choice) try {
    if (choice > CloudSaveChoice::kSkip) {
        return {};
    }
    auto request = std::make_shared<CloudResourceRequest>();
    request->operation = CloudResourceOperation::Download;
    request->resource = resource;
    return SubmitRequest(std::move(request), choice);
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=download stage=submit result=no_memory");
    return {};
}

bool CloudResolveSaveConflict(const CloudResourceRequestPtr& request, CloudSaveChoice choice) try {
    if (!request || request->operation != CloudResourceOperation::Download || choice == CloudSaveChoice::kAsk ||
        choice > CloudSaveChoice::kSkip || request->gate.IsCancelled()) {
        return false;
    }
    auto expected = CloudResourceStage::Conflict;
    if (!request->stage.compare_exchange_strong(expected, CloudResourceStage::Queued, std::memory_order_acq_rel)) {
        return false;
    }
    if (ScheduleRequest(request, choice)) {
        return true;
    }
    ESP_LOGW(TAG, "operation=resolve_conflict stage=schedule result=rejected action=keep_conflict");
    request->stage.store(CloudResourceStage::Conflict, std::memory_order_release);
    if (request->gate.IsCancelled()) {
        FinishRequest(*request);
    }
    return false;
} catch (const std::bad_alloc&) {
    request->stage.store(CloudResourceStage::Conflict, std::memory_order_release);
    if (request->gate.IsCancelled()) {
        FinishRequest(*request);
    }
    ESP_LOGE(TAG, "operation=resolve_conflict stage=submit result=no_memory");
    return false;
}

void CloudCancelResourceRequest(const CloudResourceRequestPtr& request) try {
    if (!request || request->completed.load(std::memory_order_acquire)) {
        return;
    }
    request->gate.RequestCancel();
    auto expected = CloudResourceStage::Conflict;
    if (request->stage.compare_exchange_strong(expected, CloudResourceStage::Finished, std::memory_order_acq_rel)) {
        request->completed.store(true, std::memory_order_release);
        return;
    }
    if (!request->completed.load(std::memory_order_acquire) &&
        !TaskExecutor::Schedule([request] { request->gate.AbortBoundHttp(); }, TaskDomain::Cleanup)) {
        ESP_LOGW(TAG, "operation=cancel stage=abort_submit result=rejected action=retain_cancel_until_timeout");
    }
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "operation=cancel stage=allocate result=no_memory action=retain_cancel_until_timeout");
}

bool CloudResourcesBusy() {
    std::lock_guard<std::mutex> lock(s_mutex);
    const auto request = s_request.lock();
    return request && !request->completed.load(std::memory_order_acquire);
}
