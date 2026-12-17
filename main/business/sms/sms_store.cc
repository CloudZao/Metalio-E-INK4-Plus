#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <dirent.h>
#include <cJSON.h>
#include <esp_log.h>
#include "boards/common/storage/sd_access.h"
#include "business/telephony/phone_contacts.h"
#include "business/telephony/phone_storage.h"
#include "infra/storage/sd_paths.h"
#include "sms_codec.h"
#include "sms_store.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* kTag = "SmsStore";
static constexpr size_t kMaxFileBytes = 512 * 1024;

static std::mutex s_mutex;
static std::condition_variable s_done;
static uint32_t s_saved_version = 0;
static SmsThreadList s_threads = std::make_shared<const std::vector<SmsThread>>();
static SmsMessageList s_messages = std::make_shared<const std::vector<SmsMessage>>();
static uint32_t s_version = 0;
static bool s_loaded = false;
static std::unordered_set<std::string> s_dirty_numbers;
static bool s_running = false;
static std::unique_ptr<SdAccessDeferredTransaction> s_access;

static std::vector<SmsThread> BuildThreads(const std::vector<SmsMessage>& messages) {
    std::unordered_map<std::string, size_t> index;
    std::vector<SmsThread> threads;
    threads.reserve(std::min(messages.size(), size_t{64}));
    for (const auto& msg : messages) {
        const std::string& key = msg.number;
        if (key.empty()) {
            continue;
        }
        const auto it = index.find(key);
        if (it == index.end()) {
            index.emplace(key, threads.size());
            SmsThread thread;
            thread.number = key;
            thread.preview = SmsMakePreview(msg.text);
            thread.time_epoch = msg.time_epoch;
            thread.unread = (!msg.read && msg.direction == SmsDirection::Incoming) ? 1 : 0;
            threads.push_back(std::move(thread));
        } else {
            auto& thread = threads[it->second];
            if (!msg.read && msg.direction == SmsDirection::Incoming) {
                ++thread.unread;
            }
            // messages 按新→旧；首次见到的已是最新预览，仅当时间更新才覆盖
            if (msg.time_epoch > thread.time_epoch) {
                thread.preview = SmsMakePreview(msg.text);
                thread.time_epoch = msg.time_epoch;
            }
        }
    }
    return threads;
}

static void PublishLocked(std::vector<SmsMessage>&& messages) {
    auto threads = BuildThreads(messages);
    auto message_snapshot = std::make_shared<const std::vector<SmsMessage>>(std::move(messages));
    auto thread_snapshot = std::make_shared<const std::vector<SmsThread>>(std::move(threads));
    s_messages = std::move(message_snapshot);
    s_threads = std::move(thread_snapshot);
    ++s_version;
}

static std::string SmsThreadDirectory(const std::string& number) {
    std::string name;
    for (char c : number) {
        // FAT 不允许星号，保留服务号码的可逆文件名编码。
        name += c == '*' ? "%2A" : std::string(1, c);
    }
    return std::string(SD_PATH_SMS) + "/" + name;
}

static std::string SmsDirectoryNumber(const char* name) {
    if (!SdIsValidFileName(name)) {
        return {};
    }
    std::string number(name);
    size_t pos = 0;
    while ((pos = number.find("%2A", pos)) != std::string::npos) {
        number.replace(pos, 3, "*");
        ++pos;
    }
    return !number.empty() && SmsNormalizeNumber(number) == number ? number : std::string{};
}

