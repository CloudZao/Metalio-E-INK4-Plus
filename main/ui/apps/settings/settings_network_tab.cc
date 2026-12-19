#include <atomic>
#include <cstdio>
#include <optional>
#include <utility>
#include <esp_log.h>
#include <wifi_station.h>
#include "ui/apps/settings/settings_network_tab.h"
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "assets/lang_network.h"
#include "assets/lang_screen.h"
#include "boards/common/board/dual_network_board.h"
#include "business/network/network_settings.h"
#include "config.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/power/power_lifecycle.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_network_signal.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/widgets/screen_common.h"

static constexpr int kSimSlotExternal = 0;
static constexpr int kSimSlotInternal = BOARD_CELLULAR_INTERNAL_SIM_SLOT;

struct SettingsNetworkTabUi {
    lv_obj_t* power_btn = nullptr;  // 与快捷面板共用的当前页面网络开关
    bool cellular_page = false;    // 当前页面为蜂窝网络设置
    int power_state = -1;          // 已绘制的任务状态、网络模式与开关状态组合
    lv_obj_t* sim_ext_btn = nullptr;
    lv_obj_t* sim_int_btn = nullptr;
    lv_obj_t* confirm_dialog = nullptr;
};

static SettingsNetworkTabUi s_ui;
static UiPageLifecycle s_page;
static NetworkSettingsRequest s_request;
static uint32_t s_power_update_ms = 0;

static UiPageLifecycle s_connection_page;
static std::optional<PowerNeedHold> s_connection_hold;
static std::atomic<bool> s_connection_active{false};
static std::atomic<bool> s_retry_queued{false};

static bool NeedsReconnect() {
    auto& board = Board::GetInstance();
    if (NetworkSettingsCurrent() || board.IsNetworkReady() || board.IsWifiConfigMode()) {
        return false;
    }
    if (SettingsNetworkTab_IsCellular()) {
        return NetworkCellularIsEnabled() && !NetworkSwitchBusy(NetworkCellularGetSwitchState());
    }
    auto& wifi = WifiStation::GetInstance();
    return wifi.IsUserEnabled() && !NetworkSwitchBusy(NetworkWifiGetSwitchState()) &&
           !wifi.IsLinkInProgress();
}

static void RetryConnection() {
    if (!NeedsReconnect() || s_retry_queued.exchange(true)) {
        return;
    }
    const auto generation = s_connection_page.Generation();
    if (!TaskExecutor::Schedule([generation] {
            // 网络任务串行执行，出队即释放排队标志，异常退出也不阻塞下次重试。
            s_retry_queued = false;
            if (!s_connection_active || !s_connection_page.IsCurrent(generation) || !NeedsReconnect()) {
                return;
            }
            if (SettingsNetworkTab_IsCellular()) {
                PowerLifecycleResumeCellular();
            } else {
                Board::GetInstance().EnsureNetworkReady(500);
            }
        }, TaskDomain::Network)) {
        s_retry_queued = false;
        ESP_LOGW("SettingsNetwork", "Reconnect scheduling failed");
    }
}

static void ReleaseConnection() {
    s_connection_active = false;
    s_connection_hold.reset();
}

static void KeepConnection() {
    if (!s_connection_hold) {
        s_connection_hold.emplace(PowerNeed::ForegroundNetwork);
    }
    s_connection_active = true;
    RetryConnection();
}

static void OnConnectionPower(UiPagePowerEvent event) {
    if (event == UiPagePowerEvent::PauseViews) {
        ReleaseConnection();
    } else if (event == UiPagePowerEvent::ResumeViews) {
        KeepConnection();
    }
}

