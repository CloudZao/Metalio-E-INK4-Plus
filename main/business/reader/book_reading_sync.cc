#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <cJSON.h>
#include <dirent.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <network_interface.h>
#include <sys/stat.h>
#include <sys/time.h>
#include "boards/common/board/board.h"
#include "boards/common/storage/sd_access.h"
#include "book_home_snapshot.h"
#include "book_library.h"
#include "book_reading_sync.h"
#include "book_session.h"
#include "infra/network/endpoints/cloudzao_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/network/http/download_gate.h"
#include "infra/storage/sd_data_layout.h"
#include "sysmgmt/power/policy/power_policy.h"

static constexpr const char* kSyncTag = "ReadingSync";

static bool IsRecordDirectory(const char* name) {
    const size_t size = std::strlen(name);
    return (size == 64 || (size == 101 && name[64] == '-')) &&
           std::strspn(name, "0123456789abcdef") >= 64;
}

static BookReadingSyncResult AppendBook(const std::string& directory, bool active_record, int64_t reported_at,
                                        std::string& history, std::string& unfinished) {
    SdBookRecord record;
    const auto metadata = SdDataReadBookRecord(directory, record);
    if (metadata == SdBookRecordStatus::Missing) {
        return BookReadingSyncResult::Ok;
    }
    if (metadata == SdBookRecordStatus::Invalid) {
        ESP_LOGE(kSyncTag, "operation=collect stage=metadata result=unreadable");
        return BookReadingSyncResult::MetadataUnreadable;
    }
    BookSession::ReadingSyncPeek progress;
    const auto position = directory + kSdBookProgressFile;
    if (BookSession::PeekProgressRecord(position.c_str(), progress, reported_at) == SdBookRecordStatus::Invalid) {
        ESP_LOGE(kSyncTag, "operation=collect stage=progress result=unreadable");
        return BookReadingSyncResult::ProgressUnreadable;
    }
    const auto name = record.relative_path.substr(record.relative_path.find_last_of('/') + 1);
    struct stat source{};
    bool on_shelf = false;
    if (active_record) {
        const auto path = std::string(SD_PATH_BOOKS) + "/" + record.relative_path;
        if (stat(path.c_str(), &source) == 0) {
            on_shelf = S_ISREG(source.st_mode) && record.file_size == static_cast<uint64_t>(source.st_size) &&
                       record.mtime == source.st_mtime;
        } else if (errno != ENOENT && errno != ENOTDIR) {
            ESP_LOGE(kSyncTag, "operation=collect stage=book_presence errno=%d", errno);
            return BookReadingSyncResult::ReadingRecordsUnreadable;
        }
    }
    const bool add_unfinished = on_shelf && progress.progress_x10 < 1000;
    const bool add_history = progress.reading_seconds != 0 || progress.progress_x10 > 0;
    if (!add_unfinished && !add_history) {
        return BookReadingSyncResult::Ok;
    }
    const bool has_read_time = progress.last_read_at_ms > 0 && progress.last_read_at_ms <= reported_at;
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> item(cJSON_CreateObject(), &cJSON_Delete);
    if (!item || !cJSON_AddStringToObject(item.get(), "bookId", record.key.c_str()) ||
        !cJSON_AddStringToObject(item.get(), "name", name.c_str()) ||
        !cJSON_AddNumberToObject(item.get(), "readingSeconds", progress.reading_seconds) ||
        !cJSON_AddNumberToObject(item.get(), "todayReadingSeconds", progress.today_reading_seconds) ||
        !(has_read_time ? cJSON_AddNumberToObject(item.get(), "lastReadAt", progress.last_read_at_ms)
                        : cJSON_AddNullToObject(item.get(), "lastReadAt")) ||
        !cJSON_AddNumberToObject(item.get(), "progress", std::max(0, progress.progress_x10) / 10.0)) {
        return BookReadingSyncResult::NoMemory;
    }
    std::unique_ptr<char, decltype(&cJSON_free)> json(cJSON_PrintUnformatted(item.get()), &cJSON_free);
    if (!json) {
        return BookReadingSyncResult::NoMemory;
    }
    if (add_history) {
        if (!history.empty()) {
            history += ',';
        }
        history += json.get();
    }
    if (add_unfinished) {
        if (!unfinished.empty()) {
            unfinished += ',';
        }
        unfinished += json.get();
    }
    return BookReadingSyncResult::Ok;
}

template <typename Visit>
static BookReadingSyncResult VisitReadingDirectories(const std::string& path, const DownloadGate& gate, Visit visit) {
    std::unique_ptr<DIR, decltype(&closedir)> directory(opendir(path.c_str()), &closedir);
    if (!directory) {
        if (errno == ENOENT) {
            return BookReadingSyncResult::Ok;
        }
        ESP_LOGE(kSyncTag, "operation=collect stage=directory_open errno=%d", errno);
        return BookReadingSyncResult::ReadingRecordsUnreadable;
    }
    unsigned scanned = 0;
    while (!gate.IsCancelled()) {
        errno = 0;
        const auto* entry = readdir(directory.get());
        if (!entry) {
            if (errno == 0) {
                return BookReadingSyncResult::Ok;
            }
            ESP_LOGE(kSyncTag, "operation=collect stage=directory_read errno=%d", errno);
            return BookReadingSyncResult::ReadingRecordsUnreadable;
        }
        if (entry->d_type != DT_REG) {
            const auto result = visit(entry->d_name);
            if (result != BookReadingSyncResult::Ok) {
                return result;
            }
        }
        if ((++scanned & 15u) == 0) {
            vTaskDelay(1);
        }
    }
    return BookReadingSyncResult::Cancelled;
}

