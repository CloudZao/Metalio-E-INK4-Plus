#include <cstdio>
#include <mutex>
#include <new>
#include <string>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <wifi_station.h>
#include "network_settings.h"
#include "wifi_setup.h"
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "assets/lang_network.h"
#include "assets/lang_screen.h"
#include "boards/common/board/dual_network_board.h"
#include "boards/common/board/nt26_board.h"
#include "boards/common/board/wifi_board.h"
#include "business/transfer/ap_transfer.h"
#include "config.h"
#include "infra/storage/settings.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "NetworkSettings";
static std::mutex s_mutex;
static std::weak_ptr<NetworkSettingsResult> s_request;
static constexpr int kDefaultSimSlot = BOARD_CELLULAR_HAS_EXTERNAL_SIM ? 0 : -1;
static std::atomic<int> s_sim_slot{kDefaultSimSlot};
static std::atomic<NetworkSwitchState> s_wifi_state{NetworkSwitchState::kIdle};
static std::atomic<bool> s_modem_busy{false};
static std::atomic<NetworkSwitchState> s_cell_state{NetworkSwitchState::kIdle};

NetworkModemSession::NetworkModemSession() : acquired_(!s_modem_busy.exchange(true, std::memory_order_acq_rel)) {}

NetworkModemSession::~NetworkModemSession() {
    if (acquired_) {
        s_modem_busy.store(false, std::memory_order_release);
    }
}

static Nt26Board* SimBoard() {
    auto& board = Board::GetInstance();
    auto* dual = dynamic_cast<DualNetworkBoard*>(&board);
    return dynamic_cast<Nt26Board*>(dual ? &dual->GetCurrentBoard() : &board);
}

bool NetworkSettingsSupportsCellular() {
    auto* dual = dynamic_cast<DualNetworkBoard*>(&Board::GetInstance());
    return dual ? dual->HasCellularHardware() : SimBoard() != nullptr;
}

bool NetworkCellularIsEnabled() {
    auto* board = SimBoard();
    return board && board->IsUserEnabled();
}

NetworkSwitchState NetworkCellularGetSwitchState() {
    return s_cell_state.load();
}

static bool BeginNetworkSwitch(std::atomic<NetworkSwitchState>& state, bool enabled) {
    auto current = state.load();
    const auto target = enabled ? NetworkSwitchState::kEnabling : NetworkSwitchState::kDisabling;
    return !NetworkSwitchBusy(current) && state.compare_exchange_strong(current, target);
}

void NetworkCellularToggle() try {
    auto* board = SimBoard();
    if (!board) {
        return;
    }
    const bool enabled = !board->IsUserEnabled();
    if (!BeginNetworkSwitch(s_cell_state, enabled)) {
        return;
    }
    if (TaskExecutor::Schedule([board, enabled] {
        esp_err_t error = ESP_ERR_INVALID_STATE;
        {
            PowerNeedHold hold(enabled ? PowerNeed::OtaDownload : PowerNeed::StandbyInhibit);
            NetworkModemSession session;
            if (session) {
                try {
                    error = board->SetUserEnabled(enabled);
                } catch (const std::bad_alloc&) {
                    error = ESP_ERR_NO_MEM;
                }
                if (board->IsUserEnabled()) {
                    board->RecoverAfterPowerOnAsync();
                }
            }
        }
        s_cell_state.store(error == ESP_OK ? NetworkSwitchState::kIdle : NetworkSwitchState::kFailed);
        if (error != ESP_OK) {
            ESP_LOGW(TAG, "operation=cell_switch result=failed code=%d", int(error));
        }
    }, TaskDomain::Network)) {
        return;
    }
    s_cell_state.store(NetworkSwitchState::kFailed);
    ESP_LOGE(TAG, "operation=cell_switch stage=submit result=failed");
} catch (const std::bad_alloc&) {
    s_cell_state.store(NetworkSwitchState::kFailed);
    ESP_LOGE(TAG, "operation=cell_switch result=no_memory");
}

static bool SaveSimSlot(int slot) {
    Settings settings("network", true);
    return settings.SetInt("sim_slot", slot) && settings.Commit();
}

bool NetworkSettingsResult::Pending() const {
    return !completed.load(std::memory_order_acquire) &&
           (!query_deadline_us || esp_timer_get_time() < query_deadline_us);
}