static void RefreshNetworkPower() {
    if (!s_ui.power_btn) {
        return;
    }
    const auto phase = s_ui.cellular_page ? NetworkCellularGetSwitchState() : NetworkWifiGetSwitchState();
    const bool changing_mode = s_request && s_request->operation == NetworkSettingsOperation::SwitchNetwork;
    const bool cellular = changing_mode ? s_request->target_type == NetworkType::CELLULAR : SettingsNetworkTab_IsCellular();
    const bool selected = s_ui.cellular_page == cellular;
    const bool enabled = selected && (changing_mode || (s_ui.cellular_page ? NetworkCellularIsEnabled()
                                                                         : WifiStation::GetInstance().IsUserEnabled()));
    const bool busy = changing_mode || (!s_ui.cellular_page && (NetworkSwitchBusy(phase) || s_request));
    const int state = static_cast<int>(phase) * 8 + selected * 4 + enabled * 2 + busy;
    if (state == s_ui.power_state) {
        return;
    }
    s_ui.power_state = state;
    lv_obj_set_state(s_ui.power_btn, LV_STATE_CHECKED, enabled);
    lv_obj_set_state(s_ui.power_btn, LV_STATE_DISABLED, busy);
    for (auto* button : {s_ui.sim_ext_btn, s_ui.sim_int_btn}) {
        if (button) {
            lv_obj_set_state(button, LV_STATE_DISABLED, busy);
        }
    }
    if (phase == NetworkSwitchState::kFailed) {
        ScreenShowToast(LangString_QUICK_FAILED);
    }
}

static void RefreshNetworkOptions() {
    const int slot = NetworkSettingsSimSlot();
    SettingsSetListRowCurrent(s_ui.sim_ext_btn, slot == kSimSlotExternal);
    SettingsSetListRowCurrent(s_ui.sim_int_btn, slot == kSimSlotInternal);
    RefreshNetworkPower();
}

static void ConfirmNetworkSwitch(NetworkType target) {
    if (s_ui.confirm_dialog != nullptr) {
        return;
    }
    char message[192];
    std::snprintf(message, sizeof(message), LangString_NETWORK_SWITCH_CONFIRM_FMT,
                  target == NetworkType::CELLULAR ? LangString_COMMON_CELLULAR_4G : LangString_COMMON_WIFI);
    ScreenDialogAction actions[] = {
        {LangString_COMMON_CANCEL, {}},
        {LangString_NETWORK_SWITCH_CONFIRM, [target] {
            if (s_request || NetworkSettingsCurrentType() == target) {
                RefreshNetworkPower();
                return;
            }
            s_request = NetworkSettingsSwitchType(target);
            if (!s_request) {
                ScreenShowToast(LangString_COMMON_SAVE_FAILED);
            }
            RefreshNetworkPower();
        }}
    };
    s_ui.confirm_dialog = ScreenShowChoiceDialog(lv_obj_get_screen(s_ui.power_btn), message, actions, 2);
    if (s_ui.confirm_dialog) {
        lv_obj_null_on_delete(&s_ui.confirm_dialog);
    }
}

static void OnNetworkPowerClicked(lv_event_t*) {
    // LVGL 已翻转开关，未提交的操作需还原当前状态。
    s_ui.power_state = -1;
    if (s_ui.cellular_page ? ScreenShowCellularBusy() : s_request != nullptr) {
        RefreshNetworkPower();
        return;
    }
    if (s_ui.cellular_page != SettingsNetworkTab_IsCellular()) {
        ConfirmNetworkSwitch(s_ui.cellular_page ? NetworkType::CELLULAR : NetworkType::WIFI);
    } else if (s_ui.cellular_page) {
        NetworkCellularToggle();
    } else {
        NetworkWifiToggle();
    }
    RefreshNetworkPower();
}

static void ScheduleSimSlotQuery() {
    s_request = NetworkSettingsCurrent();
    if (!s_request) {
        s_request = NetworkSettingsQuerySim();
    }
    if (!s_request) {
        ScreenShowToast(LangString_SETTINGS_NET_SIM_TASK_FAIL);
    }
}

static void OnSimClicked(lv_event_t* event) {
    if (ScreenShowCellularBusy()) {
        return;
    }
    if (!NetworkSettingsSupportsSim()) {
        ScreenShowToast(LangString_SETTINGS_NET_NOT_4G);
        return;
    }
    if (!NetworkCellularIsEnabled()) {
        ScreenShowToast(LangString_CELLULAR_DISABLED);
        return;
    }
    const int target_slot = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    if (NetworkSettingsSimSlot() == target_slot) {
        return;
    }
    s_request = NetworkSettingsSwitchSim(target_slot);
    if (!s_request) {
        ScreenShowToast(LangString_SETTINGS_NET_SIM_TASK_FAIL);
        return;
    }
    ScreenShowSimToast(LangString_SETTINGS_NET_SWITCH_SIM_FMT, target_slot);
}

