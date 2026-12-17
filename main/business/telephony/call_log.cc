#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <vector>
#include <cJSON.h>
#include <esp_log.h>
#include "boards/common/storage/sd_access.h"
#include "call_log.h"
#include "infra/storage/sd_paths.h"
#include "phone_storage.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* kTag = "CallLog";
static constexpr size_t kMaxEntries = 100;
static constexpr size_t kMaxFileBytes = 32 * 1024;

static std::mutex s_mutex;
static CallLogList s_snapshot = std::make_shared<const std::vector<CallLogEntry>>();
static uint32_t s_version = 0;
static bool s_loaded = false;
static bool s_dirty = false;
static bool s_running = false;
static std::unique_ptr<SdAccessDeferredTransaction> s_access;  // 追加后预留，待机卸卡会等待写完

static const char* DirectionName(CallLogDirection d) {
    switch (d) {
        case CallLogDirection::Incoming:
            return "in";
        case CallLogDirection::Missed:
            return "missed";
        case CallLogDirection::Outgoing:
        default:
            return "out";
    }
}

static CallLogDirection ParseDirection(const char* s) {
    if (s != nullptr && std::strcmp(s, "in") == 0) {
        return CallLogDirection::Incoming;
    }
    if (s != nullptr && std::strcmp(s, "missed") == 0) {
        return CallLogDirection::Missed;
    }
    return CallLogDirection::Outgoing;
}

// 调用方持有 s_mutex
static void PublishLocked(std::vector<CallLogEntry>&& entries) {
    s_snapshot = std::make_shared<const std::vector<CallLogEntry>>(std::move(entries));
    ++s_version;
}

// 新记录在前，最多复制显示和保存所需的记录。
static std::vector<CallLogEntry> BuildCallLogSnapshot(const CallLogEntry* newer, size_t count,
                                                      const std::vector<CallLogEntry>& older) {
    const size_t keep = std::min(kMaxEntries - count, older.size());
    std::vector<CallLogEntry> entries;
    entries.reserve(count + keep);
    for (size_t index = 0; index < count; ++index) {
        entries.push_back(newer[index]);
    }
    for (size_t index = 0; index < keep; ++index) {
        entries.push_back(older[index]);
    }
    return entries;
}

static bool LoadFile(std::vector<CallLogEntry>& out) {
    PhoneStorageJson root(nullptr, cJSON_Delete);
    if (!PhoneStorageRead(kTag, SD_PATH_CALL_LOG, kMaxFileBytes, root)) {
        return false;
    }
    if (!root) {
        return true;
    }
    const cJSON* calls = cJSON_GetObjectItemCaseSensitive(root.get(), "calls");
    if (!cJSON_IsArray(calls) || cJSON_GetArraySize(calls) > kMaxEntries) {
        ESP_LOGE(kTag, "operation=load stage=records result=invalid");
        return false;
    }
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, calls) {
        const cJSON* number = cJSON_GetObjectItemCaseSensitive(item, "number");
        const size_t number_length =
            cJSON_IsString(number) ? std::strlen(number->valuestring) : sizeof(CallLogEntry::number);
        if (number_length >= sizeof(CallLogEntry::number)) {
            ESP_LOGE(kTag, "operation=load stage=number result=invalid");
            return false;
        }
        CallLogEntry entry;
        std::memcpy(entry.number, number->valuestring, number_length + 1);
        const cJSON* dir = cJSON_GetObjectItemCaseSensitive(item, "dir");
        entry.direction = ParseDirection(cJSON_IsString(dir) ? dir->valuestring : nullptr);
        const cJSON* start = cJSON_GetObjectItemCaseSensitive(item, "start");
        if (!cJSON_IsNumber(start) || start->valuedouble < 0 || start->valuedouble >= 9223372036854775808.0) {
            ESP_LOGE(kTag, "operation=load stage=start result=invalid");
            return false;
        }
        entry.start_epoch = static_cast<int64_t>(start->valuedouble);
        const cJSON* duration = cJSON_GetObjectItemCaseSensitive(item, "duration");
        if (!cJSON_IsNumber(duration) || duration->valuedouble < 0 || duration->valuedouble > UINT32_MAX) {
            ESP_LOGE(kTag, "operation=load stage=duration result=invalid");
            return false;
        }
        entry.duration_s = static_cast<uint32_t>(duration->valuedouble);
        out.push_back(entry);
    }
    return true;
}