static void QuerySim(NetworkSettingsResult& result) {
    const int saved = Settings("network").GetInt("sim_slot", kDefaultSimSlot);
    const int initial = BOARD_CELLULAR_HAS_EXTERNAL_SIM && saved == 1 ? 1 : kDefaultSimSlot;
    s_sim_slot.store(initial, std::memory_order_release);
    auto* board = SimBoard();
    if (!board || !board->IsModemReady() || !result.Pending()) {
        result.ok = true;
        return;
    }
    NetworkModemSession modem;
    if (!modem) {
        result.ok = true;
        return;
    }
    const int slot = board->QuerySimSlot(nullptr, result.query_deadline_us);
    if (slot < 0 || !result.Pending()) {
        std::snprintf(result.error, sizeof(result.error), "%s", LangString_SIM_QUERY_FAILED);
        return;
    }
    s_sim_slot.store(slot, std::memory_order_release);
    if (!BOARD_CELLULAR_HAS_EXTERNAL_SIM && slot != BOARD_CELLULAR_INTERNAL_SIM_SLOT) {
        ESP_LOGW(TAG, "operation=query_sim slot=%d result=unsupported", slot);
        std::snprintf(result.error, sizeof(result.error), "%s", LangString_SETTINGS_TEST_CELL_SLOT_FAIL);
        return;
    }
    result.ok = slot == saved || SaveSimSlot(slot);
    if (!result.ok) {
        ESP_LOGE(TAG, "operation=query_sim stage=save result=failed");
        std::snprintf(result.error, sizeof(result.error), "%s", LangString_COMMON_SAVE_FAILED);
    }
}

static void SwitchSim(NetworkSettingsResult& result) {
    auto* board = SimBoard();
    if (!board) {
        std::snprintf(result.error, sizeof(result.error), "%s", LangString_SETTINGS_NET_NO_4G);
        return;
    }
    ESP_LOGI(TAG, "operation=switch_sim target=%d", result.target_slot);
    const char* error = board->ApplySimSlot(result.target_slot, Nt26Board::SimSlotMode::Reconnect);
    if (error) {
        std::snprintf(result.error, sizeof(result.error), "%s", error);
        return;
    }
    s_sim_slot.store(result.target_slot, std::memory_order_release);
    result.ok = SaveSimSlot(result.target_slot);
    if (!result.ok) {
        ESP_LOGE(TAG, "operation=switch_sim stage=save result=failed");
        std::snprintf(result.error, sizeof(result.error), "%s", LangString_COMMON_SAVE_FAILED);
        return;
    }
    ESP_LOGI(TAG, "operation=switch_sim slot=%d result=confirmed", result.target_slot);
}

static NetworkSettingsRequest SubmitNetworkSettings(NetworkSettingsOperation operation, int slot, NetworkType type) try {
    std::lock_guard<std::mutex> lock(s_mutex);
    const auto current = s_request.lock();
    if (current && current->Pending()) {
        return {};
    }
    auto result = std::make_shared<NetworkSettingsResult>();
    result->operation = operation;
    result->target_type = type;
    result->target_slot = slot;
    if (operation == NetworkSettingsOperation::QuerySim) {
        result->query_deadline_us = esp_timer_get_time() + 3000000;
    }
    if (!TaskExecutor::Schedule([result] {
        try {
            if (result->operation == NetworkSettingsOperation::QuerySim) {
                QuerySim(*result);
            } else {
                NetworkModemSession modem;
                if (!modem) {
                    ESP_LOGW(TAG, "operation=settings stage=acquire result=modem_busy");
                    std::snprintf(result->error, sizeof(result->error), "%s", LangString_SETTINGS_TEST_CELL_WAIT_RESOURCE);
                } else if (result->operation == NetworkSettingsOperation::SwitchSim) {
                    PowerNeedHold hold(PowerNeed::OtaDownload);
                    SwitchSim(*result);
                } else {
                    PowerNeedHold hold(PowerNeed::StandbyInhibit);
                    auto* board = dynamic_cast<DualNetworkBoard*>(&Board::GetInstance());
                    result->ok = board && board->SwitchToNetworkType(result->target_type);
                    if (!result->ok) {
                        std::snprintf(result->error, sizeof(result->error), "%s", LangString_COMMON_SAVE_FAILED);
                    }
                }
            }
        } catch (const std::bad_alloc&) {
            std::snprintf(result->error, sizeof(result->error), "%s", LangString_COMMON_MEMORY_RETRY);
            ESP_LOGE(TAG, "operation=settings stage=execute result=no_memory");
        }
        result->completed.store(true, std::memory_order_release);
    }, TaskDomain::Network)) {
        ESP_LOGE(TAG, "operation=settings stage=submit result=failed");
        return {};
    }
    s_request = result;
    return result;
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=settings stage=submit result=no_memory");
    return {};
}

NetworkType NetworkSettingsCurrentType() {
    auto* dual = dynamic_cast<DualNetworkBoard*>(&Board::GetInstance());
    return dual ? dual->GetNetworkType() : SimBoard() ? NetworkType::CELLULAR : NetworkType::WIFI;
}

bool NetworkSettingsSupportsSim() {
    return SimBoard() != nullptr;
}

int NetworkSettingsSimSlot() {
    return s_sim_slot.load(std::memory_order_acquire);
}

NetworkSettingsRequest NetworkSettingsQuerySim() {
    return SubmitNetworkSettings(NetworkSettingsOperation::QuerySim, 0, NetworkType::WIFI);
}

