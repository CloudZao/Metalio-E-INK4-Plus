#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <new>
#include <string_view>
#include <cJSON.h>
#include <esp_log.h>
#include <esp_network.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <font_awesome.h>
#include "infra/tasks/task_create.h"
#include "sysmgmt/system_state.h"
#include "nt26_board.h"
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "board.h"
#include "config.h"
#include "infra/storage/settings.h"
#include "boards/common/audio/audio_codec.h"
#include "dual_network_board.h"
#include "ui/common/drawing/display.h"

#define TAG "Nt26Board"

static constexpr uint32_t kWaitNetworkConnected = (1 << 0);
static constexpr uint32_t kWaitNetworkFailed = (1 << 1);
static constexpr uint32_t kWaitNetworkAll = kWaitNetworkConnected | kWaitNetworkFailed;
static constexpr uint32_t kNetworkWaitTimeoutMs = 60 * 1000;
static constexpr uint32_t kCellularBootSettleMs = 1000;  // P14 上升沿后模组冷启动 settle（再 AT）
static constexpr uint32_t kCellularRecoverStack = 6144;
static constexpr int kRecoverWaitMs = 45000;

static bool Nt26HasIndicationLine(const std::string& response, std::string_view marker, bool exact = false) {
    size_t pos = 0;
    while (pos < response.size()) {
        const size_t end = response.find_first_of("\r\n", pos);
        const std::string_view line(response.data() + pos,
            (end == std::string::npos ? response.size() : end) - pos);
        if (exact ? line == marker : line.size() >= marker.size() && line.substr(0, marker.size()) == marker) {
            return true;
        }
        if (end == std::string::npos) {
            break;
        }
        pos = end + 1;
    }
    return false;
}

static int ParseSimSlot(const std::string& response) {
    constexpr std::string_view key = "\"SimSlot\"";
    size_t pos = response.find(key);
    if (pos == std::string::npos) {
        return -1;
    }
    pos = response.find_first_not_of(" \t", pos + key.size());
    if (pos == std::string::npos || response[pos] != ',') {
        return -1;
    }
    pos = response.find_first_not_of(" \t", pos + 1);
    if (pos == std::string::npos || (response[pos] != '0' && response[pos] != '1')) {
        return -1;
    }
    if (pos + 1 < response.size() && std::string_view(" \t\r\n,").find(response[pos + 1]) == std::string_view::npos) {
        return -1;
    }
    return response[pos] - '0';
}

static int ReadSimSlot(UartEthModem& modem, const std::atomic<bool>* cancelled, int64_t deadline_us = 0) {
    const int attempts = deadline_us ? 1 : 3;
    std::string response;
    esp_err_t error = ESP_ERR_TIMEOUT;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (cancelled && cancelled->load()) {
            return -1;
        }
        error = modem.SendAt("AT+ECSIMCFG?", response, 3000, deadline_us);
        if (error == ESP_OK) {
            const int slot = ParseSimSlot(response);
            if (slot >= 0 && response.find("ERROR") == std::string::npos) {
                return slot;
            }
            error = ESP_ERR_INVALID_RESPONSE;
        }
        if (attempt + 1 < attempts) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
    ESP_LOGW(TAG, "operation=sim stage=query result=failed code=%d", int(error));
    return -1;
}

static bool SendSimCommand(UartEthModem& modem, const char* command, uint32_t timeout_ms,
                           const char* stage, const std::atomic<bool>* cancelled) {
    constexpr int kAttempts = 3;
    std::string response;
    esp_err_t error = ESP_FAIL;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        if (cancelled && cancelled->load()) {
            return false;
        }
        response.clear();
        error = modem.SendAt(command, response, timeout_ms);
        if (error == ESP_OK && response.find("OK") != std::string::npos && response.find("ERROR") == std::string::npos) {
            return true;
        }
        if (error == ESP_ERR_INVALID_STATE) {
            break;
        }
        if (error == ESP_OK) {
            error = ESP_ERR_INVALID_RESPONSE;
        }
        if (attempt + 1 < kAttempts) {
            vTaskDelay(pdMS_TO_TICKS(150));
        }
    }
    ESP_LOGW(TAG, "operation=sim stage=%s result=failed code=%d", stage, int(error));
    return false;
}

