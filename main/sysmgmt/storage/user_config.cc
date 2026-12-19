#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <string_view>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <nvs.h>
#include <ssid_manager.h>
#include "config.h"
#include "assets/lang_config.h"
#include "boards/common/bus/flash_access.h"
#include "boards/common/bluetooth/ble_page_turner.h"
#include "boards/common/storage/sd_access.h"
#include "boards/common/storage/sd_log_writer.h"
#include "boards/common/storage/usb_virtual_disk.h"
#include "business/audiobook/audiobook_prefs.h"
#include "business/audiobook/audiobook_voices.h"
#include "business/reader/book_reader_prefs.h"
#include "business/reader/book_home_snapshot.h"
#include "business/device_profile.h"
#include "business/transfer/sd_files.h"
#include "infra/diagnostics/firmware_memory.h"
#include "infra/platform/system_info.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_paths.h"
#include "infra/storage/settings.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/system_control.h"
#include "sysmgmt/tasks/task_executor.h"
#include "user_config.h"

static constexpr const char* TAG = "UserConfig";
static_assert(HomeStyleSupported(BOARD_HOME_STYLE_DEFAULT));
static constexpr int kFullRefreshOptions[] = BOARD_DISPLAY_FULL_REFRESH_OPTIONS;
static constexpr size_t kInternalWorkingBytes = 4 * 1024; // 文件与 NVS 操作的内部 RAM 工作余量
static constexpr uint8_t kResetFilesPending = 3; // 系统配置与阅读摘要的待恢复位
static constexpr uint8_t kResetNvsPending = 4; // 本机默认值尚未完整提交
static constexpr uint8_t kResetPrivatePending = 8; // 清除独立的本机数据，旧版待同步请求不含此位
static constexpr uint8_t kResetWifiPending = 16; // 无卡恢复时，空网络列表仍需写回 SD 卡
enum class ConfigKind {
    Integer, // NVS i32；pager 开关沿用 u8
    Boolean, // JSON 布尔值，对应 NVS u8
    String, // UTF-8 字符串
    Bytes, // NVS blob 的原始字节数组
};
enum class ConfigScope {
    Shared, // 系统共享配置
    Board, // 当前板卡共用参数
    Device, // 当前 MAC 对应的硬件参数
    Reading, // 阅读摘要文件的共享数据
};
enum class ConfigRead {
    Ok, // 已读入 JSON，字段仍须单独校验
    Missing, // 确认文件不存在
    Corrupt, // 确认整体语法损坏
    Unavailable, // 读取或内存失败，不允许重置
};
struct ConfigField {
    const char* ns; // NVS 命名空间
    const char* key; // NVS 与 JSON 共用的键名
    ConfigKind kind; // JSON 类型及 NVS 编码方式
    ConfigScope scope; // 共享、板卡、设备或阅读摘要归属
    int initial; // 数值及布尔默认值
    int minimum; // 整数下限
    int maximum; // 整数上限或字符串、字节数组容量；字符串为 0 时沿用 NVS 能力
    const char* text = ""; // 字符串默认值
};

