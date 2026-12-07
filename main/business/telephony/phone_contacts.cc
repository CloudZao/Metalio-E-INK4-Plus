#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include <cJSON.h>
#include <esp_log.h>
#include "phone_call.h"
#include "phone_contacts.h"
#include "phone_storage.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* kTag = "PhoneContacts";
static constexpr size_t kMaxContacts = 500;
static constexpr size_t kMaxFileBytes = 128 * 1024;
static constexpr size_t kMaxNameBytes = 48;

static std::mutex s_mutex;
static PhoneContactList s_list = std::make_shared<const std::vector<PhoneContact>>();
static std::atomic<uint32_t> s_version{0};
static std::atomic<bool> s_save_failed{false};
static bool s_running = false;
static bool s_loaded = false;
static bool s_dirty = false;

static bool LoadFile(std::vector<PhoneContact>& out) {
    PhoneStorageJson root(nullptr, cJSON_Delete);
    if (!PhoneStorageRead(kTag, SD_PATH_PHONE_CONTACTS, kMaxFileBytes, root)) {
        return false;
    }
    if (!root) {
        return true;
    }
    const cJSON* items = cJSON_GetObjectItemCaseSensitive(root.get(), "contacts");
    if (!cJSON_IsArray(items) || cJSON_GetArraySize(items) > kMaxContacts) {
        ESP_LOGE(kTag, "operation=load stage=records result=invalid");
        return false;
    }
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, items) {
        const cJSON* name = cJSON_GetObjectItemCaseSensitive(item, "name");
        const cJSON* number = cJSON_GetObjectItemCaseSensitive(item, "number");
        if (!cJSON_IsString(number) || !PhoneNumberValid(number->valuestring) || !cJSON_IsString(name) ||
            std::strlen(name->valuestring) > kMaxNameBytes) {
            ESP_LOGE(kTag, "operation=load stage=contact result=invalid");
            return false;
        }
        PhoneContact contact;
        contact.number = number->valuestring;
        contact.name = name->valuestring;
        out.push_back(std::move(contact));
    }
    return true;
}

static bool SaveFile(const std::vector<PhoneContact>& list) {
    PhoneStorageJson root(cJSON_CreateObject(), cJSON_Delete);
    cJSON* items = root ? cJSON_AddArrayToObject(root.get(), "contacts") : nullptr;
    if (!items) {
        ESP_LOGE(kTag, "operation=save stage=json result=no_memory");
        return false;
    }
    for (const auto& contact : list) {
        cJSON* item = cJSON_CreateObject();
        if (item) {
            cJSON_AddItemToArray(items, item);
        }
        if (!item || !cJSON_AddStringToObject(item, "name", contact.name.c_str()) ||
            !cJSON_AddStringToObject(item, "number", contact.number.c_str())) {
            ESP_LOGE(kTag, "operation=save stage=json result=no_memory");
            return false;
        }
    }
    return PhoneStorageWrite(kTag, SD_PATH_TELEPHONY, SD_PATH_PHONE_CONTACTS, root.get());
}

// 调用方持有 s_mutex
static void PublishLocked(std::vector<PhoneContact>&& contacts) {
    s_list = std::make_shared<const std::vector<PhoneContact>>(std::move(contacts));
    s_version.fetch_add(1, std::memory_order_release);
}