static const char* SwitchAndVerifySim(UartEthModem& modem, int slot, const std::atomic<bool>* cancelled) {
    const char* error = nullptr;
    if (!SendSimCommand(modem, "AT+CFUN=0", 8000, "offline", cancelled)) {
        error = LangString_SETTINGS_TEST_CELL_CFUN0_FAIL;
    } else {
        vTaskDelay(pdMS_TO_TICKS(500));
        char command[32];
        std::snprintf(command, sizeof(command), "AT+ECSIMCFG=SimSlot,%d", slot);
        if (!SendSimCommand(modem, command, 3000, "select", cancelled)) {
            error = LangString_SETTINGS_TEST_CELL_SIM_SWITCH_FAIL;
        } else {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }

    // 关闭射频的应答可能丢失，失败和取消也必须尝试恢复。
    if (!SendSimCommand(modem, "AT+CFUN=1", 12000, "online", nullptr)) {
        return LangString_SETTINGS_TEST_CELL_CFUN1_FAIL;
    }
    if (cancelled && cancelled->load()) {
        return LangString_SETTINGS_TEST_CELL_CANCELLED;
    }
    if (error) {
        return error;
    }
    vTaskDelay(pdMS_TO_TICKS(2000));
    const int actual = ReadSimSlot(modem, cancelled);
    if (cancelled && cancelled->load()) {
        return LangString_SETTINGS_TEST_CELL_CANCELLED;
    }
    if (actual < 0) {
        return LangString_SIM_QUERY_FAILED;
    }
    if (actual != slot) {
        ESP_LOGW(TAG, "operation=sim stage=verify target=%d actual=%d", slot, actual);
        return LangString_SETTINGS_TEST_CELL_SLOT_FAIL;
    }
    return nullptr;
}

static void StopCellularBeforeRestart() {
    auto* board = &Board::GetInstance();
    if (auto* dual = dynamic_cast<DualNetworkBoard*>(board)) {
        board = &dual->GetCurrentBoard();
    }
    if (auto* cellular = dynamic_cast<Nt26Board*>(board)) {
        cellular->PreparePowerOff();
    }
}

void Nt26Board::SignalSampleTask(void* arg) {
    auto* self = static_cast<Nt26Board*>(arg);
    if (self->powered_.load() && self->IsNetworkReady() &&
        SystemState::GetInstance().Device() != kDeviceStateUpgrading) {
        self->GetSignalStrength();
    }
    self->signal_sample_us_.store(esp_timer_get_time());
    self->signal_busy_.store(false);
    vTaskDelete(nullptr);
}

std::string Nt26Board::GetBoardJson() try {
    const auto failed = []() {
        ESP_LOGE(TAG, "operation=board_snapshot stage=encode result=no_memory");
        return std::string{};
    };
    std::shared_ptr<UartEthModem> modem;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        modem = modem_;
    }
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_CreateObject(), cJSON_Delete);
    if (!root || !cJSON_AddStringToObject(root.get(), "type", BOARD_TYPE) ||
        !cJSON_AddStringToObject(root.get(), "name", BOARD_NAME)) {
        return failed();
    }
    if (modem) {
        if (!cJSON_AddStringToObject(root.get(), "revision", modem->GetModuleRevision().c_str()) ||
            !cJSON_AddStringToObject(root.get(), "carrier", modem->GetCarrierName().c_str()) ||
            !cJSON_AddStringToObject(root.get(), "csq", std::to_string(GetSignalStrength()).c_str()) ||
            !cJSON_AddStringToObject(root.get(), "imei", modem->GetImei().c_str()) ||
            !cJSON_AddStringToObject(root.get(), "iccid", modem->CachedIccid().c_str())) {
            return failed();
        }
        const auto cell = modem->GetCellInfo();
        auto* registration = cJSON_AddObjectToObject(root.get(), "cereg");
        if (!registration || !cJSON_AddNumberToObject(registration, "stat", cell.stat) ||
            (!cell.tac.empty() && !cJSON_AddStringToObject(registration, "tac", cell.tac.c_str())) ||
            (!cell.ci.empty() && !cJSON_AddStringToObject(registration, "ci", cell.ci.c_str())) ||
            (cell.act >= 0 && !cJSON_AddNumberToObject(registration, "AcT", cell.act))) {
            return failed();
        }
    } else if (!cJSON_AddStringToObject(root.get(), "status", "offline")) {
        return failed();
    }
    std::unique_ptr<char, decltype(&cJSON_free)> encoded(cJSON_PrintUnformatted(root.get()), cJSON_free);
    if (!encoded) {
        return failed();
    }
    return std::string(encoded.get());
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=board_snapshot stage=allocate result=no_memory");
    return {};
}