static bool LoadThread(const std::string& number, std::vector<SmsMessage>& out) {
    PhoneStorageJson root(nullptr, cJSON_Delete);
    const std::string path = SmsThreadDirectory(number) + "/messages.json";
    if (!PhoneStorageRead(kTag, path.c_str(), kMaxFileBytes, root)) {
        return false;
    }
    if (!root) {
        return true;
    }
    const cJSON* items = cJSON_GetObjectItemCaseSensitive(root.get(), "messages");
    if (!cJSON_IsArray(items) || cJSON_GetArraySize(items) > static_cast<int>(kSmsMaxMessages)) {
        ESP_LOGE(kTag, "operation=load stage=messages result=invalid");
        return false;
    }
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, items) {
        const cJSON* text = cJSON_GetObjectItemCaseSensitive(item, "text");
        const cJSON* time = cJSON_GetObjectItemCaseSensitive(item, "time");
        const cJSON* dir = cJSON_GetObjectItemCaseSensitive(item, "dir");
        const cJSON* read = cJSON_GetObjectItemCaseSensitive(item, "read");
        if (!cJSON_IsString(text) || !cJSON_IsNumber(time) ||
            !(time->valuedouble >= 0 && time->valuedouble < 9223372036854775808.0)) {
            ESP_LOGE(kTag, "operation=load stage=item result=invalid");
            return false;
        }
        SmsMessage msg;
        msg.number = number;
        msg.text = text->valuestring;
        const cJSON* receipt = cJSON_GetObjectItemCaseSensitive(item, "receipt");
        if (cJSON_IsString(receipt)) {
            msg.receipt = receipt->valuestring;
        }
        msg.time_epoch = static_cast<int64_t>(time->valuedouble);
        msg.direction = cJSON_IsString(dir) && std::strcmp(dir->valuestring, "out") == 0
            ? SmsDirection::Outgoing : SmsDirection::Incoming;
        msg.read = !cJSON_IsBool(read) || cJSON_IsTrue(read);
        out.push_back(std::move(msg));
    }
    return true;
}

static bool LoadMessages(std::vector<SmsMessage>& out, std::unordered_set<std::string>& changed) {
    SdAccessTransaction access;
    if (!access) {
        LogStorageError(kTag, access.Error());
        return false;
    }
    std::unique_ptr<DIR, decltype(&closedir)> directory(opendir(SD_PATH_SMS), closedir);
    if (!directory) {
        if (errno == ENOENT) {
            return true;
        }
        LogStorageError(kTag, StorageErrorFromErrno(StorageStage::Open, errno));
        return false;
    }
    for (;;) {
        errno = 0;
        const dirent* entry = readdir(directory.get());
        if (!entry) {
            if (errno) {
                LogStorageError(kTag, StorageErrorFromErrno(StorageStage::Read, errno));
                return false;
            }
            break;
        }
        const std::string number = SmsDirectoryNumber(entry->d_name);
        if (number.empty()) {
            continue;
        }
        struct stat info{};
        if (stat(SmsThreadDirectory(number).c_str(), &info) != 0) {
            LogStorageError(kTag, StorageErrorFromErrno(StorageStage::Open, errno));
            return false;
        }
        if (!S_ISDIR(info.st_mode)) {
            continue;
        }
        if (!LoadThread(number, out)) {
            return false;
        }
        std::stable_sort(out.begin(), out.end(), [](const SmsMessage& a, const SmsMessage& b) {
            return a.time_epoch > b.time_epoch;
        });
        for (size_t i = kSmsMaxMessages; i < out.size(); ++i) {
            changed.insert(out[i].number);
        }
        if (out.size() > kSmsMaxMessages) {
            out.resize(kSmsMaxMessages);
        }
    }
    return true;
}

