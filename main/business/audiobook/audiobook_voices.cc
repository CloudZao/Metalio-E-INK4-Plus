#include <cstring>
#include <mutex>
#include <utility>
#include <cJSON.h>
#include <esp_log.h>
#include "audiobook_voices.h"
#include "boards/common/board/board.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/network/http/api_http.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "AudiobookVoices";
static constexpr int kHttpTimeoutMs = 15000;

static std::mutex s_mutex;
static std::shared_ptr<const AudiobookVoiceCatalog> s_catalog;
static AudiobookVoiceLoadState s_state = AudiobookVoiceLoadState::Idle;
static std::string s_error;
static bool s_fetch_inflight = false;
static std::vector<std::function<void()>> s_waiters;

static void NotifyWaiters() {
    std::vector<std::function<void()>> waiters;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        waiters.swap(s_waiters);
        s_fetch_inflight = false;
    }
    for (auto& cb : waiters) {
        if (cb) {
            cb();
        }
    }
}

static void MarkFetchFailedLocked(const char* message) {
    if (s_catalog && !s_catalog->voices.empty()) {
        s_state = AudiobookVoiceLoadState::Ready;  // 保留旧表
    } else {
        s_state = AudiobookVoiceLoadState::Failed;
    }
    s_error = message != nullptr ? message : "voices fetch failed";
}

static bool ParseVoicesJson(const std::string& body, std::vector<AudiobookVoice>& out, std::string& error) {
    out.clear();
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_Parse(body.c_str()), cJSON_Delete);
    if (!root || !cJSON_IsArray(root.get())) {
        error = "voices json invalid";
        return false;
    }
    const int n = cJSON_GetArraySize(root.get());
    if (n > 512) {
        error = "voices count too large";
        return false;
    }
    if (n > 0) {
        out.reserve(static_cast<size_t>(n));
    }
    for (int i = 0; i < n; ++i) {
        const cJSON* item = cJSON_GetArrayItem(root.get(), i);
        if (!cJSON_IsObject(item)) {
            error = "voices entry invalid";
            return false;
        }
        const cJSON* per = cJSON_GetObjectItemCaseSensitive(item, "per");
        const cJSON* name = cJSON_GetObjectItemCaseSensitive(item, "name");
        if (!cJSON_IsString(per) || per->valuestring == nullptr || per->valuestring[0] == '\0' ||
            !cJSON_IsString(name) || name->valuestring == nullptr || name->valuestring[0] == '\0' ||
            std::strlen(per->valuestring) > 64 || std::strlen(name->valuestring) > 128) {
            error = "voices entry invalid";
            return false;
        }
        out.push_back(AudiobookVoice{per->valuestring, name->valuestring});
    }
    if (out.empty()) {
        error = "voices empty";
        return false;
    }
    return true;
}

static bool FetchVoicesHttp(std::vector<AudiobookVoice>& out, std::string& error) {
    out.clear();
    const char* url = kApiAudiobookVoicesUrl;
    if (url == nullptr || url[0] == '\0') {
        error = "voices url empty";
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
    http->SetTimeout(kHttpTimeoutMs);
    ApiApplyCommonHeaders(http);
    if (!http->Open("GET", url)) {
        error = "voices open failed code=" + std::to_string(http->GetLastError());
        return false;
    }
    const int status = http->GetStatusCode();
    std::string body;
    char buffer[2048];
    for (;;) {
        const int count = http->Read(buffer, sizeof(buffer));
        if (count == 0) {
            break;
        }
        if (count < 0 || static_cast<size_t>(count) > 64 * 1024 - body.size()) {
            error = count < 0 ? "voices read failed" : "voices response too large";
            http->Close();
            return false;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    http->Close();
    if (status < 200 || status >= 300) {
        error = "HTTP " + std::to_string(status);
        return false;
    }
    return ParseVoicesJson(body, out, error);
}

static void RunFetch() {
    PowerNeedHold hold(PowerNeed::OtaDownload);
    std::vector<AudiobookVoice> voices;
    std::string error;
    const bool ok = FetchVoicesHttp(voices, error);
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (ok) {
            auto catalog = std::make_shared<AudiobookVoiceCatalog>();
            catalog->voices = std::move(voices);
            s_catalog = std::move(catalog);
            s_state = AudiobookVoiceLoadState::Ready;
            s_error.clear();
        } else {
            MarkFetchFailedLocked(error.empty() ? "voices fetch failed" : error.c_str());
        }
    }
    if (ok) {
        ESP_LOGI(TAG, "operation=voices result=success count=%u",
                 static_cast<unsigned>(AudiobookVoiceGetCatalog()->voices.size()));
    } else {
        ESP_LOGW(TAG, "operation=voices result=failed reason=%s", error.c_str());
    }
    NotifyWaiters();
}

static bool CatalogReadyLocked() {
    return s_state == AudiobookVoiceLoadState::Ready && s_catalog && !s_catalog->voices.empty();
}

std::shared_ptr<const AudiobookVoiceCatalog> AudiobookVoiceGetCatalog() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_catalog;
}

AudiobookVoiceLoadState AudiobookVoiceGetLoadState() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_state;
}

std::string AudiobookVoiceLastError() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_error;
}

bool AudiobookVoiceEnsureLoaded(std::function<void()> on_done, bool force) {
    std::function<void()> ready_cb;
    bool need_schedule = false;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (!force && CatalogReadyLocked()) {
            ready_cb = std::move(on_done);
        } else {
            if (on_done) {
                s_waiters.push_back(std::move(on_done));
            }
            if (!s_fetch_inflight) {
                s_fetch_inflight = true;
                s_state = AudiobookVoiceLoadState::Loading;
                s_error.clear();
                need_schedule = true;
            }
        }
    }
    if (ready_cb) {
        ready_cb();
        return true;
    }
    if (!need_schedule) {
        return true;
    }
    if (!TaskExecutor::Schedule(
            [] {
                try {
                    RunFetch();
                } catch (...) {
                    {
                        std::lock_guard<std::mutex> lock(s_mutex);
                        MarkFetchFailedLocked("voices fetch exception");
                    }
                    ESP_LOGE(TAG, "operation=voices result=exception");
                    NotifyWaiters();
                }
            },
            TaskDomain::NetworkIo)) {
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            MarkFetchFailedLocked("schedule failed");
        }
        NotifyWaiters();
        return false;
    }
    return true;
}
