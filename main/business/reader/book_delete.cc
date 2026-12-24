#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "boards/common/storage/sd_access.h"
#include "infra/storage/sd_paths.h"
#include "business/reader/reader.h"
#include "business/transfer/sd_files.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"
#include "book_delete.h"

static constexpr const char* TAG = "BookDelete";
static std::mutex s_mutex;
static std::weak_ptr<BookDeleteResult> s_request;
static bool BookDeleteShouldStop(const BookDeleteResult* work) {
    return work->cancelled.load() || SdAccessIsQuiescing();
}

static void RunBookDelete(BookDeleteResult* work) {
    try {
        SdAccessTransaction access;
        if (!access) {
            work->failed = 1;
            ESP_LOGW(TAG, "book batch delete access unavailable");
        } else {
            for (size_t i = 0; i < work->entries.size() && !BookDeleteShouldStop(work); ++i) {
                auto& entry = work->entries[i];
                const bool folder = entry.kind == BookDirEntry::Kind::kFolder;
                const auto& path = folder ? entry.path : entry.book.path;
                uint32_t removed = 0;
                const bool valid = path.find('\0') == std::string::npos &&
                                   (folder || DetectFormatByPath(path.c_str()) != BookFormat::kUnknown);
                const bool ok = valid && SdFileDelete(path.c_str(), folder, &removed, &work->cancelled,
                                                      SdFileDeletePolicy::Bookshelf) == SdFileStatus::Ok;
                if (ok) {
                    work->removed[i] = 1;
                } else if (!BookDeleteShouldStop(work)) {
                    ++work->failed;
                    ESP_LOGW(TAG, "book batch delete item failed kind=%s",
                             entry.kind == BookDirEntry::Kind::kFolder ? "folder" : "book");
                }
                vTaskDelay(1);
            }
        }
    } catch (const std::bad_alloc&) {
        ++work->failed;
        ESP_LOGE(TAG, "book batch delete failed stage=allocate");
    }
    work->stopped = BookDeleteShouldStop(work);
    InvalidateBookLibraryCache();
}

BookDeleteRequest BookDeleteStart(const std::vector<BookDirEntry>& entries, std::function<void()> completed) try {
    std::lock_guard<std::mutex> lock(s_mutex);
    const auto previous = s_request.lock();
    if (entries.empty() || (previous && !previous->completed.load(std::memory_order_acquire))) {
        return {};
    }
    auto request = std::make_shared<BookDeleteResult>();
    request->entries = entries;
    request->removed.resize(entries.size(), 0);
    request->started_us = esp_timer_get_time();
    if (!TaskExecutor::Schedule([request, completed = std::move(completed)]() {
        {
            PowerNeedHold awake(PowerNeed::StandbyInhibit);
            RunBookDelete(request.get());
        }
        request->completed.store(true, std::memory_order_release);
        if (completed) {
            completed();
        }
    }, TaskDomain::Image)) {
        return {};
    }
    s_request = request;
    return request;
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=delete stage=submit result=no_memory");
    return {};
}

void BookDeleteCancel(const BookDeleteRequest& request) {
    if (request) {
        request->cancelled.store(true);
    }
}
