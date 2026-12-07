#include <memory>
#include <new>
#include <cJSON.h>
#include <esp_chip_info.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_random.h>
#include "board.h"
#include "boards/common/audio/audio_codec.h"
#include "assets/lang_config.h"
#include "infra/storage/settings.h"
#include "infra/platform/system_info.h"
#include "ui/common/drawing/display.h"

#define TAG "Board"

static void (*s_load_preferences)() = nullptr;

void BoardConfigurePreferences(void (*load)()) {
    s_load_preferences = load;
}

void Board::LoadPreferences() {
    if (s_load_preferences) {
        s_load_preferences();
    }
}

Board::Board() {
    Settings settings("board", true);
    uuid_ = settings.GetString("uuid");
    if (uuid_.empty()) {
        uuid_ = GenerateUuid();
        if (!settings.SetString("uuid", uuid_) || !settings.Commit()) {
            ESP_LOGE(TAG, "operation=save_device_identity result=storage_error; RAM retained");
        }
    }
    ESP_LOGD(TAG, "device identity ready board=%s", BOARD_NAME);
}

std::string Board::GenerateUuid() {
    // UUID v4 需要 16 字节的随机数据
    uint8_t uuid[16];

    // 使用 ESP32 的硬件随机数生成器
    esp_fill_random(uuid, sizeof(uuid));

    // 设置版本 (版本 4) 和变体位
    uuid[6] = (uuid[6] & 0x0F) | 0x40;  // 版本 4
    uuid[8] = (uuid[8] & 0x3F) | 0x80;  // 变体 1

    // 将字节转换为标准的 UUID 字符串格式
    char uuid_str[37];
    snprintf(uuid_str, sizeof(uuid_str), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7], uuid[8], uuid[9], uuid[10],
             uuid[11], uuid[12], uuid[13], uuid[14], uuid[15]);

    return std::string(uuid_str);
}

bool Board::GetTemperature(float& esp32temp) {
    return false;
}

Display* Board::GetDisplay() {
    static NoDisplay display;
    return &display;
}

Camera* Board::GetCamera() {
    return nullptr;
}

bool Board::GetBatteryLevel(int& level, bool& charging, bool& discharging) {
    return false;
}

std::string Board::EncodeDeviceStatusJson(const char* network_type, const char* name_key, const char* name,
                                        const char* signal, bool include_temperature) try {
    const auto failed = []() {
        ESP_LOGE(TAG, "operation=device_status stage=encode result=no_memory");
        return std::string{};
    };
    auto& board = Board::GetInstance();
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_CreateObject(), cJSON_Delete);
    if (!root) {
        return failed();
    }
    auto* speaker = cJSON_AddObjectToObject(root.get(), "audio_speaker");
    auto* codec = board.GetAudioCodec();
    if (!speaker || (codec && !cJSON_AddNumberToObject(speaker, "volume", codec->output_volume()))) {
        return failed();
    }
    auto* screen = cJSON_AddObjectToObject(root.get(), "screen");
    auto* backlight = board.GetBacklight();
    if (!screen || (backlight && !cJSON_AddNumberToObject(screen, "brightness", backlight->brightness()))) {
        return failed();
    }
    int level = 0;
    bool charging = false;
    bool discharging = false;
    if (board.GetBatteryLevel(level, charging, discharging)) {
        auto* battery = cJSON_AddObjectToObject(root.get(), "battery");
        if (!battery || !cJSON_AddNumberToObject(battery, "level", level) ||
            !cJSON_AddBoolToObject(battery, "charging", charging)) {
            return failed();
        }
    }
    auto* network = cJSON_AddObjectToObject(root.get(), "network");
    if (!network || !cJSON_AddStringToObject(network, "type", network_type) ||
        (name_key && !cJSON_AddStringToObject(network, name_key, name)) ||
        (signal && !cJSON_AddStringToObject(network, "signal", signal))) {
        return failed();
    }
    float temperature = 0.0f;
    if (include_temperature && board.GetTemperature(temperature)) {
        auto* chip = cJSON_AddObjectToObject(root.get(), "chip");
        if (!chip || !cJSON_AddNumberToObject(chip, "temperature", temperature)) {
            return failed();
        }
    }
    std::unique_ptr<char, decltype(&cJSON_free)> encoded(cJSON_PrintUnformatted(root.get()), cJSON_free);
    if (!encoded) {
        return failed();
    }
    return std::string(encoded.get());
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=device_status stage=allocate result=no_memory");
    return {};
}