void Nt26Board::OnNetworkEvent(NetworkEvent event, const std::string& data, uint32_t expected_epoch) {
    // Only modem callbacks take this lock; synchronous startup calls already hold it.
    std::unique_lock<std::mutex> epoch_lock(lifecycle_mu_, std::defer_lock);
    if (expected_epoch != 0) {
        epoch_lock.lock();
        if (!powered_.load() || expected_epoch != lifecycle_epoch_.load()) {
            return;
        }
    }
    network_busy_.store(event == NetworkEvent::ModemDetecting || event == NetworkEvent::Connecting);
    if (event == NetworkEvent::Connected) {
        network_ready_.store(true, std::memory_order_release);
    } else if (event == NetworkEvent::Disconnected || event == NetworkEvent::ModemErrorTimeout ||
               event == NetworkEvent::ModemErrorNoSim || event == NetworkEvent::ModemErrorRegDenied ||
               event == NetworkEvent::ModemErrorInitFailed) {
        network_ready_.store(false, std::memory_order_release);
    }
    if (epoch_lock.owns_lock()) {
        epoch_lock.unlock();
    }
    if (network_event_callback_) {
        network_event_callback_(event, data);
    }
}

void Nt26Board::TearDownModem() {
    std::shared_ptr<UartEthModem> doomed;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        network_ready_.store(false, std::memory_order_release);
        network_busy_.store(false, std::memory_order_release);
        cached_csq_.store(99, std::memory_order_relaxed);
        lifecycle_epoch_.fetch_add(1, std::memory_order_acq_rel);
        // 唤醒 WaitBits；event group 仍由等待方释放，避免 UAF
        if (network_wait_event_) {
            xEventGroupSetBits(network_wait_event_, kWaitNetworkFailed);
        }
        doomed = std::move(modem_);
    }
    // Stop 在锁外：汇合 modem 任务时回调只 SignalWaitBits，不会与本锁死锁
    if (doomed) {
        ESP_LOGI(TAG, "Stopping cellular session");
        std::lock_guard<std::mutex> operation_lock(modem_operation_mu_);
        doomed->Stop();
    }
}

void Nt26Board::SignalWaitBits(uint32_t bits) {
    std::lock_guard<std::mutex> lock(lifecycle_mu_);
    if (network_wait_event_) {
        xEventGroupSetBits(network_wait_event_, bits);
    }
}

