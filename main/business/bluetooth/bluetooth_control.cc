#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <strings.h>
#include <utility>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "bluetooth_control.h"
#include "bluetooth_devices_store.h"
#include "assets/lang_bluetooth.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/audio/bluetooth/simple_uart.hpp"
#include "boards/common/power/power_hw.h"
#include "boards/common/storage/sd_access.h"
#include "infra/storage/sd_paths.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "BluetoothControl";
static std::atomic<BtMode> s_mode{BtMode::kMode1};
static int64_t s_connect_deadline_us = 0;
static std::atomic<bool> s_busy{false};
static std::atomic<bool> s_view_active{false};
static bool s_sco_up = false;
static uint32_t s_voice_clients = 0;
static std::condition_variable s_reply;
static uint32_t s_fact_revision = 0;
static std::atomic<int64_t> s_receive_until_us{0};
static std::mutex s_mutex;
static BluetoothControlSnapshot s_snapshot{1};
static std::string s_rx_buffer;
static bool s_rx_overflow_reported = false;
static BtDevice s_target;
static bool audio_power_held = false;

static void SetStatusLocked(const char* text) {
    std::snprintf(s_snapshot.status, sizeof(s_snapshot.status), "%s", text ? text : "");
    ++s_snapshot.status_revision;
    ++s_snapshot.revision;
}

static void SetStatus(const char* text) {
    std::lock_guard<std::mutex> lock(s_mutex);
    SetStatusLocked(text);
}

static void SetAudioPowerLocked(bool enabled) {
    if (audio_power_held == enabled) {
        return;
    }
    if (enabled) {
        PowerPolicy::GetInstance().Acquire(PowerNeed::BtAudio);
    } else {
        PowerPolicy::GetInstance().Release(PowerNeed::BtAudio);
    }
    audio_power_held = enabled;
}

static void ResetLinkLocked() {
    s_snapshot.connection = ConnState::kIdle;
    s_sco_up = false;
    s_voice_clients = 0;
    SetAudioPowerLocked(s_mode == BtMode::kMode3);
    s_reply.notify_all();
}

void BluetoothLeaveControlPage() {
    s_view_active.store(false);
}

static void QueueDevicesLocked(BtDeviceAction action, BtDevice device, unsigned generation) try {
    if (!TaskExecutor::Schedule([action, device, generation] {
        std::vector<BtDevice> devices;
        bool ok = false;
        try {
            ok = BluetoothUpdateDevices(action, device, generation, devices);
        } catch (const std::bad_alloc&) {
            ESP_LOGE(TAG, "operation=devices result=no_memory");
        }
        std::lock_guard<std::mutex> lock(s_mutex);
        if (generation != SdAccessMountGeneration()) {
            return;
        }
        if (!ok) {
            SetStatusLocked(LangString_BT_DEVICES_SAVE_FAILED);
            return;
        }
        if (action == BtDeviceAction::Remove && s_snapshot.connection == ConnState::kIdle &&
            strcasecmp(s_target.address, device.address) == 0) {
            s_target = {};
        }
        s_snapshot.saved = std::move(devices);
        ++s_snapshot.saved_revision;
        ++s_snapshot.revision;
    }, TaskDomain::Storage)) {
        ESP_LOGE(TAG, "operation=devices stage=submit result=rejected");
        SetStatusLocked(LangString_COMMON_MEMORY_RETRY);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=devices stage=submit result=no_memory");
    SetStatusLocked(LangString_COMMON_MEMORY_RETRY);
}

void BluetoothLoadDevices() {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_snapshot.saved.clear();
    ++s_snapshot.saved_revision;
    ++s_snapshot.revision;
    QueueDevicesLocked(BtDeviceAction::Load, {}, SdAccessMountGeneration());
}

static void Bluetooth_trim_line(std::string& line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
        line.pop_back();
    }
    size_t start = 0;
    while (start < line.size() && line[start] == ' ') {
        ++start;
    }
    if (start > 0) {
        line = line.substr(start);
    }
}

static bool ParseDevice(const std::string& line, BtDevice& device) {
    if (line.rfind("AT+BT:", 0) != 0) {
        return false;
    }
    const char* address = line.c_str() + 6;
    if (std::strspn(address, "0123456789abcdefABCDEF") < kAddrHexLen) {
        return false;
    }
    std::memcpy(device.address, address, kAddrHexLen);
    const char* name = address + kAddrHexLen;
    std::memcpy(device.name, name, SdUtf8PrefixLength(name, sizeof(device.name) - 1));
    return true;
}