#define CFG_INT(ns, key, value, low, high) {ns, key, ConfigKind::Integer, ConfigScope::Shared, value, low, high}
#define CFG_BOOL(ns, key, value) {ns, key, ConfigKind::Boolean, ConfigScope::Shared, value, 0, 1}
#define CFG_TEXT(ns, key, value, limit) {ns, key, ConfigKind::String, ConfigScope::Shared, 0, 0, limit, value}
#define CFG_SCREEN(key, value, low, high) {"screen", key, ConfigKind::Integer, ConfigScope::Device, value, low, high}
#define CFG_READING(key, kind, value, text, limit) {"reader", key, ConfigKind::kind, ConfigScope::Reading, value, 0, limit, text}
static const ConfigField kFields[] = {
    {kBoardUiNvsNamespace, "language", ConfigKind::String, ConfigScope::Board, 0, 0, 5, LANG_DEFAULT_CODE},
    {kBoardUiNvsNamespace, "setup_done", ConfigKind::Integer, ConfigScope::Board, -1, -1, 0},
    CFG_BOOL("display", "dark", BOARD_THEME_DARK_DEFAULT),
    CFG_INT("display", "card_style", BOARD_HOME_STYLE_DEFAULT, kHomeStyleWhite, kHomeStyleCount - 1),
    CFG_TEXT("display", "system_font", "", SD_FILE_NAME_MAX_BYTES),
    CFG_BOOL("display", "haptic", true),
    CFG_INT("display", "haptic_lvl", 0, 0, 2),
    CFG_BOOL("sms", "vib", true),
    CFG_BOOL("display", "sd_log", true),
    CFG_INT("frontlight", "brightness", 40, 0, 100),
    CFG_INT("frontlight", "warmth", 50, 0, 100),
    CFG_INT("frontlight", "cct", 3, 0, 3),
    CFG_INT("audio", "output_volume", 70, 0, 100),
    CFG_TEXT("reader", "font", BOARD_READER_FONT_FILE, SD_FILE_NAME_MAX_BYTES),
    CFG_INT("reader", "font_size", 0, 0, BOARD_READER_FONT_MAX),
    CFG_INT("reader", "spacing", 1, 0, kBookReaderSpacingPresetCount - 1),
    CFG_INT("reader", "para_gap", 1, 0, kBookReaderParaGapPresetCount - 1),
    CFG_INT("reader", "margin", 1, 0, kBookReaderMarginPresetCount - 1),
    CFG_INT("reader", "para_px", -1, -1, BOARD_READER_PARA_GAP_MAX),
    CFG_INT("reader", "letter_px", 0, -2, 12),
    CFG_INT("reader", "line_px", -1, -1, BOARD_READER_LINE_GAP_MAX),
    CFG_INT("reader", "margin_px", -1, -1, BOARD_READER_MARGIN_MAX),
    CFG_INT("reader", "margin_top", -1, -1, BOARD_READER_MARGIN_MAX),
    CFG_INT("reader", "margin_bottom", -1, -1, BOARD_READER_MARGIN_MAX),
    CFG_INT("reader", "margin_left", -1, -1, BOARD_READER_MARGIN_MAX),
    CFG_INT("reader", "margin_right", -1, -1, BOARD_READER_MARGIN_MAX),
    CFG_INT("reader", "indent_ch", 2, 0, 3),
    CFG_INT("reader", "aa", BOARD_READER_AA_DEFAULT, 0, 1),
    CFG_INT("reader", "aa_strength", BOARD_READER_AA_STRENGTH_DEFAULT, 0, 2),
    CFG_INT("reader", "underline", 0, 0, 2),
    CFG_INT("reader", "ul_offset", 0, -12, 12),
    CFG_INT("reader", "writing_mode", 0, 0, 1),
    CFG_INT("reader", "text_dir", 0, 0, 1),
    CFG_INT("reader", "text_align", 1, 0, 1),
    CFG_INT("reader", "orient", 0, -1, 3),
    CFG_INT("reader", "inline_images", 1, 0, 1),
    CFG_INT("reader", "background", 0, 0, 3),
    CFG_INT("reader", "foot_msk", kBookReaderFooterDefault, 0, 63),
    CFG_INT("reader", "foot_layout", 0, 0, 2),
    CFG_INT("reader", "foot_positions", -1, -1, 0x3fffffff),
    CFG_INT("reader", "hide_prog", 0, 0, 1),
    CFG_INT("reader", "page_turn", BOARD_READER_PAGE_TURN_DEFAULT, 0, 2),
    CFG_INT("reader", "auto_turn_s", BOARD_READER_AUTO_TURN_SECONDS, BOARD_READER_AUTO_TURN_MIN_SECONDS, BOARD_READER_AUTO_TURN_MAX_SECONDS),
    CFG_INT("reader", "auto_turn", 0, 0, 1),
    CFG_INT("reader", "shake_turn", 0, 0, 1),
    CFG_INT("reader", "shake_level5", 3, 1, 5),
    CFG_TEXT("reader", "tap_zones", "123123123", 9),
    CFG_INT("reader", "shelf_view", 0, 0, 1),
    CFG_INT("reader", "shelf_pct", 0, 0, 1),
    CFG_BOOL("audiobook", "enabled", false),
    CFG_INT("audiobook", "spd", kAudiobookSpeedDefault, kAudiobookSpeedMin, kAudiobookSpeedMax),
    CFG_TEXT("audiobook", "per", kAudiobookDefaultPer, 64),
    CFG_TEXT("audiobook", "name", kAudiobookDefaultVoiceName, 128),
    CFG_INT("audiobook", "timer", 0, 0, kAudiobookTimerMaxMinutes),
    CFG_BOOL("audiobook", "timer_custom", false),
    CFG_INT("audiobook", "custom_timer", 30, 1, kAudiobookTimerMaxMinutes),
    CFG_INT("power", "cpu_mode", BOARD_CPU_MODE_DEFAULT, 0, 2),
    CFG_INT("power", "net_grace_s", BOARD_NET_GRACE_SECONDS, 0, INT32_MAX),
    CFG_INT("power", "standby_off_s", BOARD_STANDBY_OFF_SECONDS, 1, INT32_MAX),
    CFG_INT("wifi", "user_enabled", 1, 0, 1),
    CFG_INT("network", "type", 1, 0, 1),
    CFG_INT("network", "cell_enabled", 1, 0, 1),
    CFG_INT("network", "sim_slot", 0, 0, 1),
    CFG_INT("network", "hardware", -1, -1, 1),
    CFG_INT("pager", "enabled", 0, 0, 1),
    {"pager", "devices", ConfigKind::Bytes, ConfigScope::Shared, 0, 0, 1 + kBlePageTurnerMaxDevices * 10},
    CFG_TEXT("wallpaper", "shutdown", "", SD_FILE_NAME_MAX_BYTES),
    CFG_TEXT("wallpaper", "standby", "", SD_FILE_NAME_MAX_BYTES),
    CFG_TEXT("wallpaper", "reading", "", SD_FILE_NAME_MAX_BYTES),
    CFG_BOOL("wallpaper", "off_overlay", false),
    CFG_BOOL("wallpaper", "stb_overlay", false),
    CFG_INT("clock", "offset", 28800, -50400, 1000000),
    CFG_TEXT("clock", "timezone", "", 96),
    CFG_BOOL("clock", "auto_time", true),
    {kChatCloudNvsNamespace, "provider", ConfigKind::Integer, ConfigScope::Board, BOARD_CHAT_PROVIDER_DEFAULT, 0, 2},
    {kChatCloudNvsNamespace, "yx_tts", ConfigKind::Boolean, ConfigScope::Board, true, 0, 1},
    CFG_TEXT("ota", "skip_ver", "", 0),
    CFG_TEXT("app_store", "server", "", 0),
#ifdef BOARD_CX2271_SENSE_MILLIOHM
    {"battery", "gauge", ConfigKind::Integer, ConfigScope::Device, -1, -1, 1},
#endif
    CFG_SCREEN("full_refresh_n", BOARD_DISPLAY_PARTIALS_PER_FULL, 1, INT32_MAX - 2),
#if CONFIG_IDF_TARGET_ESP32S31
    CFG_SCREEN("refresh_profile", BOARD_REFRESH_PROFILE_DEFAULT, 0, 2),
    CFG_SCREEN("page_effect", 0, 0, 3),
    CFG_SCREEN("black_depth", 0, 0, 2),
    {"charger", "current_ma", ConfigKind::Integer, ConfigScope::Board, BOARD_CHARGE_CURRENT_DEFAULT_MA, 0, INT32_MAX},
#else
    {"charge", "ichg_ma", ConfigKind::Integer, ConfigScope::Board, BOARD_CHARGE_CURRENT_DEFAULT_MA, 0, INT32_MAX},
#endif
    CFG_SCREEN("offset_top", 0, -20, 20),
    CFG_SCREEN("offset_bottom", 0, -20, 20),
    CFG_SCREEN("offset_left", 0, -20, 20),
    CFG_SCREEN("offset_right", 0, -20, 20),
    CFG_SCREEN("off_def_top", 0, -20, 20),
    CFG_SCREEN("off_def_bottom", 0, -20, 20),
    CFG_SCREEN("off_def_left", 0, -20, 20),
    CFG_SCREEN("off_def_right", 0, -20, 20),
    CFG_READING("rec0", String, 0, "", kBookHomeSnapshotRecentPathMaxBytes),
    CFG_READING("rec1", String, 0, "", kBookHomeSnapshotRecentPathMaxBytes),
    CFG_READING("rec2", String, 0, "", kBookHomeSnapshotRecentPathMaxBytes),
    CFG_READING("rec3", String, 0, "", kBookHomeSnapshotRecentPathMaxBytes),
    CFG_READING("hs_sec", String, 0, "0", 0),
    CFG_READING("hs_fin", Integer, 0, "", INT32_MAX),
    CFG_READING("hs_ok", Integer, 0, "", 1),
    CFG_READING("hs_days", String, 0, "1;0:0;", 0),
    {"reader_boot", "book", ConfigKind::String, ConfigScope::Reading, 0, 0, SD_FILE_PATH_CAPACITY - 1}
};
#undef CFG_INT
#undef CFG_BOOL
#undef CFG_TEXT
#undef CFG_SCREEN
#undef CFG_READING
static constexpr size_t kFieldCount = sizeof(kFields) / sizeof(kFields[0]);
using ConfigJson = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
struct ConfigNvsBatch {
    FlashCacheGuard flash; // 批量 NVS 操作共用门闩，析构时最后归还
    nvs_handle_t handle = 0;
    const char* ns = nullptr;
    esp_err_t error = ESP_OK;
    bool writable, dirty = false;

    explicit ConfigNvsBatch(bool write = false) : writable(write) {}

    ~ConfigNvsBatch() {
        if (handle) {
            nvs_close(handle);
        }
    }

    bool Commit() {
        if (error != ESP_OK && error != ESP_ERR_NVS_NOT_FOUND) {
            return false;
        }
        if (dirty) {
            error = nvs_commit(handle);
            if (error != ESP_OK) {
                return false;
            }
            dirty = false;
        }
        return true;
    }

    esp_err_t Open(const char* name) {
        if (ns && !std::strcmp(ns, name)) {
            return error;
        }
        if (!Commit()) {
            return error;
        }
        if (handle) {
            nvs_close(handle);
            handle = 0;
        }
        ns = name;
        error = nvs_open(name, writable ? NVS_READWRITE : NVS_READONLY, &handle);
        return error;
    }
};

struct ConfigChange {
    nvs_handle_t writer = 0; // 尚未提交的最近写入句柄
    uint32_t revision = 0, saved = 0; // 成功提交代次与已同步代次
};
struct ConfigFile {
    unsigned generation = UINT32_MAX; // 已导入的挂载代次
    bool failed = false; // 只记录首次异常及恢复
};
using ConfigSnapshot = std::array<uint32_t, kFieldCount>;
static std::mutex s_changes_mutex;
static std::vector<ConfigChange> s_changes;
static std::array<ConfigFile, 2> s_files;
static std::string s_mac;
static std::atomic<bool> s_initialized{false}, s_queued{false}, s_restart_pending{false};
static uint8_t s_reset_pending = 0;
static bool s_memory_deferred = false, s_invalid_structure = false;
static bool s_failure_warning = false, s_failure_logged = false;
static const char* s_failure_stage = "none";
static esp_err_t s_nvs_error = ESP_OK;
static unsigned s_invalid_nvs = 0;