static void PollNetworkSettings() {
    const auto now = lv_tick_get();
    if (now - s_power_update_ms >= 500) {
        s_power_update_ms = now;
        RefreshNetworkPower();
    }
    if (!s_request || s_request->Pending()) {
        return;
    }
    // 板卡在重启后才改变活动网络，成功结果继续保持目标界面。
    if (s_request->operation == NetworkSettingsOperation::SwitchNetwork && s_request->ok) {
        return;
    }
    auto result = std::move(s_request);
    RefreshNetworkOptions();
    if (!result->completed.load(std::memory_order_acquire)) {
        ScreenShowToast(LangString_SIM_QUERY_FAILED);
    } else if (!result->ok) {
        ScreenShowToast(result->error);
    } else if (result->operation == NetworkSettingsOperation::SwitchSim) {
        ScreenShowSimToast(LangString_SETTINGS_NET_SWITCHED_FMT, result->target_slot);
    }
}

static void BuildSimSection(lv_obj_t* page) {
    auto* section = SettingsCreateSection(page, LangString_SETTINGS_NET_SIM_TITLE);
    auto* sim_list = SettingsCreateListGroup(section);
#if BOARD_CELLULAR_HAS_EXTERNAL_SIM
    s_ui.sim_ext_btn = SettingsCreateListRow(sim_list, LangString_SETTINGS_NET_SIM_EXT, "",
                                              OnSimClicked, kSimSlotExternal, false);
#endif
    s_ui.sim_int_btn = SettingsCreateListRow(sim_list, LangString_SETTINGS_NET_SIM_INT, "",
                                              OnSimClicked, kSimSlotInternal, false);
}

void SettingsNetworkTab_BuildWifi(lv_obj_t* page) {
    s_ui = {};
    s_request = NetworkSettingsCurrent();
    s_page.Bind(page, {PollNetworkSettings, nullptr, SettingsNetworkTab_Reset, 100}, true);
    s_ui.power_btn = SettingsCreateToggle(page, LangString_COMMON_WIFI, OnNetworkPowerClicked);
    RefreshNetworkPower();
}

void SettingsNetworkTab_Reset() {
    s_page.Unbind();
    s_request.reset();
    if (s_ui.confirm_dialog) {
        lv_obj_delete(s_ui.confirm_dialog);
    }
    s_ui = {};
}

std::string SettingsNetworkTab_Status(bool cellular) {
    if (cellular) {
        return NetworkCellularIsEnabled() && Board::GetInstance().IsNetworkReady()
                   ? LangString_QUICK_CONNECTED : LangString_SETTINGS_NOT_CONNECTED;
    }
    auto& wifi = WifiStation::GetInstance();
    auto ssid = wifi.IsConnected() ? wifi.GetSsid() : std::string{};
    if (ssid.empty()) {
        return LangString_SETTINGS_NOT_CONNECTED;
    }
    return ssid;
}

bool SettingsNetworkTab_IsCellular() {
    return NetworkSettingsCurrentType() == NetworkType::CELLULAR;
}

void SettingsNetworkTab_BuildCellular(lv_obj_t* page) {
    s_ui = {};
    s_ui.cellular_page = true;
    s_page.Bind(page, {PollNetworkSettings, nullptr, SettingsNetworkTab_Reset, 100}, true);
    if (!NetworkSettingsSupportsCellular()) {
        return;
    }
    auto* controls = SettingsCreateListGroup(page);
    s_ui.power_btn = SettingsCreateToggle(controls, LangString_COMMON_CELLULAR_4G, OnNetworkPowerClicked);
    BuildSimSection(page);
    ScheduleSimSlotQuery();
    RefreshNetworkOptions();
    auto* info = SettingsCreateSection(page, LangString_SETTINGS_NETWORK_INFORMATION);
    SettingsNetworkSignal_Build(info, true, true);
}

void SettingsNetworkTab_KeepConnected(lv_obj_t* owner) {
    s_connection_page.Bind(owner, {RetryConnection, OnConnectionPower, ReleaseConnection, 10000}, true);
    KeepConnection();
}
