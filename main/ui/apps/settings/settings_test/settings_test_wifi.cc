#include <algorithm>
#include <cstdio>
#include <esp_log.h>
#include <wifi_station.h>
#include "ui/apps/settings/settings_test/settings_test_wifi.h"
#include "assets/lang_config.h"
#include "assets/lang_network.h"
#include "business/network/wifi_setup.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_test/settings_test_common.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_text.h"

static constexpr const char* kTag = "WifiTest";
static constexpr char kTargetSsid[] = "TJD-zuzhuang3";
static constexpr char kTargetPassword[] = "MZ12345678";

static WifiSetupSessionPtr s_session;
static WifiSetupRequest s_request;
static bool s_start_pending = false;
static UiPageLifecycle s_lifecycle;

static void HideStatusIcon() {
    if (SettingsTest_Ui().wifi.icon != nullptr) {
        lv_obj_add_flag(SettingsTest_Ui().wifi.icon, LV_OBJ_FLAG_HIDDEN);
    }
}

static void ShowDisabled() {
    SettingsTest_SetRowValue(SettingsTest_Ui().wifi, LangString_WIFI_DISABLED_RETRY);
    SettingsTest_SetRowStatus(SettingsTest_Ui().wifi, false);
    SettingsTest_Ui().wifi_scan_busy = false;
}

static void ShowConnectFailed() {
    SettingsTest_SetRowValue(SettingsTest_Ui().wifi, LangString_NETWORK_CONNECT_FAIL);
    SettingsTest_SetRowStatus(SettingsTest_Ui().wifi, false);
    SettingsTest_Ui().wifi_scan_busy = false;
}

static void StartConnect() {
    if (!SettingsTest_IsLive()) {
        return;
    }
    if (!WifiStation::GetInstance().IsUserEnabled()) {
        s_start_pending = false;
        ShowDisabled();
        return;
    }
    if (s_request && !s_request->completed.load(std::memory_order_acquire)) {
        return;
    }
    char text[64];
    std::snprintf(text, sizeof(text), LangString_NETWORK_CONNECTING_FMT, kTargetSsid);
    SettingsTest_SetRowValue(SettingsTest_Ui().wifi, text);
    HideStatusIcon();
    SettingsTest_Ui().wifi_scan_busy = true;
    if (!WifiSetupIsOpen(s_session)) {
        s_session = WifiSetupOpen(false);
        if (!s_session) {
            s_start_pending = !WifiSetupIsClosed();
            if (!s_start_pending) {
                ShowConnectFailed();
            }
            return;
        }
    }
    s_start_pending = false;
    s_request = WifiSetupSubmit(s_session, WifiSetupOperation::ConnectTemporary, kTargetSsid, kTargetPassword);
    if (!s_request) {
        ESP_LOGW(kTag, "operation=connect stage=submit result=unavailable");
        ShowConnectFailed();
        return;
    }
}

static void PollWifi() {
    if (!SettingsTest_IsLive()) {
        return;
    }
    if (s_start_pending && WifiSetupIsClosed()) {
        StartConnect();
    }
    if (!s_request || !s_request->completed.load(std::memory_order_acquire)) {
        return;
    }
    if (s_request->ok) {
        char text[48];
        std::snprintf(text, sizeof(text), "%s %ddBm", kTargetSsid, int(s_request->rssi));
        SettingsTest_SetRowValue(SettingsTest_Ui().wifi, text);
        HideStatusIcon();
        SettingsTest_Ui().wifi_scan_busy = false;
    } else {
        ShowConnectFailed();
    }
    s_request.reset();
}

static void OnReconnectClicked(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    StartConnect();
}

static lv_obj_t* ReconnectButton(lv_obj_t* parent) {
    return ScreenCreateOutlineButton(
        parent, LangString_SETTINGS_TEST_WIFI_RECONNECT, std::min<int>(UiSx(112), (LV_HOR_RES - UiSx(48)) / 2),
        std::max<int>(UiSy(40), UiFont()->line_height + UiSy(12)), OnReconnectClicked);
}

void SettingsTestWifi_BuildRow(lv_obj_t* parent) {
    auto& row = SettingsTest_Ui().wifi;
    row = SettingsTest_CreateRow(parent, LangString_COMMON_WIFI, nullptr);
    ReconnectButton(row.row);
    s_lifecycle.Bind(SettingsTest_Ui().root_scr, {PollWifi, [](UiPagePowerEvent event) {
        if (event == UiPagePowerEvent::PauseApplications) {
            SettingsTestWifi_Teardown();
        } else if (event == UiPagePowerEvent::ResumeApplications) {
            StartConnect();
        }
    }, nullptr, 100});
    StartConnect();
}

void SettingsTestWifi_Teardown() {
    s_start_pending = false;
    WifiSetupClose(s_session);
    s_session.reset();
    s_request.reset();
    SettingsTest_Ui().wifi_scan_busy = false;
}