static bool ConfigMemoryAvailable(size_t psram_bytes = 0, size_t internal_bytes = 0) {
    const size_t free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t reserved = kInternalWorkingBytes;
    return free >= reserved && internal_bytes <= free - reserved && FirmwarePsramCanAllocate(psram_bytes);
}

static bool ConfigStackAvailable(size_t depth) {
    // cJSON 的解析、打印和释放均使用递归，按任务栈低水位保守预留逐层工作空间。
    constexpr size_t frame_bytes = 256;
    constexpr size_t reserve_bytes = 1024;
    const size_t free = uxTaskGetStackHighWaterMark(nullptr);
    return free > reserve_bytes && depth <= (free - reserve_bytes) / frame_bytes;
}

static bool IsReading(const ConfigField& field) {
    return field.scope == ConfigScope::Reading;
}

static const char* ConfigPath(bool reading) {
    return reading ? SD_PATH_READER_DATA : SD_PATH_SYS_CONFIG;
}

static bool HasKey(const ConfigField& field, const char* key) {
    return std::strcmp(field.key, key) == 0;
}

static cJSON* DefaultValue(const ConfigField& field) {
    cJSON* value = nullptr;
    if (field.kind == ConfigKind::String) {
        value = cJSON_CreateString(field.text);
    } else if (field.kind == ConfigKind::Boolean) {
        value = cJSON_CreateBool(field.initial);
    } else if (field.kind == ConfigKind::Bytes) {
        const int version = 5;
        value = cJSON_CreateIntArray(&version, 1);
    } else {
        value = cJSON_CreateNumber(field.initial);
    }
    if (!value) {
        errno = ENOMEM;
    }
    return value;
}