static bool Send(const char* command, const char* stage) {
    if (!SimpleUart::getInstance().isInitialized()) {
        ESP_LOGW(TAG, "operation=command stage=%s result=uart_unavailable", stage);
        SetStatus(LangString_BT_UART_NOT_INIT);
        return false;
    }
    if (SimpleUart::getInstance().sendString(command)) {
        return true;
    }
    ESP_LOGW(TAG, "operation=command stage=%s result=send_failed", stage);
    SetStatus(LangString_BT_COMMAND_FAILED);
    return false;
}

static bool ApplyMode(BtMode mode) {
    auto& uart = SimpleUart::getInstance();
    std::lock_guard<std::recursive_timed_mutex> transaction(uart.commandMutex());
    const char* before = nullptr;
    const char* command = nullptr;
    const char* status = nullptr;
    switch (mode) {
        case BtMode::kMode1:
            before = "AT+RX=2\r\n";
            command = "AT+MODE=1\r\n";
            status = LangString_BT_SWITCH_MODE1;
            break;
        case BtMode::kMode2:
            before = "AT+TX=1\r\n";
            command = "AT+MODE=2\r\n";
            status = LangString_BT_SWITCH_MODE2;
            break;
        case BtMode::kMode3:
            before = "AT+RX=1\r\n";
            command = "AT+MODE=3\r\n";
            status = LangString_BT_SWITCH_MODE3;
            break;
        case BtMode::kMode5:
            command = "AT+MODE=5\r\n";
            status = LangString_BT_SWITCH_MODE5;
            break;
        default:
            return false;
    }
    if (mode == BtMode::kMode3) {
        std::lock_guard<std::mutex> lock(s_mutex);
        SetAudioPowerLocked(true);
    }
    SetStatus(status);
    const bool sent = !before || Send(before, "prepare_mode");
    if (sent && before) {
        vTaskDelay(pdMS_TO_TICKS(700));
    }
    if (sent && Send(command, "set_mode")) {
        return true;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    SetAudioPowerLocked(s_mode == BtMode::kMode3 || s_voice_clients != 0);
    return false;
}

template <typename Command>
static bool SubmitCommand(Command command, TaskDomain domain = TaskDomain::Network) try {
    if (s_busy.exchange(true, std::memory_order_acq_rel)) {
        SetStatus(LangString_BT_BUSY);
        return false;
    }
    if (TaskExecutor::Schedule([command = std::move(command)] {
        struct BusyGuard {
            ~BusyGuard() {
                s_receive_until_us.store(esp_timer_get_time() + 3000000);
                s_busy.store(false, std::memory_order_release);
                std::lock_guard<std::mutex> lock(s_mutex);
                ++s_snapshot.revision;
            }
        } guard;
        PowerNeedHold hold(PowerNeed::StandbyInhibit);
        try {
            command();
        } catch (const std::bad_alloc&) {
            SetStatus(LangString_COMMON_MEMORY_RETRY);
            ESP_LOGE(TAG, "operation=command stage=execute result=no_memory");
        }
    }, domain)) {
        return true;
    }
    s_busy.store(false, std::memory_order_release);
    SetStatus(LangString_COMMON_MEMORY_RETRY);
    ESP_LOGW(TAG, "operation=command stage=submit result=rejected");
    return false;
} catch (const std::bad_alloc&) {
    s_busy.store(false, std::memory_order_release);
    SetStatus(LangString_COMMON_MEMORY_RETRY);
    ESP_LOGE(TAG, "operation=command stage=submit result=no_memory");
    return false;
}

bool Bluetooth_send_hid_shortcut(const char* shortcut) try {
    if (!shortcut || std::strlen(shortcut) > 32 || std::strpbrk(shortcut, "\r\n")) {
        return false;
    }
    const bool releasing = strcmp(shortcut, "ALT,UP") == 0 || strcmp(shortcut, "RELEASE") == 0;
    // 释放指令不得被模式切换或复位的忙标记拦截。
    if (!releasing) {
        if (s_busy.load(std::memory_order_acquire)) {
            return false;
        }
        if (s_mode != BtMode::kMode5) {
            SetStatus(LangString_BT_HID_NEED_MODE5);
            return false;
        }
    }
    auto& uart = SimpleUart::getInstance();
    if (!uart.isInitialized()) {
        SetStatus(LangString_BT_UART_NOT_INIT);
        return false;
    }
    // 仅由固定按钮传入键名及按下、释放动作。
    const std::string command = std::string("AT+SHORTCUT=") + shortcut + "\r";
    SetStatus(LangString_BT_HID_WAITING);
    if (!uart.sendString(command)) {
        SetStatus(LangString_BT_HID_SEND_FAILED);
        ESP_LOGW(TAG, "HID shortcut TX failed");
        return false;
    }
    return true;
} catch (const std::bad_alloc&) {
    SetStatus(LangString_COMMON_MEMORY_RETRY);
    ESP_LOGE(TAG, "operation=shortcut stage=allocate result=no_memory");
    return false;
}

bool Bluetooth_query_name() {
    return Send("AT+GLBN=1\r\n", "query_name");
}

static void ConfirmModeLocked(BtMode mode, const char* status) {
    if (s_mode.exchange(mode) != mode || mode != BtMode::kMode2) {
        s_snapshot.scanning = false;
        ResetLinkLocked();
    }
    SetStatusLocked(status);
}

static void ApplyVoicePath(uint32_t bit, bool need_mic);

static void HandleLineLocked(const std::string& raw_line) {
    std::string line = raw_line;
    Bluetooth_trim_line(line);
    if (line.empty()) {
        return;
    }

    if (line == "AT+SHORTCUT=OK") {
        SetStatusLocked(LangString_BT_HID_SUBMITTED);
        return;
    }
    if (line == "AT+SHORTCUT=ERR") {
        SetStatusLocked(LangString_BT_HID_INVALID);
        return;
    }
    if (line == "AT+SHORTCUT=DISCONNECTED") {
        SetStatusLocked(LangString_BT_HID_DISCONNECTED);
        return;
    }

    constexpr const char* kNamePrefix = "AT+LOCAL_NAME=";
    if (line.rfind(kNamePrefix, 0) == 0) {
        const std::string name = line.substr(strlen(kNamePrefix));
        // 改名响应可能回显整个设置命令；重启后的查询结果才是名称。
        if (!name.empty() && name.size() <= 63 && name.rfind("AT+SLBN=", 0) != 0 &&
            name.find_first_of("\r\n") == std::string::npos) {
            std::snprintf(s_snapshot.name, sizeof(s_snapshot.name), "%s", name.c_str());
            ++s_snapshot.revision;
        }
        return;
    }

    BtDevice dev{};
    if (s_mode == BtMode::kMode2 && ParseDevice(line, dev)) {
        auto& devices = s_snapshot.devices;
        const auto found = std::find_if(devices.begin(), devices.end(), [&](const auto& item) {
            return strcasecmp(item.address, dev.address) == 0;
        });
        if (found != devices.end()) {
            if (std::strcmp(found->name, dev.name) == 0) {
                return;
            }
            *found = dev;
        } else if (devices.size() < 64) {
            devices.push_back(dev);
        } else {
            return;
        }
        ++s_snapshot.devices_revision;
        ++s_snapshot.revision;
        return;
    }
    if (line.rfind("AT+", 0) == 0) {
        return;
    }
    if (line == "SET MODE 1") {
        ConfirmModeLocked(BtMode::kMode1, LangString_BT_MODE1_SET);
        return;
    }
    if (line == "SET MODE 2") {
        ConfirmModeLocked(BtMode::kMode2, LangString_BT_MODE2_SET);
        return;
    }
    if (line == "SET MODE 3") {
        ConfirmModeLocked(BtMode::kMode3, LangString_BT_MODE3_SET);
        return;
    }
    if (line == "SET MODE 5") {
        ConfirmModeLocked(BtMode::kMode5, LangString_BT_MODE5_SET);
        return;
    }
    if (s_mode != BtMode::kMode2) {
        return;
    }
    if (line == "INQUIRING START") {
        s_snapshot.scanning = true;
        SetStatusLocked(LangString_BT_SCANNING);
        return;
    }
    if (line == "INQ COMPLETE") {
        s_snapshot.scanning = false;
        ++s_snapshot.devices_revision;
        char status[64];
        snprintf(status, sizeof(status), LangString_BT_SCAN_DONE_FMT, static_cast<int>(s_snapshot.devices.size()));
        SetStatusLocked(status);
        return;
    }

    if (line == "FACT SUCCESS") {
        ++s_fact_revision;
        s_target = {};
        ResetLinkLocked();
        SetStatusLocked(LangString_SETTINGS_NOT_CONNECTED);
    } else if (line == "REMOTE DISCON" || line == "DISCONNECTED" || line == "DISCONNECT") {
        ResetLinkLocked();
        SetStatusLocked(LangString_SETTINGS_NOT_CONNECTED);
    } else if (line == "CONNECT SUCCESS" && s_snapshot.connection == ConnState::kConnecting) {
        s_snapshot.connection = ConnState::kConnected;
        SetStatusLocked(LangString_BT_CONNECT_OK);
        QueueDevicesLocked(BtDeviceAction::Remember, s_target, SdAccessMountGeneration());
    } else if (line == "CONNECT TIMEOUT" && s_snapshot.connection == ConnState::kConnecting) {
        ResetLinkLocked();
        SetStatusLocked(LangString_BT_CONNECT_TIMEOUT);
    } else if (s_snapshot.connection == ConnState::kConnected && (line == "SETUP SCO" || line == "DISC SCO")) {
        s_sco_up = line == "SETUP SCO";
        if (s_sco_up && !s_voice_clients) {
            // 延迟清理不释放新会话的麦克风占用。
            if (!TaskExecutor::Schedule([] { ApplyVoicePath(0, false); },
                                        TaskDomain::Audio)) {
                ESP_LOGW(TAG, "operation=late_sco stage=submit result=rejected");
            }
        } else if (!s_sco_up) {
            s_voice_clients = 0;
            SetAudioPowerLocked(false);
        }
        SetStatusLocked(s_sco_up ? LangString_BT_CALL_MODE_SCO : LangString_BT_MUSIC_MODE_SCO);
        s_reply.notify_all();
    }
}

static void OnUartData(const std::vector<uint8_t>& data) {
    if (data.empty() || (!s_view_active && !s_busy && s_mode != BtMode::kMode2 &&
                         esp_timer_get_time() >= s_receive_until_us.load())) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_rx_buffer.size() + data.size() > 2048) {
            s_rx_buffer.clear();
            if (!s_rx_overflow_reported) {
                s_rx_overflow_reported = true;
                ESP_LOGW(TAG, "operation=receive result=discard_overflow");
            }
            return;
        }
        s_rx_buffer.append(data.begin(), data.end());
        size_t consumed = 0;
        for (;;) {
            const auto end = s_rx_buffer.find('\n', consumed);
            if (end == std::string::npos) {
                break;
            }
            HandleLineLocked(s_rx_buffer.substr(consumed, end - consumed));
            consumed = end + 1;
        }
        s_rx_buffer.erase(0, consumed);
    }
}