bool Nt26Board::StartOrRestartModem(int timeout_ms, bool resume) {
    // 整段单飞：EnsureNetworkReady 与 P14 上升沿恢复不得并行 TearDown 彼此
    const int budget_ms = timeout_ms > 0 ? timeout_ms : kNetworkWaitTimeoutMs;
    const int64_t deadline_us = esp_timer_get_time() + int64_t(budget_ms) * 1000;
    std::unique_lock<std::timed_mutex> start_lock(start_mu_, std::defer_lock);
    if (!start_lock.try_lock_for(std::chrono::milliseconds(budget_ms))) {
        return IsNetworkReady();
    }

    if (!powered_.load(std::memory_order_acquire) || !user_enabled_.load()) {
        return false;
    }
    if (!resume && policy_paused_.load()) {
        return false;
    }
    policy_paused_.store(false);
    const int64_t settle_us =
        int64_t(kCellularBootSettleMs) * 1000 - (esp_timer_get_time() - power_restored_us_.load());
    if (settle_us > 0) {
        const int64_t available = deadline_us - esp_timer_get_time();
        if (available <= 0) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS((std::min(settle_us, available) + 999) / 1000));
        if (esp_timer_get_time() >= deadline_us) {
            return false;
        }
    }
    if (!powered_.load(std::memory_order_acquire)) {
        return false;
    }
    if (IsNetworkReady()) {
        return true;
    }

    bool existing = false;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        existing = modem_ != nullptr;
    }
    if (existing && (!retry_needed_.load() || esp_timer_get_time() - last_start_us_.load() < 5000000)) {
        while (powered_.load() && !IsNetworkReady() && !retry_needed_.load() && esp_timer_get_time() < deadline_us) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        return IsNetworkReady();
    }
    TearDownModem();
    retry_needed_.store(false);
    last_start_us_.store(esp_timer_get_time());

    EventGroupHandle_t wait_eg = nullptr;
    uint32_t my_epoch = 0;
    std::shared_ptr<UartEthModem> started;

    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);

        if (network_ready_.load(std::memory_order_acquire) && modem_ && modem_->IsInitialized()) {
            return true;
        }

        if (!powered_.load(std::memory_order_acquire)) {
            return false;
        }
        my_epoch = lifecycle_epoch_.load(std::memory_order_acquire);
        OnNetworkEvent(NetworkEvent::ModemDetecting);

        started = std::make_shared<UartEthModem>(ModemConfig());
        started->SetNetworkEventCallback(
            [this, my_epoch](UartEthModem::UartEthModemEvent event, const std::string& detail) {
                if (!powered_.load(std::memory_order_acquire) ||
                    my_epoch != lifecycle_epoch_.load(std::memory_order_acquire)) {
                    return;
                }
                if (detail.empty()) {
                    ESP_LOGI(TAG, "Modem event: %s", UartEthModem::GetNetworkEventName(event));
                } else {
                    ESP_LOGI(TAG, "Modem event: %s (%s)", UartEthModem::GetNetworkEventName(event), detail.c_str());
                }
                switch (event) {
                    case UartEthModem::UartEthModemEvent::Connected:
                        OnNetworkEvent(NetworkEvent::Connected, "", my_epoch);
                        SignalWaitBits(kWaitNetworkConnected);
                        break;
                    case UartEthModem::UartEthModemEvent::Disconnected:
                        OnNetworkEvent(NetworkEvent::Disconnected, "", my_epoch);
                        break;
                    case UartEthModem::UartEthModemEvent::ErrorNoSim:
                        SignalWaitBits(kWaitNetworkFailed);
                        OnNetworkEvent(NetworkEvent::ModemErrorNoSim, "", my_epoch);
                        break;
                    case UartEthModem::UartEthModemEvent::ErrorRegistrationDenied:
                        SignalWaitBits(kWaitNetworkFailed);
                        OnNetworkEvent(NetworkEvent::ModemErrorRegDenied, "", my_epoch);
                        break;
                    case UartEthModem::UartEthModemEvent::Connecting:
                        OnNetworkEvent(NetworkEvent::Connecting, "", my_epoch);
                        break;
                    case UartEthModem::UartEthModemEvent::ErrorInitFailed:
                        retry_needed_.store(true);
                        SignalWaitBits(kWaitNetworkFailed);
                        OnNetworkEvent(NetworkEvent::ModemErrorInitFailed, detail, my_epoch);
                        break;
                }
            });
        started->SetUrcCallback([this, my_epoch](const std::string& urc) {
            if (powered_.load(std::memory_order_acquire) &&
                my_epoch == lifecycle_epoch_.load(std::memory_order_acquire)) {
                if (Nt26HasIndicationLine(urc, "+CMTI:")) {
                    if (auto callback = sms_urc_callback_.load(std::memory_order_acquire)) {
                        callback(urc);
                    }
                }
                if (Nt26HasIndicationLine(urc, "RING", true) || Nt26HasIndicationLine(urc, "+CLIP:") ||
                    Nt26HasIndicationLine(urc, "NO CARRIER", true)) {
                    if (auto callback = voice_urc_callback_.load(std::memory_order_acquire)) {
                        callback(urc);
                    }
                }
            }
        });
        wait_eg = xEventGroupCreate();
        if (!wait_eg) {
            ESP_LOGE(TAG, "Failed to create network wait event group");
            OnNetworkEvent(NetworkEvent::ModemErrorInitFailed);
            return false;
        }
        network_wait_event_ = wait_eg;
        modem_ = started;
    }

    // Serialize resource creation with power-off; Stop must not race Start.
    esp_err_t start_result;
    {
        std::lock_guard<std::mutex> operation_lock(modem_operation_mu_);
        start_result = powered_.load(std::memory_order_acquire) ? started->Start() : ESP_ERR_INVALID_STATE;
    }
    if (start_result != ESP_OK) {
        {
            std::lock_guard<std::mutex> lock(lifecycle_mu_);
            if (network_wait_event_ == wait_eg) {
                network_wait_event_ = nullptr;
            }
            if (modem_ == started) {
                modem_.reset();
            }
        }
        vEventGroupDelete(wait_eg);
        OnNetworkEvent(NetworkEvent::ModemErrorInitFailed);
        return false;
    }

    ESP_LOGI(TAG, "Waiting for network ready (timeout=%d ms)...", timeout_ms);
    const int wait_ms = std::max(1, int((deadline_us - esp_timer_get_time()) / 1000));
    EventBits_t bits = xEventGroupWaitBits(wait_eg, kWaitNetworkAll, pdFALSE, pdFALSE, pdMS_TO_TICKS(wait_ms));

    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        if (network_wait_event_ == wait_eg) {
            network_wait_event_ = nullptr;
        }
    }
    vEventGroupDelete(wait_eg);

    if (my_epoch != lifecycle_epoch_.load(std::memory_order_acquire)) {
        ESP_LOGW(TAG, "StartOrRestart aborted (P14 / newer lifecycle)");
        return false;
    }

    if (bits & kWaitNetworkConnected) {
        ESP_LOGI(TAG, "Network ready");
        return true;
    }

    ESP_LOGW(TAG, "Network wait failed or timed out (bits=0x%lx)", (unsigned long)bits);
    return false;
}