static bool SaveThread(const std::string& number, const std::vector<SmsMessage>& messages) {
    if (number.empty() || SmsNormalizeNumber(number) != number) {
        ESP_LOGE(kTag, "operation=save stage=directory result=invalid_number");
        return false;
    }
    PhoneStorageJson msg_root(cJSON_CreateObject(), cJSON_Delete);
    cJSON* msg_arr = msg_root ? cJSON_AddArrayToObject(msg_root.get(), "messages") : nullptr;
    if (!msg_arr) {
        ESP_LOGE(kTag, "operation=save stage=messages result=no_memory");
        return false;
    }
    for (const auto& msg : messages) {
        if (msg.number != number) {
            continue;
        }
        cJSON* item = cJSON_CreateObject();
        if (!item || !cJSON_AddItemToArray(msg_arr, item) ||
            !cJSON_AddStringToObject(item, "dir", msg.direction == SmsDirection::Outgoing ? "out" : "in") ||
            !cJSON_AddStringToObject(item, "text", msg.text.c_str()) ||
            !cJSON_AddStringToObject(item, "receipt", msg.receipt.c_str()) ||
            !cJSON_AddNumberToObject(item, "time", static_cast<double>(msg.time_epoch)) ||
            !cJSON_AddBoolToObject(item, "read", msg.read)) {
            ESP_LOGE(kTag, "operation=save stage=message_item result=no_memory");
            return false;
        }
    }
    if (cJSON_GetArraySize(msg_arr) == 0) {
        SdAccessTransaction access;
        if (!access) {
            LogStorageError(kTag, access.Error());
            return false;
        }
        const std::string thread = SmsThreadDirectory(number);
        for (const char* suffix : {"/messages.json", "/messages.json.tmp", "/messages.json.backup"}) {
            if (unlink((thread + suffix).c_str()) != 0 && errno != ENOENT) {
                LogStorageError(kTag, StorageErrorFromErrno(StorageStage::Remove, errno));
                return false;
            }
        }
        if (rmdir(thread.c_str()) != 0 && errno != ENOENT && errno != ENOTEMPTY) {
            LogStorageError(kTag, StorageErrorFromErrno(StorageStage::Remove, errno));
            return false;
        }
        return true;
    }
    const std::string directory = SmsThreadDirectory(number);
    return PhoneStorageWrite(kTag, SD_PATH_SMS, (directory + "/messages.json").c_str(), msg_root.get(), directory.c_str());
}

static void SmsStoreWorker() {
    std::unordered_set<std::string> pending;
    try {
        std::optional<SdAccessTransaction> transaction;
        while (true) {
            SmsMessageList snapshot;
            uint32_t version;
            bool load;
            std::unique_ptr<SdAccessDeferredTransaction> deferred;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                if (s_loaded && s_dirty_numbers.empty()) {
                    s_running = false;
                    s_done.notify_all();
                    return;
                }
                deferred = std::move(s_access);
                pending = s_dirty_numbers;
                load = !s_loaded;
                snapshot = s_messages;
                version = s_version;
            }
            if (deferred && !transaction) {
                transaction.emplace(*deferred);
            }
            if (load) {
                std::vector<SmsMessage> messages;
                if (!LoadMessages(messages, pending)) {
                    break;
                }
                std::lock_guard<std::mutex> lock(s_mutex);
                s_dirty_numbers.insert(pending.begin(), pending.end());
                PublishLocked(std::move(messages));
                s_loaded = true;
                snapshot = s_messages;
                version = s_version;
            }
            if (!std::all_of(pending.begin(), pending.end(), [&](const std::string& number) {
                    return SaveThread(number, *snapshot);
                })) {
                break;
            }
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_version == version) {
                s_dirty_numbers.clear();
            }
            s_saved_version = version;
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGE(kTag, "operation=worker result=no_memory");
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    s_access.reset();
    s_running = false;
    s_done.notify_all();
}

static void StartWorkerLocked() {
    if (s_running) {
        return;
    }
    s_running = true;
    if (!TaskExecutor::Schedule(SmsStoreWorker, TaskDomain::Storage)) {
        s_running = false;
        s_access.reset();
        s_done.notify_all();
        ESP_LOGE(kTag, "operation=worker stage=submit result=unavailable");
    }
}

static bool UpdateThread(const std::string& number, bool remove) try {
    const std::string key = SmsNormalizeNumber(number);
    if (key.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_loaded) {
        StartWorkerLocked();
        return false;
    }
    if (std::none_of(s_messages->begin(), s_messages->end(), [&](const SmsMessage& message) {
            return message.number == key && (remove || !message.read);
        })) {
        return !remove;
    }
    std::vector<SmsMessage> entries;
    entries.reserve(s_messages->size());
    for (const auto& message : *s_messages) {
        if (remove && message.number == key) {
            continue;
        }
        entries.push_back(message);
        if (message.number == key) {
            entries.back().read = true;
        }
    }
    auto access = s_access ? nullptr : std::make_unique<SdAccessDeferredTransaction>();
    s_dirty_numbers.insert(key);
    PublishLocked(std::move(entries));
    if (access && *access) {
        s_access = std::move(access);
    }
    StartWorkerLocked();
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=%s result=no_memory", remove ? "delete" : "mark_read");
    return false;
}