void BluetoothStartControl() {
    const bool active = s_view_active.exchange(true);
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_rx_overflow_reported = false;
        if (!active && !s_busy.load() && s_mode != BtMode::kMode2) {
            s_rx_buffer.clear();
        }
    }
    SimpleUart::getInstance().registerCallback(OnUartData);
}

bool BluetoothReadControl(BluetoothControlSnapshot& snapshot) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_snapshot.connection == ConnState::kConnecting && esp_timer_get_time() >= s_connect_deadline_us) {
        ESP_LOGW(TAG, "operation=connect result=no_reply");
        ResetLinkLocked();
        SetStatusLocked(LangString_BT_CONNECT_TIMEOUT);
    }
    if (snapshot.revision == s_snapshot.revision) {
        return false;
    }
    if (snapshot.devices_revision != s_snapshot.devices_revision) {
        snapshot.devices = s_snapshot.devices;
    }
    if (snapshot.saved_revision != s_snapshot.saved_revision) {
        snapshot.saved = s_snapshot.saved;
        snapshot.saved_revision = s_snapshot.saved_revision;
    }
    snapshot.devices_revision = s_snapshot.devices_revision;
    snapshot.status_revision = s_snapshot.status_revision;
    std::memcpy(snapshot.status, s_snapshot.status, sizeof(snapshot.status));
    std::memcpy(snapshot.name, s_snapshot.name, sizeof(snapshot.name));
    std::memcpy(snapshot.last_address, s_target.address, sizeof(snapshot.last_address));
    snapshot.connection = s_snapshot.connection;
    snapshot.scanning = s_snapshot.scanning;
    snapshot.revision = s_snapshot.revision;
    return true;
}