void Nt26Board::CellularRecoverTask(void* arg) {
    auto* self = static_cast<Nt26Board*>(arg);

    if (!self->powered_.load(std::memory_order_acquire)) {
        ESP_LOGI(TAG, "Cellular recovery skipped (rail off again)");
        self->recover_busy_.store(false, std::memory_order_release);
        vTaskDelete(nullptr);
        return;
    }

    if (!self->IsUserEnabled()) {
        self->recover_busy_.store(false, std::memory_order_release);
        vTaskDelete(nullptr);
        return;
    }
    if (self->IsNetworkReady()) {
        ESP_LOGI(TAG, "Cellular recovery skipped (already ready)");
        self->recover_busy_.store(false, std::memory_order_release);
        vTaskDelete(nullptr);
        return;
    }

    ESP_LOGI(TAG, "Restoring cellular network");
    try {
        if (self->StartOrRestartModem(kRecoverWaitMs, false)) {
            ESP_LOGI(TAG, "Cellular network restored");
        }
    } catch (const std::bad_alloc&) {
        self->OnNetworkEvent(NetworkEvent::ModemErrorInitFailed);
        ESP_LOGE(TAG, "operation=cell_recovery result=no_memory");
    }

    if (auto* display = Board::GetInstance().GetDisplay()) {
        display->UpdateStatusBar(true);
    }

    self->recover_busy_.store(false, std::memory_order_release);
    vTaskDelete(nullptr);
}

Nt26Board::Nt26Board(gpio_num_t tx_pin, gpio_num_t rx_pin, gpio_num_t dtr_pin, gpio_num_t ri_pin)
    : tx_pin_(tx_pin), rx_pin_(rx_pin), dtr_pin_(dtr_pin), ri_pin_(ri_pin) {
    Settings settings("network");
    user_enabled_.store(settings.GetInt("cell_enabled", 1) != 0);
    ESP_ERROR_CHECK(esp_register_shutdown_handler(StopCellularBeforeRestart));
    // 勿用 ESP_INTR_FLAG_IRAM：OTA/NVS 写 Flash 时 Cache 关闭，若 GPIO ISR 仍跑
    // 会踩 Flash 映射区（Cache error）。无 IRAM 标志时驱动会在 Cache off 窗口屏蔽本 ISR。
    gpio_install_isr_service(0);
    esp_event_loop_create_default();
    esp_netif_init();
}