BookReadingSyncResult RunBookReadingSync(DownloadGate& gate) try {
    if (gate.IsCancelled()) {
        return BookReadingSyncResult::Cancelled;
    }
    PowerNeedHold network_hold(PowerNeed::ForegroundNetwork);
    auto& board = Board::GetInstance();
    const int64_t connect_deadline = esp_timer_get_time() + 30000000;
    while (!gate.IsCancelled()) {
        if (board.GetNetworkErrorText(nullptr) || board.IsWifiConfigMode()) {
            return BookReadingSyncResult::NetworkUnavailable;
        }
        if (board.IsNetworkReady()) {
            break;
        }
        const auto remaining = (connect_deadline - esp_timer_get_time()) / 1000;
        if (remaining <= 0) {
            ESP_LOGW(kSyncTag, "operation=connect result=timeout");
            return BookReadingSyncResult::NetworkUnavailable;
        }
        if (!board.EnsureNetworkReady(static_cast<int>(std::min<int64_t>(remaining, 1000)))) {
            vTaskDelay(1);
        }
    }
    const auto progress_deadline = esp_timer_get_time() + 5000000;
    while (!gate.IsCancelled() && BookSession::ProgressWritesPending()) {
        if (esp_timer_get_time() >= progress_deadline) {
            ESP_LOGW(kSyncTag, "operation=collect stage=pending_progress result=timeout");
            return BookReadingSyncResult::ProgressSaveTimeout;
        }
        vTaskDelay(1);
    }
    if (gate.IsCancelled()) {
        return BookReadingSyncResult::Cancelled;
    }
    timeval now{};
    if (gettimeofday(&now, nullptr) != 0 || now.tv_sec < 1735689600 || now.tv_sec >= 4102444800LL) {
        ESP_LOGW(kSyncTag, "operation=collect stage=reported_at result=invalid_clock");
        return BookReadingSyncResult::InvalidClock;
    }
    const auto week = BookHomeSnapshotLoadWeekStats(now.tv_sec);
    const auto totals = BookHomeSnapshotLoadAggregateStats();
    if (!week.valid) {
        ESP_LOGW(kSyncTag, "operation=collect stage=device_snapshot result=unavailable");
        return BookReadingSyncResult::DeviceSnapshotUnavailable;
    }
    const auto reported_at = static_cast<int64_t>(now.tv_sec) * 1000 + now.tv_usec / 1000;
    std::string history, unfinished;
    const std::string root(SD_PATH_BOOK_STATE);
    const auto mount_generation = SdAccessMountGeneration();
    const auto collect_result = VisitReadingDirectories(root, gate, [&](const char* name) {
        if (DetectFormatByPath(name) == BookFormat::kUnknown) {
            return BookReadingSyncResult::Ok;
        }
        const auto folder = root + "/" + name;
        return VisitReadingDirectories(folder, gate, [&](const char* key) {
            if (!IsRecordDirectory(key)) {
                return BookReadingSyncResult::Ok;
            }
            return AppendBook(folder + "/" + key, std::strlen(key) == 64, reported_at, history, unfinished);
        });
    });
    if (gate.IsCancelled()) {
        return BookReadingSyncResult::Cancelled;
    }
    if (collect_result != BookReadingSyncResult::Ok) {
        if (collect_result == BookReadingSyncResult::NoMemory) {
            ESP_LOGE(kSyncTag, "operation=collect stage=serialize result=no_memory");
        }
        return collect_result;
    }
    if (SdAccessMountGeneration() != mount_generation) {
        ESP_LOGW(kSyncTag, "operation=collect stage=reading_records result=media_changed");
        return BookReadingSyncResult::MediaChanged;
    }
    auto* network = board.GetNetwork();
    auto http = network ? network->CreateHttp(0) : nullptr;
    if (!http) {
        ESP_LOGE(kSyncTag, "operation=upload stage=create_http result=unavailable");
        return BookReadingSyncResult::HttpUnavailable;
    }
    std::string body = "{\"reportedAt\":" + std::to_string(reported_at) +
                       ",\"totalReadingSeconds\":" + std::to_string(totals.total_seconds) +
                       ",\"weeklyReadingSeconds\":" + std::to_string(week.total_seconds) +
                       ",\"historyBooks\":[";
    body.reserve(body.size() + history.size() + unfinished.size() + 24);
    body += history;
    std::string{}.swap(history);
    body += "],\"unfinishedBooks\":[";
    body += unfinished;
    body += "]}";
    std::string{}.swap(unfinished);
    ApiApplyJsonHeaders(http);
    http->SetTimeout(10000);
    http->SetRequestDeadline(esp_timer_get_time() + 10000000);
    http->SetContent(std::move(body));
    DownloadGate::Binding binding(&gate, http.get(), true);
    if (!binding) {
        return BookReadingSyncResult::Cancelled;
    }
    int status = -1;
    if (http->Open("POST", cloudzao_reading_sync_url) && !gate.IsCancelled()) {
        status = http->GetStatusCode();
    }
    if (gate.IsCancelled()) {
        return BookReadingSyncResult::Cancelled;
    }
    if (status < 200 || status >= 300) {
        ESP_LOGW(kSyncTag, "operation=upload stage=request status=%d error=%d", status, http->GetLastError());
        return status >= 100 && status <= 599 ? static_cast<BookReadingSyncResult>(status)
                                              : BookReadingSyncResult::HttpRequestFailed;
    }
    ESP_LOGI(kSyncTag, "operation=upload result=accepted status=%d", status);
    return BookReadingSyncResult::Ok;
} catch (const std::bad_alloc&) {
    ESP_LOGE(kSyncTag, "operation=sync result=no_memory");
    return BookReadingSyncResult::NoMemory;
}