void SmsStoreRequestLoad() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_loaded || !s_dirty_numbers.empty()) {
        StartWorkerLocked();
    }
}

bool SmsStoreAppend(const SmsMessage& message) try {
    SmsMessage copy = message;
    copy.number = SmsNormalizeNumber(copy.number);
    if (copy.number.empty() || copy.text.empty()) {
        return false;
    }
    std::unique_lock<std::mutex> lock(s_mutex);
    if (!s_loaded) {
        StartWorkerLocked();
        s_done.wait(lock, [] { return !s_running; });
        if (!s_loaded) {
            return false;
        }
    }
    const bool exists = !copy.receipt.empty() && std::any_of(s_messages->begin(), s_messages->end(),
        [&](const SmsMessage& item) {
            return item.receipt == copy.receipt && item.number == copy.number && item.text == copy.text;
        });
    if (!exists) {
        std::vector<SmsMessage> entries;
        entries.reserve(std::min(s_messages->size() + 1, kSmsMaxMessages));
        entries.push_back(std::move(copy));
        for (const auto& item : *s_messages) {
            if (entries.size() == kSmsMaxMessages) {
                break;
            }
            entries.push_back(item);
        }
        auto access = std::make_unique<SdAccessDeferredTransaction>();
        if (!*access) {
            LogStorageError(kTag, SdAccessStatus());
            return false;
        }
        s_dirty_numbers.insert(entries.front().number);
        if (s_messages->size() == kSmsMaxMessages) {
            s_dirty_numbers.insert(s_messages->back().number);
        }
        PublishLocked(std::move(entries));
        s_access = std::move(access);
    }
    const uint32_t version = s_version;
    if (s_saved_version >= version) {
        return true;
    }
    StartWorkerLocked();
    s_done.wait(lock, [] { return !s_running; });
    return s_saved_version >= version;
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=append result=no_memory");
    return false;
}

bool SmsStoreMarkThreadRead(const std::string& number) {
    return UpdateThread(number, false);
}

bool SmsStoreDeleteThread(const std::string& number) {
    return UpdateThread(number, true);
}

SmsThreadList SmsStoreGetThreads() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_threads;
}

SmsMessageList SmsStoreGetThreadMessages(const std::string& number) try {
    const std::string key = SmsNormalizeNumber(number);
    std::lock_guard<std::mutex> lock(s_mutex);
    std::vector<SmsMessage> filtered;
    for (auto it = s_messages->rbegin(); it != s_messages->rend(); ++it) {
        if (it->number == key) {
            filtered.push_back(*it);
        }
    }
    return std::make_shared<const std::vector<SmsMessage>>(std::move(filtered));
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=thread_snapshot result=no_memory");
    return {};
}

uint32_t SmsStoreVersion() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_version;
}

std::string SmsResolveDisplayName(const std::string& number) {
    const std::string key = SmsNormalizeNumber(number);
    if (key.empty()) {
        return {};
    }
    const auto contacts = PhoneContactsGet();
    if (!contacts) {
        return {};
    }
    for (const auto& contact : *contacts) {
        const std::string contact_key = SmsNormalizeNumber(contact.number);
        if (contact_key == key) {
            return contact.name;
        }
    }
    return {};
}

bool SmsStoreThreadMatches(const std::string& number, const std::string& query) {
    std::lock_guard<std::mutex> lock(s_mutex);
    return std::any_of(s_messages->begin(), s_messages->end(), [&](const SmsMessage& item) {
        return item.number == number && item.text.find(query) != std::string::npos;
    });
}