Nt26Board::~Nt26Board() {
    esp_unregister_shutdown_handler(StopCellularBeforeRestart);
    powered_.store(false);
    TearDownModem();
    while (signal_busy_.load()) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

std::string Nt26Board::GetBoardType() {
    return "nt26";
}

void Nt26Board::StartNetwork() {
    if (!IsUserEnabled()) {
        return;
    }
    StartOrRestartModem(static_cast<int>(kNetworkWaitTimeoutMs));
}

bool Nt26Board::EnsureNetworkReady(int timeout_ms) {
    if (!user_enabled_.load()) {
        return false;
    }
    if (IsNetworkReady()) {
        return true;
    }
    if (!powered_.load(std::memory_order_acquire)) {
        return false;
    }
    return StartOrRestartModem(timeout_ms);
}

const char* Nt26Board::GetNetworkErrorText(const char* fallback) {
    return IsUserEnabled() ? fallback : LangString_CELLULAR_DISABLED;
}

bool Nt26Board::IsNetworkReady() {
    // 仅看 network_ready_：TearDown 先清标志再 reset modem_，避免无锁读 modem_ UAF
    return network_ready_.load(std::memory_order_acquire);
}

void Nt26Board::SetNetworkEventCallback(NetworkEventCallback callback) {
    network_event_callback_ = std::move(callback);
}

NetworkInterface* Nt26Board::GetNetwork() {
    static EspNetwork network;
    return &network;
}

NetworkStatus Nt26Board::GetNetworkStatus() {
    if (!powered_.load() || !IsUserEnabled() || policy_paused_.load()) {
        return {NetworkKind::Cellular, NetworkPhase::Disabled, -1};
    }
    if (network_busy_.load()) {
        return {NetworkKind::Cellular, NetworkPhase::Connecting, -1};
    }
    if (!IsNetworkReady()) {
        return {NetworkKind::Cellular, NetworkPhase::Idle, -1};
    }
    if (esp_timer_get_time() - signal_sample_us_.load() >= 5000000) {
        bool expected = false;
        if (signal_busy_.compare_exchange_strong(expected, true)) {
            if (FirmwareCreateTask(SignalSampleTask, "cell_csq", 4096, this, 3, nullptr, tskNO_AFFINITY, 0) != pdPASS) {
                signal_busy_.store(false);
                signal_sample_us_.store(esp_timer_get_time());
                ESP_LOGW(TAG, "operation=sample_signal stage=create_task result=no_memory");
            }
        }
    }
    return {NetworkKind::Cellular, NetworkPhase::Ready, cached_csq_.load(std::memory_order_relaxed)};
}

std::string Nt26Board::GetDeviceStatusJson() try {
    std::shared_ptr<UartEthModem> modem;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        modem = modem_;
    }
    if (!modem) {
        return EncodeDeviceStatusJson("cellular", nullptr, nullptr, nullptr, false);
    }
    const std::string carrier = modem->GetCarrierName();
    const int csq = modem->GetSignalStrength();
    const char* signal = nullptr;
    if (csq == 99 || csq == -1) {
        signal = "unknown";
    } else if (csq >= 0 && csq <= 14) {
        signal = "weak";
    } else if (csq >= 15 && csq <= 24) {
        signal = "medium";
    } else if (csq >= 25 && csq <= 31) {
        signal = "strong";
    }
    return EncodeDeviceStatusJson("cellular", "carrier", carrier.c_str(), signal, false);
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=device_status stage=allocate result=no_memory");
    return {};
}

int Nt26Board::GetSignalStrength() {
    std::shared_ptr<UartEthModem> modem;
    uint32_t epoch;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        modem = modem_;
        epoch = lifecycle_epoch_.load();
    }
    if (!modem) {
        return 99;
    }
    const int csq = modem->GetSignalStrength();
    if (epoch != lifecycle_epoch_.load() || !powered_.load()) {
        return 99;
    }
    cached_csq_.store(csq, std::memory_order_relaxed);
    signal_sample_us_.store(esp_timer_get_time());
    return csq;
}

std::string Nt26Board::GetIccid() {
    std::shared_ptr<UartEthModem> modem;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        modem = modem_;
    }
    if (!modem || !powered_.load()) {
        return {};
    }
    return modem->CachedIccid();
}

void Nt26Board::PreparePowerOff() {
    ESP_LOGI(TAG, "PreparePowerOff: stop cellular before P14 down");
    powered_.store(false, std::memory_order_release);
    TearDownModem();
    // 立即刷信号图标，避免状态栏仍显示旧 CSQ 直到下一秒 clock
    if (auto* display = Board::GetInstance().GetDisplay()) {
        display->UpdateStatusBar(true);
    }
}

void Nt26Board::OnPowerRestored() {
    power_restored_us_.store(esp_timer_get_time());
    powered_.store(true, std::memory_order_release);
}