static void ContactsWorker() {
    try {
        while (true) {
            bool need_load = false;
            bool need_save = false;
            PhoneContactList to_save;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                need_load = !s_loaded;
                if (!need_load && s_dirty) {
                    to_save = s_list;
                    s_dirty = false;
                    need_save = true;
                }
                if (!need_load && !need_save) {
                    s_running = false;
                    break;
                }
            }
            if (need_load) {
                std::vector<PhoneContact> loaded;
                const bool ok = LoadFile(loaded);
                std::lock_guard<std::mutex> lock(s_mutex);
                if (ok) {
                    PublishLocked(std::move(loaded));
                    s_loaded = true;
                } else {
                    s_running = false;  // 加载失败后停止，不覆盖原文件
                    s_version.fetch_add(1, std::memory_order_release);
                    return;
                }
            } else if (need_save && !SaveFile(*to_save)) {
                std::lock_guard<std::mutex> lock(s_mutex);
                s_save_failed.store(true);
                s_dirty = true;
                s_running = false;
                s_version.fetch_add(1, std::memory_order_release);
                return;
            }
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGE(kTag, "operation=worker result=no_memory");
        std::lock_guard<std::mutex> lock(s_mutex);
        s_save_failed.store(true);
        s_dirty = s_loaded;
        s_running = false;
    }
}

// 调用方持有 s_mutex
static void StartWorkerLocked() {
    if (s_running) {
        return;
    }
    s_running = true;
    if (!TaskExecutor::Schedule(ContactsWorker, TaskDomain::Storage)) {
        s_running = false;
        s_save_failed.store(true);
        ESP_LOGW(kTag, "operation=worker stage=submit result=unavailable");
    }
}

// 调用方持有 s_mutex，先发布内存快照，再安排后台写入。
static void SaveContactsLocked(std::vector<PhoneContact>&& contacts) {
    PublishLocked(std::move(contacts));
    s_dirty = true;
    StartWorkerLocked();
}

void PhoneContactsRequestLoad() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_loaded || s_dirty) {
        StartWorkerLocked();
    }
}

PhoneContactAddResult PhoneContactsSave(const std::string& name, const std::string& number,
                                         const std::string* old_number) try {
    if (name.empty() || name.size() > kMaxNameBytes) {
        return PhoneContactAddResult::InvalidName;
    }
    if (!PhoneNumberValid(number.c_str())) {
        return PhoneContactAddResult::InvalidNumber;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_loaded) {
        return PhoneContactAddResult::NotLoaded;
    }

    const auto end = s_list->end();
    auto original = end;
    if (old_number != nullptr) {
        original = std::find_if(s_list->begin(), end,
                                [old_number](const PhoneContact& contact) { return contact.number == *old_number; });
        if (original == end) {
            return PhoneContactAddResult::NotFound;
        }
    } else if (s_list->size() >= kMaxContacts) {
        return PhoneContactAddResult::Full;
    }

    if ((old_number == nullptr || number != *old_number) &&
        std::any_of(s_list->begin(), end, [&](const PhoneContact& contact) { return contact.number == number; })) {
        return PhoneContactAddResult::Exists;
    }
    if (original != end && original->name == name && original->number == number) {
        return PhoneContactAddResult::Ok;
    }

    std::vector<PhoneContact> contacts = *s_list;
    if (original == end) {
        contacts.push_back({name, number});
    } else {
        contacts[original - s_list->begin()] = {name, number};
    }
    SaveContactsLocked(std::move(contacts));
    return PhoneContactAddResult::Ok;
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=%s result=no_memory", old_number == nullptr ? "add" : "update");
    return PhoneContactAddResult::Failed;
}

PhoneContactAddResult PhoneContactsRemove(const std::string& number) try {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_loaded) {
        return PhoneContactAddResult::NotLoaded;
    }
    const auto found = std::find_if(s_list->begin(), s_list->end(),
                                    [&](const PhoneContact& contact) { return contact.number == number; });
    if (found == s_list->end()) {
        return PhoneContactAddResult::NotFound;
    }
    std::vector<PhoneContact> contacts = *s_list;
    contacts.erase(contacts.begin() + (found - s_list->begin()));
    SaveContactsLocked(std::move(contacts));
    return PhoneContactAddResult::Ok;
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=remove result=no_memory");
    return PhoneContactAddResult::Failed;
}

bool PhoneContactsTakeSaveFailure() {
    return s_save_failed.exchange(false);
}

PhoneContactList PhoneContactsGet() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_list;
}

uint32_t PhoneContactsVersion() {
    return s_version.load(std::memory_order_acquire);
}
