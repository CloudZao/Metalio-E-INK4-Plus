#include <atomic>
#include <charconv>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include "bluetooth_audio.h"
#include "bt_chip_ota.h"
#include "infra/tasks/task_create.h"
#include "boards/common/audio/audio_codec.h"
#include "boards/common/board/board.h"
#include "boards/common/power/power_hw.h"
#include "config.h"
#include "simple_uart.hpp"
#include "sysmgmt/power/policy/power_policy.h"

static constexpr const char* TAG = "BluetoothAudio";

static BluetoothAudioConfig s_config{};

static constexpr int kAckTimeoutMs = 1000;            // 模式成功应答等待上限
static constexpr int64_t kBootSettleUs = 700000;      // 重新上电后的稳定时间
static std::atomic<bool> s_powered{true};             // 蓝牙芯片供电状态
static std::atomic<unsigned> s_power_epoch{0};        // 当前电源周期
static std::atomic<unsigned> s_ready_epoch{~0U};      // 已确认模式成功的电源周期
static std::atomic<unsigned> s_completed_epoch{~0U};  // 本轮重试已结束的电源周期
static std::atomic<int64_t> s_power_restored_us{0};   // 最近一次恢复供电时间
static std::atomic<bool> s_requested{false};          // 初始化任务已排队或正在执行
static std::atomic<TaskHandle_t> s_worker{nullptr};   // 模式初始化后台任务
void (*s_boot_reset_done)() = nullptr;                // 启动复位结束后通知板级调度
static bool s_codec_started = false;                  // 初始输出音量已设置
static std::mutex s_reply_mutex;                      // 保护跨任务应答状态
static char s_reply_line[128]{};                      // 当前串口应答行
static size_t s_reply_length = 0;                     // 当前应答行长度
static bool s_reply_overflow = false;                 // 当前应答行超长
static bool s_applying = false;                       // 正在执行模式配置
static bool s_expect_mode = false;                    // 已发送模式命令并等待确认
static bool s_mode_ack = false;                       // 已收到模式1成功应答
static bool s_command_error = false;                  // 本次配置收到失败应答
static char s_bt_version[64] = {};                    // 最近收到的有效版本，由应答互斥锁保护
static bool s_name_received = false;                  // 已收到名称查询应答
static bool s_name_matches = false;                   // 模块名称与板级设备名称一致

#if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
static int64_t s_battery_valid_until_us = 0;
static uint16_t s_battery_percent = 0;
static uint16_t s_battery_mv = 0;

static void ParseBatteryReply(const char* reply, const char* end) {
    uint16_t percent, mv;
    const auto soc = std::from_chars(reply, end, percent);
    if (soc.ec != std::errc{} || soc.ptr == end || *soc.ptr != ',' || percent > 100) {
        return;
    }
    const auto voltage = std::from_chars(soc.ptr + 1, end, mv);
    if (voltage.ec == std::errc{} && voltage.ptr == end && mv >= 2500 && mv <= 5000) {
        s_battery_percent = percent;
        s_battery_mv = mv;
        s_battery_valid_until_us = esp_timer_get_time() + 2LL * 1000 * 1000;
    }
}
#endif