NetworkSettingsRequest NetworkSettingsSwitchSim(int slot) {
    const bool supported = slot == BOARD_CELLULAR_INTERNAL_SIM_SLOT || (BOARD_CELLULAR_HAS_EXTERNAL_SIM && slot == 0);
    return supported ? SubmitNetworkSettings(NetworkSettingsOperation::SwitchSim, slot, NetworkType::CELLULAR)
                     : NetworkSettingsRequest{};
}

NetworkSettingsRequest NetworkSettingsSwitchType(NetworkType type) {
    return type == NetworkType::WIFI || type == NetworkType::CELLULAR
               ? SubmitNetworkSettings(NetworkSettingsOperation::SwitchNetwork, 0, type) : NetworkSettingsRequest{};
}

NetworkSettingsRequest NetworkSettingsCurrent() {
    std::lock_guard<std::mutex> lock(s_mutex);
    const auto result = s_request.lock();
    return result && result->Pending() ? result : NetworkSettingsRequest{};
}

std::shared_ptr<const NetworkSignalResult> NetworkSettingsSampleSignal(bool cellular_only) try {
    auto result = std::make_shared<NetworkSignalResult>();
    if (!TaskExecutor::Schedule([result, cellular_only] {
        try {
            auto* board = SimBoard();
            if (board && board->IsUserEnabled()) {
                NetworkModemSession modem;
                if (modem) {
                    const auto iccid = board->GetIccid();
                    std::snprintf(result->iccid, sizeof(result->iccid), "%s", iccid.c_str());
                    result->strength = board->GetSignalStrength();
                    result->kind = result->strength < 0 || result->strength == 99
                                       ? NetworkSignalKind::CellUnknown : NetworkSignalKind::CellSignal;
                } else {
                    result->kind = NetworkSignalKind::CellUnavailable;
                }
            } else if (board || cellular_only) {
                result->kind = NetworkSignalKind::CellUnavailable;
            } else if (dynamic_cast<WifiBoard*>(&Board::GetInstance()) ||
                       dynamic_cast<DualNetworkBoard*>(&Board::GetInstance())) {
                auto& wifi = WifiStation::GetInstance();
                if (!wifi.IsConnected()) {
                    result->kind = NetworkSignalKind::WifiDisconnected;
                } else {
                    wifi_ap_record_t ap{};
                    if (wifi.TryGetApInfo(ap)) {
                        result->kind = NetworkSignalKind::WifiSignal;
                        result->strength = ap.rssi;
                    } else {
                        result->kind = NetworkSignalKind::WifiReadFailed;
                    }
                }
            }
        } catch (const std::bad_alloc&) {
            ESP_LOGW(TAG, "operation=sample_signal result=no_memory");
        }
        result->completed.store(true, std::memory_order_release);
    }, TaskDomain::Network)) {
        return {};
    }
    return result;
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "operation=sample_signal stage=submit result=no_memory");
    return {};
}

NetworkSwitchState NetworkWifiGetSwitchState() {
    return s_wifi_state.load(std::memory_order_acquire);
}

void NetworkWifiToggle() try {
    if (NetworkSettingsCurrentType() != NetworkType::WIFI) {
        return;
    }
    const bool enabled = !WifiStation::GetInstance().IsUserEnabled();
    if (!BeginNetworkSwitch(s_wifi_state, enabled)) {
        return;
    }
    if (TaskExecutor::Schedule([enabled] {
        esp_err_t error = ESP_FAIL;
        {
            PowerNeedHold hold(PowerNeed::OtaDownload);
            try {
                WifiSetupCloseCurrent(false);
                const auto deadline = esp_timer_get_time() + 30000000;
                while (!WifiSetupIsClosed() && esp_timer_get_time() < deadline) {
                    vTaskDelay(pdMS_TO_TICKS(20));
                }
                error = WifiSetupIsClosed() ? WifiStation::GetInstance().SetUserEnabled(enabled) : ESP_ERR_TIMEOUT;
                if (WifiStation::GetInstance().IsUserEnabled() == enabled) {
                    SettingsNotifyCommitted("wifi", "user_enabled");
                }
                if (error == ESP_OK && !enabled) {
                    ApTransferStop(false);
                }
                PowerPolicy::GetInstance().NotifyUserActivity();
                PowerPolicy::GetInstance().RequestReevaluate();
            } catch (const std::bad_alloc&) {
                error = ESP_ERR_NO_MEM;
            }
        }
        s_wifi_state.store(error == ESP_OK ? NetworkSwitchState::kIdle : NetworkSwitchState::kFailed,
                           std::memory_order_release);
        if (error != ESP_OK) {
            ESP_LOGW(TAG, "operation=wifi_switch result=failed error=%d", int(error));
        }
    }, TaskDomain::Network)) {
        return;
    }
    s_wifi_state.store(NetworkSwitchState::kFailed, std::memory_order_release);
} catch (const std::bad_alloc&) {
    s_wifi_state.store(NetworkSwitchState::kFailed, std::memory_order_release);
    ESP_LOGE(TAG, "operation=wifi_switch stage=submit result=no_memory");
}