static bool ReadUnsigned(const char*& cursor, uint32_t& value, char separator) {
    value = 0;
    const char* begin = cursor;
    while (*cursor >= '0' && *cursor <= '9') {
        const unsigned digit = *cursor++ - '0';
        if (value > (UINT32_MAX - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    if (cursor == begin || *cursor != separator) {
        return false;
    }
    ++cursor;
    return true;
}

static bool ValidValue(const ConfigField& field, const cJSON* value) {
    if (field.kind == ConfigKind::Boolean) {
        return cJSON_IsBool(value);
    }
    if (field.kind == ConfigKind::Bytes) {
        if (!cJSON_IsArray(value) || cJSON_GetArraySize(value) > field.maximum) {
            return false;
        }
        std::vector<uint8_t> bytes;
        for (const cJSON* item = value->child; item; item = item->next) {
            if (!cJSON_IsNumber(item) || item->valuedouble != item->valueint || item->valueint < 0 || item->valueint > 255) {
                return false;
            }
            bytes.push_back(item->valueint);
        }
        return BlePageTurnerProfilesValid(bytes.data(), bytes.size());
    }
    if (field.kind == ConfigKind::String) {
        if (!cJSON_IsString(value) || (field.maximum > 0 && std::strlen(value->valuestring) > static_cast<size_t>(field.maximum))) {
            return false;
        }
        const char* text = value->valuestring;
        if (HasKey(field, "language")) {
            return !std::strcmp(text, "zh-CN") || !std::strcmp(text, "en-US");
        }
        if (HasKey(field, "tap_zones")) {
            return std::strlen(text) == 9 && std::strspn(text, "0123456789") == 9 && std::strchr(text, '2');
        }
        if (HasKey(field, "hs_sec")) {
            char* end = nullptr;
            errno = 0;
            const auto seconds = std::strtoull(text, &end, 10);
            return end != text && *end == '\0' && errno != ERANGE && seconds <= UINT32_MAX;
        }
        if (HasKey(field, "hs_days")) {
            if (std::strncmp(text, "1;", 2)) {
                return false;
            }
            const char* cursor = text + 2;
            unsigned count = 0;
            while (*cursor) {
                uint32_t day, seconds;
                if (!ReadUnsigned(cursor, day, ':') || !ReadUnsigned(cursor, seconds, ';') ||
                    ++count > kBookHomeSnapshotDayCount + 1 || (day && (day < 20250101 || day > 20991231))) {
                    return false;
                }
                if (day) {
                    const unsigned year = day / 10000;
                    const unsigned month = day / 100 % 100;
                    const unsigned date = day % 100;
                    const unsigned days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
                    if (month < 1 || month > 12 || date < 1 ||
                        date > days[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) {
                        return false;
                    }
                }
            }
            return true;
        }
        if (!std::strcmp(field.ns, "reader_boot")) {
            const size_t prefix = std::strlen(SD_PATH_BOOKS "/");
            return !*text || (!std::strncmp(text, SD_PATH_BOOKS "/", prefix) && SdIsValidRelativePath(text + prefix, field.maximum - prefix));
        }
        if (!std::strcmp(field.ns, "reader") && !std::strncmp(field.key, "rec", 3)) {
            return !*text || SdIsValidRelativePath(text, field.maximum);
        }
        if (HasKey(field, "font") || HasKey(field, "system_font")) {
            if (!*text) {
                return HasKey(field, "system_font");
            }
            const char* extension = std::strrchr(text, '.');
            return SdIsValidFileName(text) && extension &&
                   (!strcasecmp(extension, ".ttf") || !strcasecmp(extension, ".otf") ||
                    (HasKey(field, "font") && !strcasecmp(extension, ".ef")));
        }
        if (!std::strcmp(field.ns, "wallpaper")) {
            return !*text || SdIsValidFileName(text);
        }
        return true;
    }
    if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) ||
        value->valuedouble != std::trunc(value->valuedouble) ||
        value->valuedouble < field.minimum || value->valuedouble > field.maximum) {
        return false;
    }
    const int number = value->valueint;
    if (HasKey(field, "provider") && !std::strcmp(field.ns, kChatCloudNvsNamespace)) {
        return number == 0 || number == 2;
    }
    if (HasKey(field, "offset") && !std::strcmp(field.ns, "clock")) {
        return number == 1000000 || number <= 50400;
    }
    if (HasKey(field, "foot_positions")) {
        return number == -1 || BookReaderPrefsValidFooterPositions(number);
    }
    if (HasKey(field, "page_turn")) {
        return number == 0 || (BOARD_SUPPORTS_PAGE_WIPE && number == 2);
    }
    if (HasKey(field, "full_refresh_n")) {
        return std::find(std::begin(kFullRefreshOptions), std::end(kFullRefreshOptions), number) !=
               std::end(kFullRefreshOptions);
    }
    if (HasKey(field, "page_effect")) {
        return number == 0 || number == 3;
    }
    if (HasKey(field, "font_size")) {
        return number == 0 || number >= BOARD_READER_FONT_MIN;
    }
    if (HasKey(field, "net_grace_s")) {
        return std::find(std::begin(kPowerPolicyNetGraceOptionsSec), std::end(kPowerPolicyNetGraceOptionsSec), number) != std::end(kPowerPolicyNetGraceOptionsSec);
    }
    if (HasKey(field, "standby_off_s")) {
        return std::find(std::begin(kPowerPolicyStandbyOffOptionsSec), std::end(kPowerPolicyStandbyOffOptionsSec), number) != std::end(kPowerPolicyStandbyOffOptionsSec);
    }
    if (HasKey(field, "current_ma") || HasKey(field, "ichg_ma")) {
        constexpr int options[] = BOARD_CHARGE_CURRENT_OPTIONS_MA;
        return std::find(std::begin(options), std::end(options), number) != std::end(options);
    }
    return true;
}

static cJSON* ConfigItem(const cJSON* parent, const char* name) {
    if (parent && !cJSON_IsObject(parent)) {
        s_invalid_structure = true;
        return nullptr;
    }
    return cJSON_GetObjectItemCaseSensitive(parent, name);
}

static cJSON* ConfigChild(cJSON* parent, const char* name, bool create, bool array = false) {
    cJSON* child = ConfigItem(parent, name);
    const bool valid = array ? cJSON_IsArray(child) : cJSON_IsObject(child);
    if (child && !valid && !(create && s_reset_pending)) {
        s_invalid_structure = true;
        return nullptr;
    }
    if (create && !valid && cJSON_IsObject(parent) && !s_invalid_structure) {
        ConfigJson replacement(array ? cJSON_CreateArray() : cJSON_CreateObject(), cJSON_Delete);
        if (!replacement) {
            return nullptr;
        }
        const bool added = child ? cJSON_ReplaceItemInObjectCaseSensitive(parent, name, replacement.get())
                                 : cJSON_AddItemToObject(parent, name, replacement.get());
        if (!added) {
            return nullptr;
        }
        child = replacement.release();
    }
    return child;
}

static cJSON* FieldOwner(cJSON* root, ConfigScope scope, bool create) {
    s_invalid_structure = false;
    if (scope == ConfigScope::Shared || scope == ConfigScope::Reading) {
        return ConfigChild(root, "shared", create);
    }
    cJSON* board = ConfigChild(ConfigChild(root, "boards", create), BOARD_TYPE, create);
    if (scope == ConfigScope::Board || !board) {
        return board;
    }
    cJSON* devices = ConfigChild(board, "devices", create, true);
    for (cJSON* device = devices ? devices->child : nullptr; device; device = device->next) {
        const cJSON* identity = ConfigItem(device, "board");
        const cJSON* mac = ConfigItem(identity, "mac_address");
        if (cJSON_IsString(mac) && !strcasecmp(mac->valuestring, s_mac.c_str())) {
            return device;
        }
    }
    if (!devices || !create || s_mac.empty() || s_invalid_structure) {
        return nullptr;
    }
    ConfigJson device(cJSON_CreateObject(), cJSON_Delete);
    cJSON* identity = cJSON_AddObjectToObject(device.get(), "board");
    if (!identity || !cJSON_AddStringToObject(identity, "mac_address", s_mac.c_str()) ||
        !cJSON_AddItemToArray(devices, device.get())) {
        return nullptr;
    }
    return device.release();
}

// 板型标识已区分国内版和国际版，JSON 分组名无需再带版本后缀。
static const char* ProductGroup(std::string_view ns) {
    if (ns == kBoardUiNvsNamespace) {
        return "ui";
    }
    return ns == kChatCloudNvsNamespace ? "chat_cloud" : nullptr;
}

static cJSON* FieldGroup(cJSON* root, const ConfigField& field, bool create) {
    const char* group = field.scope == ConfigScope::Board ? ProductGroup(field.ns) : nullptr;
    return ConfigChild(FieldOwner(root, field.scope, create), group ? group : field.ns, create);
}

static bool PutField(cJSON* root, const ConfigField& field, cJSON* value) {
    ConfigJson owned(value, cJSON_Delete);
    cJSON* group = FieldGroup(root, field, true);
    s_failure_warning |= s_invalid_structure;
    if (s_invalid_structure) {
        s_failure_stage = "json_structure";
    }
    if (!group || s_invalid_structure) {
        if (!s_invalid_structure) {
            errno = ENOMEM;
        }
        return false;
    }
    const bool exists = ConfigItem(group, field.key) != nullptr;
    const bool saved = exists ? cJSON_ReplaceItemInObjectCaseSensitive(group, field.key, owned.get())
                              : cJSON_AddItemToObject(group, field.key, owned.get());
    if (saved) {
        owned.release();
    }
    return saved;
}

static cJSON* NvsValue(const ConfigField& field, ConfigNvsBatch& batch) {
    esp_err_t error = batch.Open(field.ns);
    const nvs_handle_t handle = batch.handle;
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        return DefaultValue(field);
    }
    if (error != ESP_OK) {
        batch.error = s_nvs_error = error;
        return nullptr;
    }
    cJSON* value = nullptr;
    if (field.kind == ConfigKind::String || field.kind == ConfigKind::Bytes) {
        size_t length = 0;
        error = field.kind == ConfigKind::String ? nvs_get_str(handle, field.key, nullptr, &length)
                                                : nvs_get_blob(handle, field.key, nullptr, &length);
        if (error == ESP_OK && (field.maximum <= 0 || length <= static_cast<size_t>(field.maximum) + 1)) {
            std::vector<uint8_t> bytes(length);
            error = field.kind == ConfigKind::String ? nvs_get_str(handle, field.key, reinterpret_cast<char*>(bytes.data()), &length)
                                                    : nvs_get_blob(handle, field.key, bytes.data(), &length);
            if (error == ESP_OK) {
                if (field.kind == ConfigKind::String) {
                    value = cJSON_CreateString(reinterpret_cast<const char*>(bytes.data()));
                } else {
                    value = cJSON_CreateArray();
                    for (size_t i = 0; value && i < bytes.size(); ++i) {
                        cJSON* item = cJSON_CreateNumber(bytes[i]);
                        if (!item || !cJSON_AddItemToArray(value, item)) {
                            cJSON_Delete(item);
                            cJSON_Delete(value);
                            value = nullptr;
                            break;
                        }
                    }
                }
            }
        } else if (error == ESP_OK) {
            error = ESP_ERR_NVS_TYPE_MISMATCH;
        }
    } else if (field.kind == ConfigKind::Boolean || !std::strcmp(field.ns, "pager")) {
        uint8_t number = 0;
        error = nvs_get_u8(handle, field.key, &number);
        if (error == ESP_OK) {
            value = field.kind == ConfigKind::Boolean ? cJSON_CreateBool(number) : cJSON_CreateNumber(number);
        }
    } else {
        int32_t number = 0;
        error = nvs_get_i32(handle, field.key, &number);
        if (error == ESP_ERR_NVS_NOT_FOUND && HasKey(field, "shake_level5")) {
            error = nvs_get_i32(handle, "shake_level", &number);
            number = std::clamp<int32_t>(number, 1, 10);
            number = number <= 7 ? (number - 1) / 2 : (number * 2 - 4) / 3;
            number = std::clamp<int32_t>(number, 1, 5);
        }
        if (error == ESP_ERR_NVS_NOT_FOUND && HasKey(field, "foot_msk")) {
            error = nvs_get_i32(handle, "hide_prog", &number);
            number = number ? 0 : kBookReaderFooterDefault;
        }
        if (error == ESP_ERR_NVS_NOT_FOUND && HasKey(field, "refresh_profile")) {
            error = nvs_get_i32(handle, "refresh_mode", &number);
            number = number == 1 ? 1 : 0;
        }
        if (error == ESP_ERR_NVS_NOT_FOUND && !std::strncmp(field.key, "offset_", 7)) {
            const std::string key = std::string("off_def_") + (field.key + 7);
            error = nvs_get_i32(handle, key.c_str(), &number);
        }
        if (error == ESP_ERR_NVS_NOT_FOUND && HasKey(field, "font_size")) {
            char font[SD_FILE_NAME_CAPACITY] = {};
            size_t length = sizeof(font);
            const auto font_error = nvs_get_str(handle, "font", font, &length);
            const char* extension = std::strrchr(font, '.');
            if (font_error == ESP_OK && extension &&
                (!strcasecmp(extension, ".ttf") || !strcasecmp(extension, ".otf"))) {
                number = BOARD_READER_FONT_SIZE;
                error = ESP_OK;
            }
        }
        if (HasKey(field, "refresh_profile") && number == 3) {
            number = 2;
        }
        if (error == ESP_OK) {
            value = cJSON_CreateNumber(number);
        }
    }
    if (error != ESP_OK && error != ESP_ERR_NVS_NOT_FOUND && error != ESP_ERR_NVS_TYPE_MISMATCH) {
        batch.error = s_nvs_error = error;
        cJSON_Delete(value);
        return nullptr;
    }
    if (error == ESP_OK && !value) {
        errno = ENOMEM;
        batch.error = s_nvs_error = ESP_ERR_NO_MEM;
        return nullptr;
    }
    if (!value || !ValidValue(field, value)) {
        if (error != ESP_ERR_NVS_NOT_FOUND) {
            ++s_invalid_nvs;
        }
        cJSON_Delete(value);
        value = DefaultValue(field);
    }
    return value;
}

static bool StoreNvs(const ConfigField& field, const cJSON* value, ConfigNvsBatch& batch) {
    // SDK 的 nvs_set_* 已比较原值；不再重复读取、转换为 JSON 后比较。
    esp_err_t error = batch.Open(field.ns);
    if (error == ESP_OK) {
        if (field.kind == ConfigKind::String) {
            error = nvs_set_str(batch.handle, field.key, value->valuestring);
        } else if (field.kind == ConfigKind::Bytes) {
            std::vector<uint8_t> bytes;
            for (const cJSON* item = value->child; item; item = item->next) {
                bytes.push_back(item->valueint);
            }
            error = nvs_set_blob(batch.handle, field.key, bytes.data(), bytes.size());
        } else if (field.kind == ConfigKind::Boolean || !std::strcmp(field.ns, "pager")) {
            error = nvs_set_u8(batch.handle, field.key, field.kind == ConfigKind::Boolean ? cJSON_IsTrue(value) : value->valueint);
        } else {
            error = nvs_set_i32(batch.handle, field.key, value->valueint);
        }
    }
    batch.error = s_nvs_error = error;
    batch.dirty |= error == ESP_OK;
    return error == ESP_OK;
}

static bool CommitNvs(ConfigNvsBatch& batch) {
    const bool ok = batch.Commit();
    s_nvs_error = batch.error;
    return ok;
}

static bool LoadResetPending() {
    ConfigNvsBatch batch;
    auto error = batch.Open("user_config");
    if (error == ESP_OK) {
        error = nvs_get_u8(batch.handle, "reset_pending", &s_reset_pending);
    }
    s_nvs_error = error;
    return error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND;
}

static bool StoreResetPending(uint8_t pending) {
    ConfigNvsBatch batch(true);
    if (batch.Open("user_config") != ESP_OK) {
        s_nvs_error = batch.error;
        return false;
    }
    auto error = pending ? nvs_set_u8(batch.handle, "reset_pending", pending)
                         : nvs_erase_key(batch.handle, "reset_pending");
    if (error == ESP_ERR_NVS_NOT_FOUND && !pending) {
        error = ESP_OK;
    }
    batch.error = error;
    batch.dirty = error == ESP_OK;
    if (!CommitNvs(batch)) {
        return false;
    }
    s_reset_pending = pending;
    return true;
}

static bool ClearPrivateNvs() {
    if (!SsidManager::GetInstance().Clear(s_reset_pending & kResetWifiPending)) {
        s_failure_logged = true;
        return false;
    }
    // 本项目仅翻页器使用片上 NimBLE。启动复查在协议栈初始化、配对导入之前完成。
    ConfigNvsBatch existing;
    ConfigNvsBatch batch(true);
    for (const char* ns : {
        #if CONFIG_BOARD_TYPE_METALIO_E_INK_4
        "bq27220", // 固定型号没有触发重新配置的型号字段。
        #endif
        "nimble_bond", "weather", "telephony", "workbuddy",
        "websocket", "mqtt", "yx_websocket", "yx_mqtt", "factory_test"}) {
        s_failure_stage = ns;
        // 只读探测，避免为未使用的服务创建永久占用 NVS 的空命名空间。
        s_nvs_error = existing.Open(ns);
        if (s_nvs_error == ESP_ERR_NVS_NOT_FOUND) {
            continue;
        }
        if (s_nvs_error == ESP_OK) {
            s_nvs_error = batch.Open(ns);
        }
        if (s_nvs_error != ESP_OK) {
            return false;
        }
        batch.error = !std::strcmp(ns, "factory_test") ? nvs_erase_key(batch.handle, "aging_restarts")
                                                       : nvs_erase_all(batch.handle);
        batch.dirty = batch.error == ESP_OK;
        if (!CommitNvs(batch)) {
            return false;
        }
    }
    return true;
}

static bool ApplyPendingDefaults() {
    if (!(s_reset_pending & kResetNvsPending)) {
        return true;
    }
    s_failure_logged = false;
    if ((s_reset_pending & kResetPrivatePending) && !ClearPrivateNvs()) {
        return false;
    }
    s_failure_stage = "reset_nvs";
    {
        ConfigNvsBatch batch(true);
        for (const auto& field : kFields) {
            ConfigJson value(DefaultValue(field), cJSON_Delete);
            if (!value || !StoreNvs(field, value.get(), batch)) {
                return false;
            }
        }
        if (!CommitNvs(batch)) {
            return false;
        }
    }
    // 恢复期间保留本机标记，启动复查后再清除，防止旧会话在重启前写回数据。
    if (s_initialized.load() && (s_reset_pending & kResetPrivatePending)) {
        return true;
    }
    return StoreResetPending(s_reset_pending & kResetFilesPending);
}

static ConfigRead ReadJson(const std::string& path, ConfigJson& root) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        return errno == ENOENT ? ConfigRead::Missing : ConfigRead::Unavailable;
    }
    struct stat st{};
    if (fstat(fileno(file), &st) || !S_ISREG(st.st_mode)) {
        std::fclose(file);
        return ConfigRead::Unavailable;
    }
    if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) >= SIZE_MAX) {
        std::fclose(file);
        errno = EOVERFLOW;
        return ConfigRead::Unavailable;
    }
    const size_t length = st.st_size;
    if (!ConfigMemoryAvailable(length + 1)) {
        std::fclose(file);
        s_failure_stage = "read_budget";
        errno = ENOMEM;
        return ConfigRead::Unavailable;
    }
    std::unique_ptr<char, decltype(&heap_caps_free)> text(
        static_cast<char*>(heap_caps_malloc(length + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), heap_caps_free);
    if (!text) {
        std::fclose(file);
        errno = ENOMEM;
        return ConfigRead::Unavailable;
    }
    const bool complete = std::fread(text.get(), 1, length, file) == length && !std::ferror(file);
    const int read_error = errno;
    const bool closed = std::fclose(file) == 0;
    if (!complete || !closed) {
        if (!complete) {
            errno = read_error ? read_error : EIO;
        }
        return ConfigRead::Unavailable;
    }
    text.get()[length] = '\0';
    if (std::memchr(text.get(), '\0', length)) {
        return ConfigRead::Corrupt;
    }
    size_t depth = 0;
    size_t max_depth = 0;
    size_t nodes = 1;
    size_t internal_bytes = 0;
    size_t string_start = 0;
    size_t string_escapes = 0;
    bool quoted = false;
    bool escaped = false;
    for (size_t i = 0; i < length; ++i) {
        const char c = text.get()[i];
        if (quoted) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
                ++string_escapes;
            } else if (c == '"') {
                quoted = false;
                const size_t allocation = i - string_start - string_escapes + 1;
                if (allocation <= CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) {
                    internal_bytes += allocation + 16;
                }
            }
        } else if (c == '"') {
            quoted = true;
            string_start = i;
            string_escapes = 0;
        } else if (c == '{' || c == '[') {
            ++nodes;
            max_depth = std::max(max_depth, ++depth);
        } else if ((c == '}' || c == ']') && depth) {
            --depth;
        } else if (c == ':' || c == ',') {
            ++nodes;
        }
    }
    if (max_depth > CJSON_NESTING_LIMIT || !ConfigStackAvailable(max_depth)) {
        s_failure_stage = "stack_budget";
        errno = ENOMEM;
        return ConfigRead::Unavailable;
    }
    // 按当前 malloc 阈值区分短字符串与 PSRAM 节点、长文本及打印缓冲，计入堆块开销。
    if (sizeof(cJSON) <= CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) {
        internal_bytes += nodes * (sizeof(cJSON) + 16);
    }
    if (length > (SIZE_MAX - kInternalWorkingBytes) / 4 ||
        nodes > (SIZE_MAX - length * 4 - kInternalWorkingBytes) / (sizeof(cJSON) + 32)) {
        errno = EOVERFLOW;
        return ConfigRead::Unavailable;
    }
    if (!ConfigMemoryAvailable(nodes * (sizeof(cJSON) + 32) + length * 4 + kInternalWorkingBytes,
                               internal_bytes)) {
        s_failure_stage = "parse_budget";
        errno = ENOMEM;
        return ConfigRead::Unavailable;
    }
    uint32_t before = 0, after = 0;
    if (!FirmwareReadAllocationFailures(before)) {
        s_failure_stage = "allocation_monitor";
        return ConfigRead::Unavailable;
    }
    root.reset(cJSON_ParseWithLengthOpts(text.get(), length + 1, nullptr, true));
    if (!root) {
        if (!FirmwareReadAllocationFailures(after) || before != after) {
            errno = ENOMEM;
            return ConfigRead::Unavailable;
        }
        return ConfigRead::Corrupt;
    }
    return ConfigRead::Ok;
}

