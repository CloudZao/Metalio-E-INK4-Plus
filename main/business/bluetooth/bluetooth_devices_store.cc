#include <algorithm>
#include <cstring>
#include <strings.h>
#include <cJSON.h>
#include <esp_log.h>
#include "bluetooth_devices_store.h"
#include "infra/storage/json_file.h"

static constexpr const char* TAG = "BtDevicesStore";
static constexpr size_t kMaxDevices = 16;
static constexpr size_t kMaxFileBytes = 8 * 1024;

static bool LoadDevices(std::vector<BtDevice>& out) {
    out.clear();
    JsonFileRoot root(nullptr, cJSON_Delete);
    if (!ReadJsonFile(TAG, SD_PATH_BT_AUDIO_DEVICES, kMaxFileBytes, root)) {
        return false;
    }
    if (!root) {
        return true;
    }
    const auto* version = cJSON_GetObjectItemCaseSensitive(root.get(), "version");
    if (!cJSON_IsNumber(version) || version->valuedouble != 1) {
        ESP_LOGE(TAG, "operation=load stage=version result=unsupported");
        return false;
    }
    const cJSON* items = cJSON_GetObjectItemCaseSensitive(root.get(), "devices");
    if (!cJSON_IsArray(items) || cJSON_GetArraySize(items) > static_cast<int>(kMaxDevices)) {
        ESP_LOGE(TAG, "operation=load stage=records result=invalid");
        return false;
    }
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, items) {
        const cJSON* address = cJSON_GetObjectItemCaseSensitive(item, "address");
        const cJSON* name = cJSON_GetObjectItemCaseSensitive(item, "name");
        if (!cJSON_IsString(address) || std::strlen(address->valuestring) != kAddrHexLen ||
            std::strspn(address->valuestring, "0123456789ABCDEFabcdef") != kAddrHexLen) {
            ESP_LOGE(TAG, "operation=load stage=device result=invalid_address");
            return false;
        }
        if (name != nullptr && (!cJSON_IsString(name) || std::strlen(name->valuestring) >= sizeof(BtDevice::name))) {
            ESP_LOGE(TAG, "operation=load stage=device result=invalid_name");
            return false;
        }
        if (std::any_of(out.begin(), out.end(), [&](const auto& entry) {
                return strcasecmp(entry.address, address->valuestring) == 0;
            })) {
            continue;
        }
        auto& device = out.emplace_back();
        std::memcpy(device.address, address->valuestring, sizeof(device.address));
        if (name) {
            std::snprintf(device.name, sizeof(device.name), "%s", name->valuestring);
        }
    }
    return true;
}

static bool SaveDevices(const std::vector<BtDevice>& list) {
    JsonFileRoot root(cJSON_CreateObject(), cJSON_Delete);
    if (!root || !cJSON_AddNumberToObject(root.get(), "version", 1)) {
        ESP_LOGE(TAG, "operation=save stage=json result=no_memory");
        return false;
    }
    cJSON* items = cJSON_AddArrayToObject(root.get(), "devices");
    if (!items) {
        ESP_LOGE(TAG, "operation=save stage=json result=no_memory");
        return false;
    }
    for (const auto& device : list) {
        cJSON* item = cJSON_CreateObject();
        if (!item) {
            ESP_LOGE(TAG, "operation=save stage=json result=no_memory");
            return false;
        }
        if (!cJSON_AddItemToArray(items, item)) {
            cJSON_Delete(item);
            ESP_LOGE(TAG, "operation=save stage=append result=failed");
            return false;
        }
        if (!cJSON_AddStringToObject(item, "address", device.address) ||
            !cJSON_AddStringToObject(item, "name", device.name)) {
            ESP_LOGE(TAG, "operation=save stage=json result=no_memory");
            return false;
        }
    }
    return WriteJsonFile(TAG, SD_PATH_SETTINGS, SD_PATH_BT_AUDIO_DEVICES, root.get());
}

bool BluetoothUpdateDevices(BtDeviceAction action, const BtDevice& device, unsigned generation,
                            std::vector<BtDevice>& devices) {
    SdAccessTransaction access;
    if (!access || generation != SdAccessMountGeneration()) {
        ESP_LOGW(TAG, "operation=devices result=media_unavailable");
        return false;
    }
    if (!LoadDevices(devices)) {
        return false;
    }
    if (action == BtDeviceAction::Load) {
        return true;
    }
    const auto found = std::find_if(devices.begin(), devices.end(), [&](const auto& entry) {
        return strcasecmp(entry.address, device.address) == 0;
    });
    if (action == BtDeviceAction::Remove) {
        if (found == devices.end()) {
            return true;
        }
        devices.erase(found);
    } else if (found != devices.end()) {
        const bool name_changed = device.name[0] && std::strcmp(found->name, device.name) != 0;
        if (!name_changed && found == devices.begin()) {
            return true;
        }
        if (name_changed) {
            *found = device;
        }
        std::rotate(devices.begin(), found, found + 1);
    } else {
        if (devices.size() == kMaxDevices) {
            devices.pop_back();
        }
        devices.insert(devices.begin(), device);
    }
    return SaveDevices(devices);
}