void Nt26Board::RecoverAfterPowerOnAsync() {
    if (!powered_.load(std::memory_order_acquire) || !IsUserEnabled()) {
        return;
    }
    policy_paused_.store(false);
    bool expected = false;
    if (!recover_busy_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        ESP_LOGD(TAG, "Cellular recovery already pending");
        return;
    }
    if (IsNetworkReady()) {
        recover_busy_.store(false, std::memory_order_release);
        return;
    }
    if (FirmwareCreateTask(&Nt26Board::CellularRecoverTask, "cell_recover", kCellularRecoverStack, this, 5, nullptr, tskNO_AFFINITY, 0) !=
        pdPASS) {
        recover_busy_.store(false, std::memory_order_release);
        ESP_LOGE(TAG, "operation=cell_recovery stage=create_task result=failed");
    }
}

bool Nt26Board::IsModemReady() {
    std::lock_guard<std::mutex> lock(lifecycle_mu_);
    return powered_.load() && user_enabled_.load() && modem_ && modem_->IsInitialized();
}

int Nt26Board::QuerySimSlot(const std::atomic<bool>* cancelled, int64_t deadline_us) {
    std::shared_ptr<UartEthModem> modem;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        modem = modem_;
    }
    return modem ? ReadSimSlot(*modem, cancelled, deadline_us) : -1;
}

const char* Nt26Board::ApplySimSlot(int slot, SimSlotMode mode, const std::atomic<bool>* cancelled) {
    std::unique_lock<std::timed_mutex> start_lock(start_mu_, std::defer_lock);
    if (mode == SimSlotMode::Temporary) {
        start_lock.lock();
    } else if (!start_lock.try_lock() || recover_busy_.load()) {
        ESP_LOGW(TAG, "operation=sim stage=prepare result=network_busy");
        return LangString_SETTINGS_TEST_CELL_MODEM_NOT_READY;
    }
    if (!IsUserEnabled()) {
        return LangString_CELLULAR_DISABLED;
    }
    if (slot != 0 && slot != 1) {
        return LangString_SETTINGS_TEST_CELL_SLOT_FAIL;
    }
    const bool paused = mode == SimSlotMode::Reconnect && policy_paused_.load() && powered_.load();
    if (!paused && !IsModemReady()) {
        ESP_LOGW(TAG, "operation=sim stage=prepare result=modem_not_ready");
        return LangString_SETTINGS_TEST_CELL_MODEM_NOT_READY;
    }
    if (cancelled && cancelled->load()) {
        return LangString_SETTINGS_TEST_CELL_CANCELLED;
    }
    if (mode == SimSlotMode::Reconnect) {
        // 屏蔽旧卡的注册回调，避免切卡时继续对外报告已联网。
        {
            std::lock_guard<std::mutex> lock(lifecycle_mu_);
            lifecycle_epoch_.fetch_add(1);
        }
        OnNetworkEvent(NetworkEvent::Disconnected);
    }
    const char* error;
    try {
        if (paused) {
            // 仅建立控制通道，避免在旧卡上等待网络注册。
            UartEthModem control(ModemConfig());
            const auto status = control.Detect();
            if (status != ESP_OK) {
                ESP_LOGW(TAG, "operation=sim stage=detect code=%d", int(status));
                error = LangString_SETTINGS_TEST_CELL_MODEM_NOT_READY;
            } else {
                error = SwitchAndVerifySim(control, slot, cancelled);
            }
        } else {
            std::shared_ptr<UartEthModem> modem;
            {
                std::lock_guard<std::mutex> lock(lifecycle_mu_);
                modem = modem_;
            }
            error = modem ? SwitchAndVerifySim(*modem, slot, cancelled) : LangString_SETTINGS_TEST_CELL_MODEM_NOT_READY;
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=sim stage=switch result=no_memory");
        error = LangString_COMMON_MEMORY_RETRY;
    }
    if (mode == SimSlotMode::Reconnect) {
        // 重新初始化会恢复射频、读取新卡 ICCID，并在注册后重建数据通道。
        TearDownModem();
        start_lock.unlock();
        RecoverAfterPowerOnAsync();
    }
    return error;
}

UartEthModem::Config Nt26Board::ModemConfig() const {
    return {.uart_num = NT26_UART_PORT, .baud_rate = 2000000, .tx_pin = tx_pin_,
            .rx_pin = rx_pin_, .mrdy_pin = dtr_pin_, .srdy_pin = ri_pin_};
}

esp_err_t Nt26Board::DisableRadioLocked() {
    TearDownModem();
    if (!powered_.load()) {
        return ESP_OK;
    }
    UartEthModem control(ModemConfig());
    const auto error = control.DisableRadio();
    retry_needed_.store(true);
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "operation=cell_radio stage=offline code=%d", int(error));
    }
    return error;
}