static bool RemoveSharedProductPreferences(cJSON* root) {
    bool removed = false;
    for (cJSON* shared = cJSON_IsObject(root) ? root->child : nullptr; shared; shared = shared->next) {
        if (!cJSON_IsObject(shared) || !shared->string || std::strcmp(shared->string, "shared")) {
            continue;
        }
        // 按节点删除，避免重复分组或字段只清理首项。
        cJSON* next_group;
        for (cJSON* group = shared->child; group; group = next_group) {
            next_group = group->next;
            const std::string_view name = group->string ? group->string : "";
            const bool ui = name == "ui";
            if (!cJSON_IsObject(group) || (!ui && name != "chat_cloud")) {
                continue;
            }
            cJSON* next_field;
            for (cJSON* field = group->child; field; field = next_field) {
                next_field = field->next;
                const std::string_view key = field->string ? field->string : "";
                if (ui ? (key == "language" || key == "setup_done") : (key == "provider" || key == "yx_tts")) {
                    cJSON_Delete(cJSON_DetachItemViaPointer(group, field));
                    removed = true;
                }
            }
            if (!group->child) {
                cJSON_Delete(cJSON_DetachItemViaPointer(shared, group));
                removed = true;
            }
        }
    }
    return removed;
}

static bool RemoveUuid(cJSON* root) {
    bool removed = false;
    cJSON* boards = cJSON_GetObjectItemCaseSensitive(root, "boards");
    for (cJSON* board = cJSON_IsObject(boards) ? boards->child : nullptr; board; board = board->next) {
        cJSON* devices = cJSON_GetObjectItemCaseSensitive(board, "devices");
        for (cJSON* device = cJSON_IsArray(devices) ? devices->child : nullptr; device; device = device->next) {
            cJSON* identity = cJSON_GetObjectItemCaseSensitive(device, "board");
            while (cJSON_IsObject(identity) && cJSON_GetObjectItemCaseSensitive(identity, "uuid")) {
                cJSON_DeleteItemFromObjectCaseSensitive(identity, "uuid");
                removed = true;
            }
        }
    }
    return removed;
}