static bool SaveFile(const std::vector<CallLogEntry>& entries) {
    PhoneStorageJson root(cJSON_CreateObject(), cJSON_Delete);
    cJSON* calls = root ? cJSON_AddArrayToObject(root.get(), "calls") : nullptr;
    if (!calls) {
        ESP_LOGE(kTag, "operation=save stage=json result=no_memory");
        return false;
    }
    for (const auto& entry : entries) {
        cJSON* item = cJSON_CreateObject();
        if (item) {
            cJSON_AddItemToArray(calls, item);
        }
        if (!item || !cJSON_AddStringToObject(item, "dir", DirectionName(entry.direction)) ||
            !cJSON_AddStringToObject(item, "number", entry.number) ||
            !cJSON_AddNumberToObject(item, "start", static_cast<double>(entry.start_epoch)) ||
            !cJSON_AddNumberToObject(item, "duration", entry.duration_s)) {
            ESP_LOGE(kTag, "operation=save stage=json result=no_memory");
            return false;
        }
    }
    return PhoneStorageWrite(kTag, SD_PATH_TELEPHONY, SD_PATH_CALL_LOG, root.get());
}

static void CallLogWorker() {
    try {
        std::optional<SdAccessTransaction> transaction;
        while (true) {
            bool need_load = false;
            CallLogList to_save;
            bool need_save = false;
            std::unique_ptr<SdAccessDeferredTransaction> deferred;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                deferred = std::move(s_access);
                need_load = !s_loaded;
                if (!need_load && s_dirty) {
                    to_save = s_snapshot;
                    s_dirty = false;
                    need_save = true;
                }
                if (!need_load && !need_save) {
                    s_running = false;
                    break;
                }
            }
            if (deferred && !transaction) {
                transaction.emplace(*deferred);
            }
            if (need_load) {
                std::vector<CallLogEntry> loaded;
                const bool ok = LoadFile(loaded);
                std::lock_guard<std::mutex> lock(s_mutex);
                if (ok) {
                    // 加载完成前追加的记录在前，文件里的旧记录接在后面
                    if (s_snapshot->empty()) {
                        PublishLocked(std::move(loaded));
                    } else {
                        PublishLocked(BuildCallLogSnapshot(s_snapshot->data(), s_snapshot->size(), loaded));
                    }
                    s_loaded = true;
                } else {
                    s_running = false;  // 加载失败后停止，不覆盖原文件
                    return;
                }
            } else if (need_save && !SaveFile(*to_save)) {
                std::lock_guard<std::mutex> lock(s_mutex);
                s_dirty = true;
                s_running = false;
                return;
            }
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGE(kTag, "operation=worker result=no_memory");
        std::lock_guard<std::mutex> lock(s_mutex);
        s_access.reset();
        s_dirty = s_loaded || s_dirty;
        s_running = false;
    }
}

// 调用方持有 s_mutex
static void StartWorkerLocked() {
    if (s_running) {
        return;
    }
    s_running = true;
    if (!TaskExecutor::Schedule(CallLogWorker, TaskDomain::Storage)) {
        s_running = false;
        s_access.reset();
        ESP_LOGW(kTag, "operation=worker stage=submit result=unavailable");
    }
}

void CallLogRequestLoad() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_loaded || s_dirty) {
        StartWorkerLocked();
    }
}

void CallLogAppend(const CallLogEntry& entry) try {
    std::lock_guard<std::mutex> lock(s_mutex);
    auto entries = BuildCallLogSnapshot(&entry, 1, *s_snapshot);
    auto access = s_access ? nullptr : std::make_unique<SdAccessDeferredTransaction>();
    PublishLocked(std::move(entries));
    s_dirty = true;
    if (access && *access) {
        s_access = std::move(access);
    }
    StartWorkerLocked();
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=append result=no_memory");
}

bool CallLogRemove(const size_t* indices, size_t count) try {
    if (indices == nullptr || count == 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    std::vector<uint8_t> drop(s_snapshot->size(), 0);
    size_t removed = 0;
    for (size_t i = 0; i < count; ++i) {
        const size_t index = indices[i];
        if (index < drop.size() && drop[index] == 0) {
            drop[index] = 1;
            ++removed;
        }
    }
    if (removed == 0) {
        return false;
    }
    std::vector<CallLogEntry> entries;
    entries.reserve(s_snapshot->size() - removed);
    for (size_t i = 0; i < s_snapshot->size(); ++i) {
        if (drop[i] == 0) {
            entries.push_back((*s_snapshot)[i]);
        }
    }
    auto access = s_access ? nullptr : std::make_unique<SdAccessDeferredTransaction>();
    PublishLocked(std::move(entries));
    s_dirty = true;
    if (access && *access) {
        s_access = std::move(access);
    }
    StartWorkerLocked();
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=remove result=no_memory");
    return false;
}

CallLogList CallLogGet() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_snapshot;
}

uint32_t CallLogVersion() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_version;
}