std::string Board::GetSystemInfoJson() {
    /*
        {
            "version": 2,
            "flash_size": 4194304,
            "psram_size": 0,
            "minimum_free_heap_size": 123456,
            "mac_address": "00:00:00:00:00:00",
            "uuid": "00000000-0000-0000-0000-000000000000",
            "chip_model_name": "esp32s3",
            "chip_info": {
                "model": 1,
                "cores": 2,
                "revision": 0,
                "features": 0
            },
            "application": {
                "name": "my-app",
                "version": "1.0.0",
                "compile_time": "2021-01-01T00:00:00Z"
                "idf_version": "4.2-dev"
                "elf_sha256": ""
            },
            "partition_table": [
                "app": {
                    "label": "app",
                    "type": 1,
                    "subtype": 2,
                    "address": 0x10000,
                    "size": 0x100000
                }
            ],
            "ota": {
                "label": "ota_0"
            },
            "board": {
                ...
            }
        }
    */
    std::string json = R"({"version":2,"language":")" + std::string(LangCode) + R"(",)";
    json += R"("flash_size":)" + std::to_string(SystemInfo::GetFlashSize()) + R"(,)";
    json += R"("minimum_free_heap_size":")" + std::to_string(SystemInfo::GetMinimumFreeHeapSize()) + R"(",)";
    json += R"("mac_address":")" + SystemInfo::GetMacAddress() + R"(",)";
    json += R"("uuid":")" + uuid_ + R"(",)";
    json += R"("chip_model_name":")" + SystemInfo::GetChipModelName() + R"(",)";

    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    json += R"("chip_info":{)";
    json += R"("model":)" + std::to_string(chip_info.model) + R"(,)";
    json += R"("cores":)" + std::to_string(chip_info.cores) + R"(,)";
    json += R"("revision":)" + std::to_string(chip_info.revision) + R"(,)";
    json += R"("features":)" + std::to_string(chip_info.features) + R"(},)";

    auto app_desc = esp_app_get_description();
    json += R"("application":{)";
    json += R"("name":")" + std::string(app_desc->project_name) + R"(",)";
    json += R"("version":")" + std::string(app_desc->version) + R"(",)";
    json += R"("compile_time":")" + std::string(app_desc->date) + R"(T)" + std::string(app_desc->time) + R"(Z",)";
    json += R"("idf_version":")" + std::string(app_desc->idf_ver) + R"(",)";
    char sha256_str[65];
    for (int i = 0; i < 32; i++) {
        snprintf(sha256_str + i * 2, sizeof(sha256_str) - i * 2, "%02x", app_desc->app_elf_sha256[i]);
    }
    json += R"("elf_sha256":")" + std::string(sha256_str) + R"(")";
    json += R"(},)";

    json += R"("partition_table": [)";
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    while (it) {
        const esp_partition_t* partition = esp_partition_get(it);
        json += R"({)";
        json += R"("label":")" + std::string(partition->label) + R"(",)";
        json += R"("type":)" + std::to_string(partition->type) + R"(,)";
        json += R"("subtype":)" + std::to_string(partition->subtype) + R"(,)";
        json += R"("address":)" + std::to_string(partition->address) + R"(,)";
        json += R"("size":)" + std::to_string(partition->size) + R"(},)";
        ;
        it = esp_partition_next(it);
    }
    json.pop_back();  // Remove the last comma
    json += R"(],)";

    json += R"("ota":{)";
    auto ota_partition = esp_ota_get_running_partition();
    json += R"("label":")" + std::string(ota_partition->label) + R"(")";
    json += R"(},)";

    // Append display info
    auto display = GetDisplay();
    if (display) {
        json += R"("display":{)";
        // 本产品墨水屏：单色
        json += R"("monochrome":true,)";
        json += R"("width":)" + std::to_string(display->width()) + R"(,)";
        json += R"("height":)" + std::to_string(display->height()) + R"(,)";
        json.pop_back();  // Remove the last comma
    }
    json += R"(},)";

    const std::string board_json = GetBoardJson();
    if (board_json.empty()) {
        return {};
    }
    json += R"("board":)" + board_json;

    // Close the JSON object
    json += R"(})";
    return json;
}