static bool WriteJson(bool reading, cJSON* root, bool damaged = false) {
    s_failure_stage = "serialize";
    std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_Print(root), cJSON_free);
    if (!text) {
        errno = ENOMEM;
        return false;
    }
    const std::string path = ConfigPath(reading);
    s_failure_stage = "preserve_invalid";
    if (damaged) {
        if ((std::remove((path + ".invalid").c_str()) && errno != ENOENT) ||
            std::rename(path.c_str(), (path + ".invalid").c_str())) {
            return false;
        }
    }
    s_failure_stage = "write_file";
    if (!SdEnsureDirectory(SD_PATH_SETTINGS)) {
        return false;
    }
    const bool ok = WriteFileAtomic(path.c_str(), reinterpret_cast<const uint8_t*>(text.get()), std::strlen(text.get()));
    s_failure_logged = !ok;
    return ok;
}

static bool ImportJson(cJSON* root, bool reading, bool defaults) {
    ConfigNvsBatch batch(true);
    s_failure_stage = "import_nvs";
    unsigned invalid = 0;
    const ConfigField* first_invalid = nullptr;
    const char* first_reason = "none";
    for (const auto& field : kFields) {
        if (IsReading(field) != reading) {
            continue;
        }
        s_invalid_structure = false;
        cJSON* group = FieldGroup(root, field, false);
        const cJSON* value = ConfigItem(group, field.key);
        ConfigJson fallback(nullptr, cJSON_Delete);
        const bool use_default = defaults || !ValidValue(field, value);
        if (use_default) {
            if (!defaults && (value || s_invalid_structure)) {
                ++invalid;
                if (!first_invalid) {
                    first_invalid = &field;
                    const bool correct_type = (field.kind == ConfigKind::Integer && cJSON_IsNumber(value)) ||
                                              (field.kind == ConfigKind::Boolean && cJSON_IsBool(value)) ||
                                              (field.kind == ConfigKind::String && cJSON_IsString(value)) ||
                                              (field.kind == ConfigKind::Bytes && cJSON_IsArray(value));
                    first_reason = s_invalid_structure ? "structure" : correct_type ? "constraint" : "type";
                }
            }
            fallback.reset(DefaultValue(field));
            value = fallback.get();
        }
        if (HasKey(field, "font_size") && value) {
            const cJSON* font = ConfigItem(group, "font");
            const char* extension = cJSON_IsString(font) ? std::strrchr(font->valuestring, '.') : nullptr;
            const bool vector_font = extension && (!strcasecmp(extension, ".ttf") || !strcasecmp(extension, ".otf"));
            if ((vector_font && (use_default || value->valueint == 0)) || (!vector_font && value->valueint != 0)) {
                fallback.reset(cJSON_CreateNumber(vector_font ? BOARD_READER_FONT_SIZE : 0));
                value = fallback.get();
                if (!use_default) {
                    ++invalid;
                    if (!first_invalid) {
                        first_invalid = &field;
                        first_reason = "font_size_combination";
                    }
                }
            }
        }
        if (HasKey(field, "foot_layout") && value && value->valueint == kBookReaderFooterCustom) {
            const cJSON* positions = ConfigItem(group, "foot_positions");
            if (!cJSON_IsNumber(positions) || positions->valuedouble != positions->valueint ||
                positions->valueint < 0 || !BookReaderPrefsValidFooterPositions(positions->valueint)) {
                fallback.reset(DefaultValue(field));
                value = fallback.get();
                ++invalid;
                if (!first_invalid) {
                    first_invalid = &field;
                    first_reason = "combination";
                }
            }
        }
        if (!value || !StoreNvs(field, value, batch)) {
            return false;
        }
    }
    if (!CommitNvs(batch)) {
        return false;
    }
    if (invalid) {
        const char* group = ProductGroup(first_invalid->ns);
        ESP_LOGW(TAG, "operation=load file=%s invalid_fields=%u first=%s.%s reason=%s action=use_defaults; JSON retained",
                 reading ? "reader_data" : "sys_config", invalid, group ? group : first_invalid->ns, first_invalid->key, first_reason);
    }
    return true;
}