BtMode BluetoothCurrentMode() { return s_mode.load(std::memory_order_acquire); }
bool BluetoothCommandsBusy() { return s_busy.load(std::memory_order_acquire); }

bool Bluetooth_send_mode_command(BtMode mode) {
    if (mode != BtMode::kMode1 && mode != BtMode::kMode2 && mode != BtMode::kMode3 && mode != BtMode::kMode5) {
        return false;
    }
    return SubmitCommand([mode] { ApplyMode(mode); });
}

bool BluetoothScanDevices() {
    if (BluetoothCurrentMode() != BtMode::kMode2) {
        SetStatus(LangString_BT_NEED_MODE2);
        return false;
    }
    return SubmitCommand([] {
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_snapshot.scanning = true;
            s_snapshot.devices.clear();
            ++s_snapshot.devices_revision;
        }
        SetStatus(LangString_BT_SCAN_START);
        if (!Send("AT+INQUIRING\r\n", "scan")) {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_snapshot.scanning = false;
            ++s_snapshot.devices_revision;
            ++s_snapshot.revision;
        }
    });
}

static bool EndLink(bool forget) {
    if (!BluetoothAudio_SupportsLinkCommands()) {
        SetStatus(LangString_BT_LINK_VERSION);
        return false;
    }
    std::unique_lock<std::mutex> lock(s_mutex);
    const auto revision = s_fact_revision;
    for (int attempt = 0; attempt < (forget ? 1 : 2); ++attempt) {
        lock.unlock();
        if (!Send(forget ? "AT+FACT=1\r\n" : "AT+DISCONNECT=1\r\n", forget ? "forget" : "disconnect")) {
            return false;
        }
        lock.lock();
        if (s_reply.wait_for(lock, std::chrono::seconds(2), [&] {
                return s_mode != BtMode::kMode2 ||
                       (forget ? s_fact_revision != revision : s_snapshot.connection == ConnState::kIdle);
            })) {
            return s_mode == BtMode::kMode2;
        }
    }
    ESP_LOGW(TAG, "operation=end_link forget=%d result=timeout", int(forget));
    SetStatusLocked(LangString_BT_COMMAND_FAILED);
    return false;
}

