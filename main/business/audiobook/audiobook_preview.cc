#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <vector>
#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include "audiobook_preview.h"
#include "audiobook_voices.h"
#include "boards/common/board/board.h"
#include "business/app_store/app_audio_mp3.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "AudiobookPreview";
static constexpr int kHttpTimeoutMs = 20000;
static constexpr size_t kMaxPreviewBytes = 512 * 1024;
// 与 AppAudio 相同：minimp3 解码器与 scratch 需要大栈，放在 PSRAM。
static constexpr size_t kPreviewStackBytes = 64 * 1024;
static constexpr UBaseType_t kPreviewPriority = configMAX_PRIORITIES - 2;

static std::atomic<bool> s_worker_running{false};
static std::atomic<uint32_t> s_generation{0};
static void* const s_playback_owner = &s_generation;

struct PreviewMp3Buffer {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

struct PreviewJob {
    std::shared_ptr<AudiobookPreviewResult> result;
    std::string voice;
    int speed = 0;
    uint32_t generation = 0;
};

static bool PreviewMp3Read(void* context, uint64_t offset, void* buffer, size_t bytes) {
    auto* src = static_cast<PreviewMp3Buffer*>(context);
    if (src == nullptr || buffer == nullptr || offset > src->size || bytes > src->size - offset) {
        return false;
    }
    std::memcpy(buffer, src->data + offset, bytes);
    return true;
}

static void FillError(AudiobookPreviewResult& result, const char* message) {
    result.ok = false;
    std::snprintf(result.error, sizeof(result.error), "%s", message != nullptr ? message : "preview failed");
}

static bool DownloadPreviewMp3(const char* per, int spd, std::string& body, std::string& error,
                               const std::function<bool()>& wanted) {
    body.clear();
    const char* url = kApiAudiobookPreviewUrl;
    if (url == nullptr || url[0] == '\0') {
        error = "preview url empty";
        return false;
    }
    if (!Board::GetInstance().EnsureNetworkReady()) {
        error = "network not ready";
        return false;
    }
    auto network = Board::GetInstance().GetNetwork();
    auto http = network ? network->CreateHttp(0) : nullptr;
    if (!http) {
        error = "http create failed";
        return false;
    }
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(cJSON_CreateObject(), cJSON_Delete);
    if (!json || !cJSON_AddStringToObject(json.get(), "per", per) ||
        !cJSON_AddNumberToObject(json.get(), "spd", spd)) {
        error = "request allocation failed";
        return false;
    }
    std::unique_ptr<char, decltype(&cJSON_free)> request(cJSON_PrintUnformatted(json.get()), cJSON_free);
    if (!request) {
        error = "request allocation failed";
        return false;
    }
    http->SetTimeout(kHttpTimeoutMs);
    ApiApplyJsonHeaders(http);
    http->SetContent(std::string(request.get()));
    if (!http->Open("POST", url)) {
        error = "preview open failed";
        return false;
    }
    const int status = http->GetStatusCode();
    char buffer[2048];
    while (wanted()) {
        const int count = http->Read(buffer, sizeof(buffer));
        if (count == 0) {
            break;
        }
        if (count < 0 || body.size() + static_cast<size_t>(count) > kMaxPreviewBytes) {
            error = count < 0 ? "audio read failed" : "audio too large";
            http->Close();
            return false;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    if (!wanted()) {
        error = "cancelled";
        http->Close();
        return false;
    }
    http->Close();
    if (status < 200 || status >= 300) {
        error = "HTTP " + std::to_string(status);
        body.clear();
        return false;
    }
    if (body.empty() || body.size() > kMaxPreviewBytes) {
        error = body.empty() ? "empty audio" : "audio too large";
        body.clear();
        return false;
    }
    ESP_LOGI(TAG, "operation=preview_download result=success bytes=%u", static_cast<unsigned>(body.size()));
    return true;
}

// codec->Start() 会读 NVS，必须在内部 RAM 栈（TaskDomain::Audio）执行，不能在 PSRAM 栈直接调用。
static bool AcquirePreviewPlayback() {
    std::atomic<int> result{0};
    if (!TaskExecutor::Schedule(
            [&result] {
                try {
                    result.store(
                        AudioRuntime::GetInstance().AcquireLocalPlayback(s_playback_owner, true) ? 1 : -1);
                } catch (...) {
                    AudioRuntime::GetInstance().ReleaseLocalPlayback(s_playback_owner);
                    result.store(-1);
                }
            },
            TaskDomain::Audio)) {
        return false;
    }
    while (result.load() == 0) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return result.load() == 1;
}

static bool PlayPreviewMp3(const std::string& body, const std::function<bool()>& still_wanted, std::string& error) {
    PreviewMp3Buffer source{reinterpret_cast<const uint8_t*>(body.data()), body.size()};
    AppAudioMp3Reader reader;
    const int opened = reader.Open(PreviewMp3Read, &source, body.size());
    if (opened != XZ_APP_OK) {
        error = "mp3 open failed code=" + std::to_string(opened);
        return false;
    }
    if (!still_wanted()) {
        return false;
    }
    if (!AcquirePreviewPlayback()) {
        error = "audio acquire failed";
        return false;
    }
    struct ReleasePlayback {
        ~ReleasePlayback() { AudioRuntime::GetInstance().ReleaseLocalPlayback(s_playback_owner); }
    } release_playback;
    // 本地播放资源只持有 I2S；另持 PA 需求，避免 Idle 状态下被电源策略关闭。
    PowerNeedHold playback_power(PowerNeed::LocalPlayback);
    std::vector<int16_t> pcm;
    while (still_wanted()) {
        const int next = reader.Next(pcm);
        if (next == 1) {
            // 等待 DMA 尾帧输出，期间继续响应音色切换。
            for (int i = 0; i < 10 && still_wanted(); ++i) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            return still_wanted();
        }
        if (next != XZ_APP_OK || pcm.empty()) {
            error = "mp3 decode failed code=" + std::to_string(next);
            break;
        }
        if (!still_wanted()) {
            break;
        }
        if (!AudioRuntime::GetInstance().WriteLocalPlayback(s_playback_owner, pcm)) {
            error = "audio write failed";
            break;
        }
    }
    return false;
}

static void RunPreview(PreviewJob& job) {
    auto& result = *job.result;
    const auto wanted = [&job]() { return job.generation == s_generation.load(); };
    try {
        PowerNeedHold hold(PowerNeed::AudioSession);
        std::string body, error;
        if (!wanted()) {
            FillError(result, "cancelled");
        } else if (!DownloadPreviewMp3(job.voice.c_str(), job.speed, body, error, wanted)) {
            FillError(result, error.c_str());
        } else if (!wanted()) {
            FillError(result, "cancelled");
        } else if (!PlayPreviewMp3(body, wanted, error)) {
            FillError(result, wanted() ? error.c_str() : "cancelled");
        } else {
            result.ok = true;
        }
    } catch (...) {
        FillError(result, "preview exception");
    }
    if (!result.ok && std::strcmp(result.error, "cancelled") != 0) {
        ESP_LOGE(TAG, "operation=preview result=failed reason=%s", result.error);
    }
    result.completed.store(true, std::memory_order_release);
}

static void PreviewTask(void* context) {
    auto job = std::unique_ptr<PreviewJob>(static_cast<PreviewJob*>(context));
    RunPreview(*job);
    job.reset();
    s_worker_running.store(false);
    vTaskDeleteWithCaps(nullptr);
}

bool AudiobookPreviewSettled() { return !s_worker_running.load(); }

AudiobookPreviewRequest AudiobookPreviewPlay(const char* per, int spd) try {
    auto result = std::make_shared<AudiobookPreviewResult>();
    if (s_worker_running.load() || !per || !per[0]) {
        ESP_LOGE(TAG, "operation=preview result=unavailable");
        FillError(*result, "preview unavailable");
        result->completed.store(true);
        return result;
    }
    const uint32_t generation = s_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    auto job = std::make_unique<PreviewJob>(PreviewJob{result, per,
        std::clamp(spd, kAudiobookSpeedMin, kAudiobookSpeedMax), generation});
    s_worker_running.store(true);
    if (FirmwareCreateTask(PreviewTask, "ab_preview", kPreviewStackBytes, job.get(), kPreviewPriority, nullptr,
                           tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_worker_running.store(false);
        ESP_LOGE(TAG, "operation=preview result=schedule_failed");
        FillError(*result, "schedule failed");
        result->completed.store(true);
    } else {
        job.release();
    }
    return result;
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=preview result=no_memory");
    return {};
}

void AudiobookPreviewStop() {
    s_generation.fetch_add(1);
    // 后台任务在当前有界写入返回后释放硬件。
}