static ConfigRead LoadConfig(bool reading, ConfigJson& root, bool& damaged) {
    const std::string path = ConfigPath(reading);
    auto result = ReadJson(path, root);
    if (result == ConfigRead::Ok || result == ConfigRead::Unavailable) {
        return result;
    }
    damaged = result == ConfigRead::Corrupt;
    for (const char* suffix : {".backup", ".tmp"}) {
        ConfigJson backup(nullptr, cJSON_Delete);
        const std::string source = path + suffix;
        const auto recovered = ReadJson(source, backup);
        if (recovered == ConfigRead::Unavailable) {
            return recovered;
        }
        if (recovered == ConfigRead::Ok) {
            s_failure_stage = "recover_file";
            if (damaged && result == ConfigRead::Corrupt &&
                ((std::remove((path + ".invalid").c_str()) && errno != ENOENT) ||
                 std::rename(path.c_str(), (path + ".invalid").c_str()))) {
                return ConfigRead::Unavailable;
            }
            if (std::rename(source.c_str(), path.c_str())) {
                return ConfigRead::Unavailable;
            }
            root = std::move(backup);
            damaged = false;
            ESP_LOGW(TAG, "operation=recover file=%s source=%s", reading ? "reader_data" : "sys_config", suffix);
            return ConfigRead::Ok;
        }
        damaged |= recovered == ConfigRead::Corrupt;
    }
    return result;
}

static bool SyncFile(bool reading) {
    ConfigSnapshot revision{};
    std::array<bool, kFieldCount> dirty{};
    {
        std::lock_guard<std::mutex> lock(s_changes_mutex);
        for (size_t i = 0; i < kFieldCount; ++i) {
            revision[i] = s_changes[i].revision;
            dirty[i] = revision[i] != s_changes[i].saved;
        }
    }
    const unsigned generation = SdAccessMountGeneration();
    const bool fresh = s_files[reading].generation != generation;
    const bool restoring = s_reset_pending & (1u << reading);
    ConfigJson root(nullptr, cJSON_Delete);
    bool damaged = false;
    const auto result = LoadConfig(reading, root, damaged);
    if (result == ConfigRead::Unavailable) {
        s_failure_warning = !std::strcmp(s_failure_stage, "read") || std::strstr(s_failure_stage, "budget");
        return false;
    }
    const bool created = result != ConfigRead::Ok;
    const bool invalid_file = result == ConfigRead::Corrupt;
    const bool defaults = damaged && !restoring;
    if (created || (restoring && !cJSON_IsObject(root.get()))) {
        root.reset(cJSON_CreateObject());
        if (!root || !cJSON_AddNumberToObject(root.get(), "version", 1)) {
            return false;
        }
    }
    std::array<bool, 4> seed{};
    if (!reading && fresh && !created && !restoring) {
        for (const auto scope : {ConfigScope::Board, ConfigScope::Device}) {
            cJSON* owner = FieldOwner(root.get(), scope, false);
            seed[static_cast<size_t>(scope)] = !owner && !s_invalid_structure;
        }
    }
    bool write = created || restoring;
    if (!reading) {
        write |= RemoveSharedProductPreferences(root.get());
        write |= RemoveUuid(root.get());
    }
    {
        ConfigNvsBatch batch;
        for (size_t i = 0; i < kFieldCount; ++i) {
            const auto& field = kFields[i];
            if (IsReading(field) != reading) {
                continue;
            }
            bool export_field = created || restoring || seed[static_cast<size_t>(field.scope)] || (!fresh && dirty[i]);
            // 已有板卡节点可能只含充电参数，逐项补齐当前版本的偏好。
            if (!export_field && fresh && field.scope == ConfigScope::Board && ProductGroup(field.ns)) {
                cJSON* group = FieldGroup(root.get(), field, false);
                export_field = !ConfigItem(group, field.key) && !s_invalid_structure;
            }
            if (!export_field) {
                continue;
            }
            s_failure_stage = "export_nvs";
            ConfigJson value(defaults ? DefaultValue(field) : NvsValue(field, batch), cJSON_Delete);
            if (!value || !PutField(root.get(), field, value.release())) {
                return false;
            }
            write = true;
        }
    }
    if ((fresh || created) && !restoring && !ImportJson(root.get(), reading, defaults)) {
        return false;
    }
    if (write && !WriteJson(reading, root.get(), invalid_file)) {
        return false;
    }
    if (restoring && !StoreResetPending(s_reset_pending & ~(1u << reading))) {
        s_failure_stage = "reset_state";
        return false;
    }
    s_files[reading].generation = generation;
    {
        std::lock_guard<std::mutex> lock(s_changes_mutex);
        for (size_t i = 0; i < kFieldCount; ++i) {
            if (IsReading(kFields[i]) == reading) {
                s_changes[i].saved = revision[i];
            }
        }
    }
    if (defaults) {
        ESP_LOGW(TAG, "operation=recover file=%s reason=syntax action=use_defaults",
                 reading ? "reader_data" : "sys_config");
    }
    return true;
}

static bool ClearPrivateFiles() {
    // 不递归删除 telephony，保留用户上传的铃声。
    for (const char* path : {SD_PATH_SMS, SD_PATH_CHAT_LOG, SD_PATH_A2UI_CACHE}) {
        struct stat info{};
        if (stat(path, &info) != 0) {
            if (errno == ENOENT) {
                continue;
            }
            ESP_LOGE(TAG, "operation=reset stage=stat_history errno=%d", errno);
            return false;
        }
        const auto result = SdFileDelete(path, true, nullptr, nullptr);
        if (result != SdFileStatus::Ok) {
            ESP_LOGE(TAG, "operation=reset stage=delete_history status=%d", int(result));
            return false;
        }
    }
    if (!SdLogWriter_Clear()) {
        ESP_LOGE(TAG, "operation=reset stage=clear_logs errno=%d", errno);
        return false;
    }
    // 先移除各写入器的暂存和备份文件，避免启动时恢复旧配置。
    for (const char* path : {
             SD_PATH_PHONE_CONTACTS ".tmp", SD_PATH_PHONE_CONTACTS ".backup", SD_PATH_PHONE_CONTACTS,
             SD_PATH_CALL_LOG ".tmp", SD_PATH_CALL_LOG ".backup", SD_PATH_CALL_LOG,
             SD_PATH_BT_AUDIO_DEVICES ".tmp", SD_PATH_BT_AUDIO_DEVICES ".backup", SD_PATH_BT_AUDIO_DEVICES,
             SD_PATH_KEY_BINDINGS ".tmp", SD_PATH_KEY_BINDINGS ".backup", SD_PATH_KEY_BINDINGS,
             SD_PATH_WIFI_CONFIG ".tmp", SD_PATH_WIFI_CONFIG ".bak", SD_PATH_WIFI_CONFIG}) {
        if (unlink(path) != 0 && errno != ENOENT) {
            ESP_LOGE(TAG, "operation=reset stage=remove_config errno=%d", errno);
            return false;
        }
    }
    return true;
}