static void Connect(const BtDevice& device) {
    char command[32];
    std::snprintf(command, sizeof(command), "AT+CONNECT=%s\r\n", device.address);
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_mode != BtMode::kMode2) {
            return;
        }
        s_target = device;
        s_connect_deadline_us = esp_timer_get_time() + 30000000;
        s_snapshot.connection = ConnState::kConnecting;
        SetStatusLocked(LangString_BT_CONNECTING);
    }
    if (!Send(command, "connect")) {
        std::lock_guard<std::mutex> lock(s_mutex);
        ResetLinkLocked();
        ++s_snapshot.revision;
    }
}

void BluetoothConnectDevice(const BtDevice& device) {
    if (device.address[kAddrHexLen] || std::strspn(device.address, "0123456789ABCDEFabcdef") != kAddrHexLen) {
        SetStatus(LangString_BT_COMMAND_FAILED);
        return;
    }
    SubmitCommand([device] {
        bool disconnect;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_mode != BtMode::kMode2 || s_snapshot.connection == ConnState::kConnecting) {
                SetStatusLocked(LangString_BT_BUSY);
                return;
            }
            disconnect = s_snapshot.connection == ConnState::kConnected;
            if (disconnect && strcasecmp(s_target.address, device.address) == 0) {
                SetStatusLocked(LangString_QUICK_CONNECTED);
                return;
            }
        }
        if (!disconnect || EndLink(false)) {
            Connect(device);
        }
    }, TaskDomain::NetworkIo);
}

void BluetoothForgetDevice(const BtDevice& device) {
    const unsigned generation = SdAccessMountGeneration();
    SubmitCommand([device, generation] {
        std::unique_lock<std::mutex> lock(s_mutex);
        if (s_mode != BtMode::kMode2 || s_snapshot.connection == ConnState::kConnecting) {
            SetStatusLocked(LangString_BT_BUSY);
            return;
        }
        // FACT 无地址参数，仅允许清除当前连接的配对。
        if (s_snapshot.connection == ConnState::kConnected && strcasecmp(s_target.address, device.address) == 0) {
            lock.unlock();
            if (!EndLink(true)) {
                return;
            }
            lock.lock();
        }
        QueueDevicesLocked(BtDeviceAction::Remove, device, generation);
    }, TaskDomain::NetworkIo);
}