void Nt26Board::SetVoiceUrcCallback(void (*callback)(const std::string&)) {
    voice_urc_callback_.store(callback, std::memory_order_release);
}

esp_err_t Nt26Board::PauseNetwork() {
    std::lock_guard<std::timed_mutex> start_lock(start_mu_);
    if (!user_enabled_.load() || policy_paused_.load()) {
        return ESP_OK;
    }
    const auto error = DisableRadioLocked();
    if (error == ESP_OK) {
        policy_paused_.store(true);
        OnNetworkEvent(NetworkEvent::Disconnected);
        ESP_LOGI(TAG, "Cellular paused by power policy");
    }
    return error;
}

esp_err_t Nt26Board::SetUserEnabled(bool enabled) {
    std::lock_guard<std::timed_mutex> start_lock(start_mu_);
    if (enabled == user_enabled_.load()) {
        return ESP_OK;
    }
    if (!enabled && powered_.load() && !policy_paused_.load()) {
        const auto error = DisableRadioLocked();
        if (error != ESP_OK) {
            return error;
        }
    }
    Settings settings("network", true);
    if (!settings.SetInt("cell_enabled", enabled ? 1 : 0) || !settings.Commit()) {
        retry_needed_.store(true);
        ESP_LOGE(TAG, "operation=cell_switch stage=save result=failed");
        return ESP_FAIL;
    }
    user_enabled_.store(enabled);
    retry_needed_.store(true);
    if (!enabled) {
        OnNetworkEvent(NetworkEvent::Disconnected);
    }
    ESP_LOGI(TAG, "Cellular user switch enabled=%d", int(enabled));
    return ESP_OK;
}

esp_err_t Nt26Board::SendAtCommand(const std::string& cmd, std::string& response, uint32_t timeout_ms,
                                   bool bypass_init_check) {
    std::shared_ptr<UartEthModem> modem;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        modem = modem_;
        if (!modem) {
            ESP_LOGW(TAG, "SendAtCommand: modem 未实例化（WiFi 模式或 P14 已掉电）");
            return ESP_ERR_INVALID_STATE;
        }
        if (!bypass_init_check && !modem->IsInitialized()) {
            ESP_LOGW(TAG, "SendAtCommand: modem 尚未完成初始化");
            return ESP_ERR_INVALID_STATE;
        }
    }
    return modem->SendAt(cmd, response, timeout_ms);
}

esp_err_t Nt26Board::SendAtCommandCollectUntil(const std::string& cmd, std::string& response, uint32_t timeout_ms,
                                               const char* done_marker, bool bypass_init_check) {
    std::shared_ptr<UartEthModem> modem;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        modem = modem_;
        if (!modem) {
            ESP_LOGW(TAG, "SendAtCommandCollectUntil: modem 未实例化");
            return ESP_ERR_INVALID_STATE;
        }
        if (!bypass_init_check && !modem->IsInitialized()) {
            ESP_LOGW(TAG, "SendAtCommandCollectUntil: modem 尚未完成初始化");
            return ESP_ERR_INVALID_STATE;
        }
    }
    return modem->SendAtCollectUntil(cmd, response, timeout_ms, done_marker);
}

esp_err_t Nt26Board::SendAtCommandWithPayload(const std::string& cmd, const char* prompt, const uint8_t* payload,
                                              size_t payload_len, std::string& response, uint32_t timeout_ms,
                                              const char* done_marker, bool bypass_init_check) {
    std::shared_ptr<UartEthModem> modem;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mu_);
        modem = modem_;
        if (!modem) {
            ESP_LOGW(TAG, "SendAtCommandWithPayload: modem 未实例化");
            return ESP_ERR_INVALID_STATE;
        }
        if (!bypass_init_check && !modem->IsInitialized()) {
            ESP_LOGW(TAG, "SendAtCommandWithPayload: modem 尚未完成初始化");
            return ESP_ERR_INVALID_STATE;
        }
    }
    return modem->SendAtWithPayload(cmd, prompt, payload, payload_len, response, timeout_ms, done_marker);
}

void Nt26Board::SetSmsUrcCallback(void (*callback)(const std::string&)) {
    sms_urc_callback_.store(callback, std::memory_order_release);
}