static void OnUartData(const std::vector<uint8_t>& data) {
    if (s_config.on_uart_data) {
        s_config.on_uart_data(data);
    }
    std::lock_guard<std::mutex> lock(s_reply_mutex);
    for (uint8_t c : data) {
        if (c == '\r' || c == '\n') {
            s_reply_line[s_reply_length] = 0;
            if (!s_reply_overflow) {
                const char* reply = s_reply_line;
                while (*reply == ' ') {
                    ++reply;
                }
                size_t reply_length = strlen(reply);
                while (reply_length > 0 && reply[reply_length - 1] == ' ') {
                    --reply_length;
                }
                constexpr const char* name_prefix = "AT+LOCAL_NAME=";
                const size_t name_prefix_length = strlen(name_prefix);
                if (s_config.device_name && reply_length >= name_prefix_length &&
                    strncmp(reply, name_prefix, name_prefix_length) == 0 &&
                    strncmp(reply + name_prefix_length, "AT+SLBN=", 8) != 0) {
                    s_name_received = true;
                    s_name_matches = reply_length - name_prefix_length == strlen(s_config.device_name) &&
                        strncmp(reply + name_prefix_length, s_config.device_name,
                                reply_length - name_prefix_length) == 0;
                }
                constexpr const char* version_prefix = "AT+GVER=";
                const size_t prefix_length = strlen(version_prefix);
                if (reply_length > prefix_length && strncmp(reply, version_prefix, prefix_length) == 0) {
                    const char* version = reply + prefix_length;
                    const size_t version_length = reply_length - prefix_length;
                    if (version_length > 1 && version_length < sizeof(s_bt_version) && version[0] == 'V' &&
                        strspn(version, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-_+") ==
                            version_length) {
                        memcpy(s_bt_version, version, version_length);
                        s_bt_version[version_length] = '\0';
                    }
                }
                #if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
                constexpr char battery_prefix[] = "AT+GBAT=";
                if (strncmp(reply, battery_prefix, sizeof(battery_prefix) - 1) == 0 && s_powered.load()) {
                    ParseBatteryReply(reply + sizeof(battery_prefix) - 1, reply + reply_length);
                }
                #endif
            }
            if (!s_reply_overflow && s_applying) {
                const char* mode = strstr(s_reply_line, "SET MODE 1");
                if (s_expect_mode && mode && (mode[10] == 0 || mode[10] == ' ')) {
                    s_mode_ack = true;
                }
                if (strstr(s_reply_line, "ERROR") || strstr(s_reply_line, "FAIL")) {
                    s_command_error = true;
                }
            }
            s_reply_length = 0;
            s_reply_overflow = false;
        } else if (c >= 32 && c < 127) {
            if (s_reply_length + 1 < sizeof(s_reply_line)) {
                s_reply_line[s_reply_length++] = char(c);
            } else {
                s_reply_overflow = true;
            }
        }
    }
}

static bool PowerUnchanged(unsigned epoch) {
    return s_powered.load() && s_power_epoch.load() == epoch;
}

static bool VersionAtLeast(const char* version, unsigned minor) {
    if (*version++ != 'V') {
        return false;
    }
    unsigned parts[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        if (*version < '0' || *version > '9') {
            return false;
        }
        while (*version >= '0' && *version <= '9') {
            if (parts[i] > 6553 || (parts[i] == 6553 && *version > '5')) {
                return false;
            }
            parts[i] = parts[i] * 10 + unsigned(*version++ - '0');
        }
        if (i == 0 && *version++ != '.') {
            return false;
        }
    }
    if (*version != '\0') {
        return false;
    }
    return parts[0] > 1 || (parts[0] == 1 && parts[1] >= minor);
}

static bool QueryIdentity(unsigned epoch, bool name) {
    {
        std::lock_guard<std::mutex> lock(s_reply_mutex);
        if (name) {
            s_name_received = false;
        } else {
            s_bt_version[0] = '\0';
        }
    }
    if (!PowerUnchanged(epoch) ||
        !SimpleUart::getInstance().sendString(name ? "AT+GLBN=1\r\n" : "AT+GVER=1\r\n")) {
        ESP_LOGW(TAG, "Identity query send failed stage=%s", name ? "name" : "version");
        return false;
    }
    const int64_t deadline = esp_timer_get_time() + kAckTimeoutMs * 1000;
    while (PowerUnchanged(epoch) && esp_timer_get_time() < deadline) {
        {
            std::lock_guard<std::mutex> lock(s_reply_mutex);
            if (name ? s_name_received : s_bt_version[0] != '\0') {
                return true;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGW(TAG, "Identity query incomplete stage=%s", name ? "name" : "version");
    return false;
}

static void ConfigureDeviceName(unsigned epoch) {
    if (!s_config.device_name) {
        return;
    }
    auto& uart = SimpleUart::getInstance();
    std::lock_guard<std::recursive_timed_mutex> transaction(uart.commandMutex());
    if (!QueryIdentity(epoch, false)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s_reply_mutex);
        if (!VersionAtLeast(s_bt_version, 4)) {
            return;
        }
    }
    if (!QueryIdentity(epoch, true)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s_reply_mutex);
        if (s_name_matches) {
            return;
        }
    }
    // 设置名称会重启模块，必须在音频模式初始化之前完成。
    const std::string command = std::string("AT+SLBN=") + s_config.device_name + "\r\n";
    if (!PowerUnchanged(epoch) || !uart.sendString(command)) {
        ESP_LOGW(TAG, "Device name configuration send failed");
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(700));
    if (QueryIdentity(epoch, true)) {
        std::lock_guard<std::mutex> lock(s_reply_mutex);
        if (s_name_matches) {
            ESP_LOGI(TAG, "Device name configured");
        } else {
            ESP_LOGW(TAG, "Device name verification mismatch");
        }
    }
}

static bool ApplyMode(unsigned epoch) {
    auto& uart = SimpleUart::getInstance();
    std::lock_guard<std::recursive_timed_mutex> transaction(uart.commandMutex());

    struct ReplyScope {
        ~ReplyScope() {
            std::lock_guard<std::mutex> lock(s_reply_mutex);
            s_applying = false;
            s_expect_mode = false;
        }
    } scope;

    {
        std::lock_guard<std::mutex> lock(s_reply_mutex);
        s_expect_mode = false;
        s_mode_ack = false;
        s_command_error = false;
        s_applying = true;
        s_reply_length = 0;
        s_reply_overflow = false;
    }
    if (!PowerUnchanged(epoch) || !uart.sendString("AT+RX=2\r\n")) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(700));
    if (!PowerUnchanged(epoch)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(s_reply_mutex);
        if (s_command_error) {
            return false;
        }
        s_reply_length = 0;
        s_reply_overflow = false;
        s_expect_mode = true;
    }
    if (!uart.sendString("AT+MODE=1\r\n")) {
        return false;
    }
    const int64_t deadline = esp_timer_get_time() + kAckTimeoutMs * 1000;
    while (PowerUnchanged(epoch) && esp_timer_get_time() < deadline) {
        {
            std::lock_guard<std::mutex> lock(s_reply_mutex);
            if (s_command_error) {
                return false;
            }
            if (s_mode_ack) {
                return true;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

static void NotifyBootResetDone() {
    const auto callback = s_boot_reset_done;
    s_boot_reset_done = nullptr;
    if (callback) {
        callback();
    }
}

/**
 * @brief AT 一直无应答时的兜底：芯片可能因升级中途 ESP 复位而停在 OTA 模式，发 0x0B 中止重启后重试
 */
static bool RecoverUnresponsiveChip(unsigned epoch) {
    if (!BtChipOta_SendAbortReboot()) {
        return false;
    }
    for (int attempt = 0; attempt < 2 && PowerUnchanged(epoch); ++attempt) {
        if (ApplyMode(epoch)) {
            ESP_LOGI(TAG, "Audio mode recovered after chip recovery");
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    return false;
}

static void ModeWorker(void*) {
    bool boot_reset = s_config.reset_on_boot;
    // GPIO 共享串口需尽快交还板级初始化，音频失败时不自动发送 OTA 中止命令。
    const int retries = s_config.shared_gpio_uart ? 0 : 3;
    if (!boot_reset) {
        NotifyBootResetDone();
    }
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        PowerNeedHold power(PowerNeed::PeripheralReset);
        unsigned epoch = s_power_epoch.load();
        bool success = false;
        for (int attempt = 0; attempt <= retries; ++attempt) {
            const char* stage = "reset";
            bool reset_ok = true;
            if (boot_reset) {
                reset_ok = power_hw_bt_power_reset() == ESP_OK;
                epoch = s_power_epoch.load();
                if (reset_ok) {
                    boot_reset = false;
                    NotifyBootResetDone();
                }
            }
            if (reset_ok) {
                if (!PowerUnchanged(epoch)) {
                    break;
                }
                const int64_t settle = kBootSettleUs - (esp_timer_get_time() - s_power_restored_us.load());
                if (settle > 0) {
                    vTaskDelay(pdMS_TO_TICKS((settle + 999) / 1000));
                }
                if (attempt == 0) {
                    ConfigureDeviceName(epoch);
                }
                if (ApplyMode(epoch)) {
                    success = true;
                    break;
                }
                stage = "mode_ack";
            }
            ESP_LOGW(TAG, "Audio initialization failed stage=%s attempt=%d/%d", stage, attempt + 1, retries + 1);
            if (attempt == retries || (reset_ok && !PowerUnchanged(epoch))) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        if (!success && !s_config.shared_gpio_uart && PowerUnchanged(epoch)) {
            success = RecoverUnresponsiveChip(epoch);
        }
        if (s_power_epoch.load() == epoch) {
            s_ready_epoch.store(success ? epoch : ~0U);
            // 同一电源周期失败后不因轮询重新启动一轮重试。
            s_completed_epoch.store(epoch);
        }
        NotifyBootResetDone();
        s_requested.store(false);
        if (!success) {
            ESP_LOGE(TAG, "Audio mode unavailable after initialization");
        }
    }
}

AudioCodec* BluetoothAudio_GetCodec() {
    return Board::GetInstance().GetAudioCodec();
}

void BluetoothAudio_Init(const BluetoothAudioConfig& config, void (*on_boot_reset_done)()) {
    s_config = config;
    s_boot_reset_done = on_boot_reset_done;
    if (!s_config.shared_gpio_uart) {
        BluetoothAudio_SetPa(false);
    }
    auto& uart = SimpleUart::getInstance();
    if (!uart.begin(BT_AUDIO_TX_PIN, BT_AUDIO_RX_PIN, 115200, config.uart_port, config.shared_gpio_uart)) {
        s_completed_epoch.store(s_power_epoch.load());
        ESP_LOGE(TAG, "BT UART initialization failed");
        NotifyBootResetDone();
        return;
    }
    uart.registerObserver(OnUartData);
    TaskHandle_t worker = nullptr;
    if (FirmwareCreateTask(ModeWorker, "bt_mode_init", 4096, nullptr, 5, &worker, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_completed_epoch.store(s_power_epoch.load());
        ESP_LOGE(TAG, "Audio mode worker creation failed");
        NotifyBootResetDone();
        return;
    }
    s_worker.store(worker);
    if (!s_config.shared_gpio_uart) {
        BluetoothAudio_RequestModeInit();
    }
}

void BluetoothAudio_RequestModeInit() {
    const auto worker = s_worker.load();
    if (!worker || !s_powered.load() || s_completed_epoch.load() == s_power_epoch.load()) {
        return;
    }
    bool expected = false;
    if (s_requested.compare_exchange_strong(expected, true)) {
        xTaskNotifyGive(worker);
    }
}

void BluetoothAudio_OnPowerOff() {
    s_powered.store(false);
    #if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
    std::lock_guard<std::mutex> lock(s_reply_mutex);
    s_battery_valid_until_us = 0;
    #endif
    s_power_epoch.fetch_add(1);
    s_ready_epoch.store(~0U);
    s_completed_epoch.store(~0U);
}

void BluetoothAudio_OnPowerRestored() {
    s_power_restored_us.store(esp_timer_get_time());
    s_powered.store(true);
}

bool BluetoothAudio_WaitModeReady(int timeout_ms, std::function<bool()> still_needed) {
    if (still_needed && !still_needed()) {
        return false;
    }
    BluetoothAudio_RequestModeInit();
    const int64_t deadline = esp_timer_get_time() + int64_t(timeout_ms > 0 ? timeout_ms : 0) * 1000;
    while (!BluetoothAudio_ModeReady()) {
        if (still_needed && !still_needed()) {
            return false;
        }
        if (!s_worker.load() || s_completed_epoch.load() == s_power_epoch.load() || esp_timer_get_time() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        BluetoothAudio_RequestModeInit();
    }
    return !still_needed || still_needed();
}

bool BluetoothAudio_EnsureStarted() {
    AudioCodec* codec = BluetoothAudio_GetCodec();
    if (codec == nullptr) {
        return false;
    }
    if (!BluetoothAudio_ModeReady()) {
        BluetoothAudio_RequestModeInit();
        return false;
    }
    if (!s_codec_started) {
        codec->SetOutputVolume(80);
        s_codec_started = true;
    }
    codec->Start();
    return codec->HardwareReady();
}

bool BluetoothAudio_ModeReady() {
    return s_powered.load() && s_ready_epoch.load() == s_power_epoch.load();
}

BluetoothAudioState BluetoothAudio_GetState() {
    if (!s_powered.load()) {
        return BluetoothAudioState::NotReady;
    }
    const unsigned epoch = s_power_epoch.load();
    if (s_ready_epoch.load() == epoch) {
        return BluetoothAudioState::Ready;
    }
    if (s_completed_epoch.load() == epoch) {
        return BluetoothAudioState::Failed;
    }
    return s_requested.load() ? BluetoothAudioState::Initializing : BluetoothAudioState::NotReady;
}

static esp_err_t SendQuery(const char* command, char* clear_reply = nullptr) {
    auto& uart = SimpleUart::getInstance();
    std::unique_lock<std::recursive_timed_mutex> transaction(uart.commandMutex(), std::try_to_lock);
    if (!transaction.owns_lock()) {
        return ESP_ERR_TIMEOUT;
    }
    if (!s_powered.load() || !uart.isInitialized()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (clear_reply) {
        std::lock_guard<std::mutex> lock(s_reply_mutex);
        clear_reply[0] = '\0';
    }
    return uart.sendString(command) ? ESP_OK : ESP_FAIL;
}

esp_err_t BluetoothAudio_QueryVersion() {
    return SendQuery("AT+GVER=1\r\n", s_bt_version);
}

bool BluetoothAudio_SupportsLinkCommands() {
    char version[64];
    return BluetoothAudio_GetVersion(version, sizeof(version)) && VersionAtLeast(version, 14);
}

bool BluetoothAudio_GetVersion(char* version, size_t capacity) {
    if (version == nullptr || capacity == 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_reply_mutex);
    const size_t length = strlen(s_bt_version);
    if (length == 0 || length >= capacity) {
        version[0] = '\0';
        return false;
    }
    memcpy(version, s_bt_version, length + 1);
    return true;
}

#if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
int64_t BluetoothAudio_PollBattery(uint16_t& percent, uint16_t& voltage_mv) {
    const esp_err_t result = SendQuery("AT+GBAT=1\r\n");
    int64_t valid_until;
    {
        std::lock_guard<std::mutex> lock(s_reply_mutex);
        valid_until = s_battery_valid_until_us;
        const bool valid = valid_until && esp_timer_get_time() <= valid_until;
        percent = valid ? s_battery_percent : 0;
        voltage_mv = valid ? s_battery_mv : 0;
    }
    // 异步查询使用最近一次有效应答，串口忙或芯片休眠时不累计失败。
    static unsigned failures = 0;
    if (result == ESP_FAIL || (result == ESP_OK && !voltage_mv)) {
        if (++failures == 2 || failures % 60 == 0) {
            ESP_LOGW(TAG, "operation=GBAT stage=%s failures=%u", result == ESP_FAIL ? "send" : "no_valid_reply", failures);
        }
    } else {
        failures = 0;
    }
    return valid_until;
}
#endif

esp_err_t BluetoothAudio_SetPa(bool on) {
    return s_config.set_pa ? s_config.set_pa(on) : ESP_ERR_INVALID_STATE;
}

int BluetoothAudio_WriteSpk(const int16_t* data, int samples) {
    if (data == nullptr || samples <= 0 || !BluetoothAudio_EnsureStarted()) {
        return -1;
    }
    BluetoothAudio_SetPa(true);
    AudioCodec* codec = BluetoothAudio_GetCodec();
    std::vector<int16_t> buf(data, data + samples);
    codec->OutputData(buf);
    return samples;
}