static void ApplyVoicePath(uint32_t bit, bool need_mic) {
    static std::mutex voice_mutex;
    std::lock_guard<std::mutex> serial(voice_mutex);
    std::unique_lock<std::mutex> lock(s_mutex);
    if (s_mode != BtMode::kMode2 || s_snapshot.connection != ConnState::kConnected) {
        return;
    }
    if (need_mic) {
        s_voice_clients |= bit;
    } else {
        s_voice_clients &= ~bit;
    }
    const bool requested = s_voice_clients != 0;
    SetAudioPowerLocked(requested);
    if (requested == s_sco_up || (!need_mic && requested)) {
        return;
    }
    lock.unlock();
    if (need_mic && Send("AT+PP=1\r\n", "audio_prepare")) {
        vTaskDelay(pdMS_TO_TICKS(200));
        lock.lock();
        if (!s_voice_clients) {
            return;
        }
        lock.unlock();
        if (Send("AT+BTSCO=1\r\n", "sco_start")) {
            lock.lock();
            if (s_reply.wait_for(lock, std::chrono::milliseconds(800), [] {
                    return s_sco_up || !s_voice_clients;
                })) {
                return;
            }
            ESP_LOGW(TAG, "operation=sco_start result=timeout");
            lock.unlock();
        }
    }
    lock.lock();
    s_voice_clients = 0;
    SetAudioPowerLocked(s_mode == BtMode::kMode3);
    if (s_mode != BtMode::kMode2 || s_snapshot.connection != ConnState::kConnected) {
        return;
    }
    lock.unlock();
    if (Send("AT+BTSCO=0\r\n", "sco_stop")) {
        vTaskDelay(pdMS_TO_TICKS(200));
        lock.lock();
        if (s_sco_up && !s_reply.wait_for(lock, std::chrono::milliseconds(800), [] { return !s_sco_up; })) {
            ESP_LOGW(TAG, "operation=sco_stop result=timeout");
        }
        if (s_mode == BtMode::kMode2 && s_snapshot.connection == ConnState::kConnected) {
            lock.unlock();
            Send("AT+PP=1\r\n", "audio_resume");
        }
    }
}

void BluetoothRequestVoicePath(AudioClient client, bool need_mic) {
    ApplyVoicePath(static_cast<uint32_t>(client), need_mic);
}

bool BluetoothResetModule(std::function<bool()> ready) try {
    return SubmitCommand([ready = std::move(ready)] {
        PowerNeedHold reset(PowerNeed::PeripheralReset);
        if (!ready || !ready()) {
            SetStatus(LangString_BT_PWR_RESET_FAILED);
            return;
        }
        const auto mode = BluetoothCurrentMode() == BtMode::kNone ? BtMode::kMode1 : BluetoothCurrentMode();
        BtDevice device;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            device = s_target;
            s_mode = BtMode::kNone;
            s_snapshot.scanning = false;
            ResetLinkLocked();
        }
        const auto error = power_hw_bt_power_reset();
        if (error != ESP_OK || !SimpleUart::getInstance().isInitialized()) {
            ESP_LOGE(TAG, "operation=reset result=failed error=%d", int(error));
            SetStatus(LangString_BT_PWR_RESET_FAILED);
            return;
        }
        SetStatus(LangString_BT_PWR_RESET_RECONNECT);
        vTaskDelay(pdMS_TO_TICKS(500));
        if (!ApplyMode(mode)) {
            SetStatus(LangString_BT_PWR_RESET_FAILED);
            return;
        }
        s_mode.store(mode);
        if (mode == BtMode::kMode2 && device.address[0]) {
            vTaskDelay(pdMS_TO_TICKS(500));
            Connect(device);
        } else {
            SetStatus(LangString_BT_PWR_RESET_OK);
        }
    });
} catch (const std::bad_alloc&) {
    SetStatus(LangString_COMMON_MEMORY_RETRY);
    ESP_LOGE(TAG, "operation=reset stage=submit result=no_memory");
    return false;
}