static void SyncConfigs() {
    if (s_restart_pending.load()) {
        return;
    }
    SdAccessTransaction transaction;
    if (!transaction && !(s_reset_pending & kResetNvsPending)) {
        return;
    }
    std::array<bool, 2> pending{};
    for (size_t i = 0; i < pending.size(); ++i) {
        pending[i] = transaction && ((s_reset_pending & (1u << i)) ||
                     s_files[i].generation != SdAccessMountGeneration());
    }
    if (transaction) {
        std::lock_guard<std::mutex> lock(s_changes_mutex);
        for (size_t i = 0; i < kFieldCount; ++i) {
            pending[IsReading(kFields[i])] |= s_changes[i].revision != s_changes[i].saved;
        }
    }
    if (!pending[0] && !pending[1] && !(s_reset_pending & kResetNvsPending)) {
        return;
    }
    if (!ConfigMemoryAvailable()) {
        if (!s_memory_deferred) {
            ESP_LOGW(TAG, "operation=sync reason=memory_budget action=defer; NVS retained");
            s_memory_deferred = true;
        }
        return;
    }
    if (!ApplyPendingDefaults()) {
        if (!s_failure_logged && (!s_files[0].failed || (s_reset_pending & kResetPrivatePending))) {
            ESP_LOGE(TAG, "operation=reset stage=%s code=%d; retry retained", s_failure_stage, int(s_nvs_error));
        }
        s_files[0].failed = s_files[1].failed = true;
        return;
    }
    if (!transaction) {
        return;
    }
    for (int reading = 0; reading < 2; ++reading) {
        if (!pending[reading]) {
            continue;
        }
        const bool loading = s_files[reading].generation != SdAccessMountGeneration();
        s_failure_stage = "read";
        s_failure_warning = s_failure_logged = false;
        s_invalid_nvs = 0;
        s_nvs_error = ESP_OK;
        errno = 0;
        const bool ok = SyncFile(reading);
        if (!ok && !s_files[reading].failed && !s_failure_logged) {
            const bool deferred = s_failure_warning || errno == ENOMEM || s_nvs_error == ESP_ERR_NO_MEM;
            ESP_LOG_LEVEL_LOCAL(deferred ? ESP_LOG_WARN : ESP_LOG_ERROR, TAG,
                                "operation=sync file=%s stage=%s errno=%d code=%d; NVS retained",
                                reading ? "reader_data" : "sys_config", s_failure_stage, errno, int(s_nvs_error));
        } else if (ok && (loading || s_files[reading].failed || s_memory_deferred)) {
            ESP_LOGI(TAG, "operation=sync file=%s result=%s", reading ? "reader_data" : "sys_config", loading ? "loaded" : "recovered");
        }
        if (ok && s_invalid_nvs) {
            ESP_LOGW(TAG, "operation=export file=%s invalid_fields=%u action=use_defaults", reading ? "reader_data" : "sys_config", s_invalid_nvs);
        }
        s_files[reading].failed = !ok;
    }
    s_memory_deferred = false;
}

static void QueueSync() {
    if (!s_queued.exchange(true)) {
        if (!TaskExecutor::Schedule([] {
                s_queued.store(false);
                UserConfigRetry();
            }, TaskDomain::Storage)) {
            s_queued.store(false);
        }
    }
}

static bool MarkChanged(nvs_handle_t handle, const char* ns, const char* key) {
    if (!s_initialized.load() || s_restart_pending.load()) {
        return false;
    }
    bool found = false;
    std::lock_guard<std::mutex> lock(s_changes_mutex);
    for (size_t i = 0; i < kFieldCount; ++i) {
        if (!std::strcmp(kFields[i].ns, ns) && (!key || !std::strcmp(kFields[i].key, key))) {
            if (handle) {
                s_changes[i].writer = handle;
            } else {
                ++s_changes[i].revision;
            }
            found = true;
        }
    }
    return found;
}

static void DiscardChanges(nvs_handle_t handle) {
    std::lock_guard<std::mutex> lock(s_changes_mutex);
    for (auto& change : s_changes) {
        if (change.writer == handle) {
            change.writer = 0;
        }
    }
}

static void CommitChanges(nvs_handle_t handle) {
    bool changed = !handle;
    {
        std::lock_guard<std::mutex> lock(s_changes_mutex);
        for (auto& change : s_changes) {
            if (handle && change.writer == handle) {
                change.writer = 0;
                ++change.revision;
                changed = true;
            }
        }
    }
    if (changed) {
        if (TaskExecutor::IsCurrent(TaskDomain::Storage)) {
            UserConfigRetry();
        } else {
            QueueSync();
        }
    }
}

void UserConfigInitialize() try {
    if (s_initialized.load()) {
        return;
    }
    s_mac = SystemInfo::GetMacAddress();
    s_changes.resize(kFieldCount);
    if (!LoadResetPending()) {
        ESP_LOGE(TAG, "operation=initialize stage=reset_state code=%d", int(s_nvs_error));
        return;
    }
    SyncConfigs();
    s_initialized.store(true);
    SettingsConfigureMirror(MarkChanged, CommitChanges, DiscardChanges);
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=initialize result=no_memory; NVS retained");
}

void UserConfigRetry() try {
    if (!TaskExecutor::IsCurrent(TaskDomain::Storage)) {
        QueueSync();
        return;
    }
    if (!s_initialized.load()) {
        UserConfigInitialize();
        return;
    }
    // 独立数据只在确认恢复或开机时清理，普通同步不能续跑失败的清理。
    if (!(s_reset_pending & kResetPrivatePending)) {
        SyncConfigs();
    }
} catch (const std::bad_alloc&) {
    if (!s_memory_deferred) {
        ESP_LOGW(TAG, "operation=sync result=no_memory; retry retained");
        s_memory_deferred = true;
    }
}

bool UserConfigRestoreDefaults(unsigned generation) try {
    if (!TaskExecutor::IsCurrent(TaskDomain::Storage)) {
        ESP_LOGE(TAG, "operation=reset reason=storage_task_required");
        return false;
    }
    if (!s_initialized.load()) {
        UserConfigInitialize();
    }
    PowerNeedHold awake(PowerNeed::StandbyInhibit);
    const auto status = SdAccessStatus();
    const auto& usb = UsbVirtualDisk::GetInstance();
    if (!s_initialized.load() || !ConfigMemoryAvailable() || usb.IsBusy() || usb.IsGadgetActive() ||
        status.code == StorageErrorCode::Busy || status.code == StorageErrorCode::UsbOwned) {
        ESP_LOGW(TAG, "operation=reset stage=admission storage=%d", int(status.code));
        return false;
    }
    // 只清理确认时的介质，不把删除个人文件的操作挂到下次插卡。
    SdAccessTransition exclusive;
    if (!exclusive || generation != SdAccessMountGeneration()) {
        ESP_LOGW(TAG, "operation=reset stage=storage reason=busy_or_changed");
        return false;
    }
    if (!DeviceProfileReset(!status) || (!status && !ClearPrivateFiles())) {
        return false;
    }
    const uint8_t local = kResetNvsPending | kResetPrivatePending | (status ? kResetWifiPending : 0);
    if (!StoreResetPending(kResetFilesPending | local)) {
        ESP_LOGE(TAG, "operation=reset stage=prepare code=%d", int(s_nvs_error));
        return false;
    }
    if (!status) {
        SyncConfigs();
        if (s_reset_pending & kResetFilesPending) {
            return false;
        }
    } else if (!ApplyPendingDefaults()) {
        if (!s_failure_logged) {
            ESP_LOGE(TAG, "operation=reset stage=%s code=%d", s_failure_stage, int(s_nvs_error));
        }
        return false;
    }
    if (!SystemRequestReboot()) {
        return false;
    }
    s_restart_pending.store(true);
    SdAccessQuiesce();
    ESP_LOGI(TAG, "operation=reset result=%s", status ? "nvs_committed_sd_pending" : "committed");
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=reset result=no_memory");
    return false;
}
