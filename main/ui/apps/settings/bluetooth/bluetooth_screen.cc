#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <strings.h>
#include <vector>
#include <esp_log.h>
#include "assets/lang_bluetooth.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "business/bluetooth/bluetooth_control.h"
#include "boards/common/storage/sd_access.h"
#include "ui/apps/settings/bluetooth/bluetooth_screen.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/update/bt_chip_update.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/apps/settings/settings_screen.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/screen_common_nav.h"

static constexpr const char* TAG = "BluetoothScreen";
static constexpr BtMode kBluetoothModes[] = {BtMode::kMode1, BtMode::kMode2, BtMode::kMode3, BtMode::kMode5};
static constexpr int kBluetoothModeCount = sizeof(kBluetoothModes) / sizeof(kBluetoothModes[0]);

struct BluetoothUiState {
    lv_obj_t* root = nullptr;                       // 根容器
    lv_obj_t* name_label = nullptr;                 // 经典蓝牙名称
    lv_obj_t* mode_rows[kBluetoothModeCount] = {};  // 模式选项行
    lv_obj_t* mode_description_label = nullptr;     // 当前选中模式的说明
    lv_obj_t* mode2_entry = nullptr;                // 蓝牙设备管理入口。
    lv_obj_t* mode2_panel = nullptr;                // 模式 2 面板
    lv_obj_t* mode_features_section = nullptr;     // 模式专有功能分区。
    lv_obj_t* hid_entry = nullptr;                  // 模式 5 HID 测试入口
    lv_obj_t* my_section = nullptr;                 // 我的设备分区
    lv_obj_t* nearby_section = nullptr;             // 附近设备分区
    lv_obj_t* my_list = nullptr;                    // 我的设备列表分组
    lv_obj_t* nearby_list = nullptr;                // 附近设备列表分组
    lv_obj_t* detail_view = nullptr;                // 我的设备详情
};

static UiPageLifecycle s_page;
static UiPageLifecycle s_hid_page;
static BluetoothControlSnapshot s_control;
static unsigned s_mount_generation = 0;
static BtMode s_shown_mode = BtMode::kNone;

static BluetoothUiState& Bluetooth_State();
static void Bluetooth_strip_container(lv_obj_t* object);
static void Bluetooth_show_status(const char* text);
static void Bluetooth_show_mode2_panel(bool show);
static void Bluetooth_refresh_mode_buttons();
static void Bluetooth_restore_mode_ui();
static void Bluetooth_rebuild_my_devices_ui();
static void Bluetooth_rebuild_nearby_ui();
static void Bluetooth_list_message(lv_obj_t* parent, const char* text);
static void Bluetooth_reset_ui_state();
static lv_obj_t* Bluetooth_make_action_button(lv_obj_t* parent, const char* label, lv_event_cb_t callback);
static void Bluetooth_on_mode_btn_clicked(lv_event_t* event);
static void Bluetooth_on_reset_bt_clicked(lv_event_t* event);
static void PollBluetoothControl();
static BtDevice s_detail;
static lv_obj_t* audio_devices_title = nullptr;

static constexpr int kBluetoothContentPad = UiSx(14);  // 蓝牙页面内边距

static BluetoothUiState& Bluetooth_State() {
    static BluetoothUiState s;
    return s;
}

static bool Bluetooth_screen_active = false;

static lv_obj_t* CreateHidTestScreen();
static lv_obj_t* hid_test_screen = nullptr;       // HID 全屏测试页。
static lv_obj_t* hid_test_status = nullptr;       // HID 测试页独立状态栏。
static bool hid_alt_held = false;                 // UI 线程记录尚未释放的 Alt。
static lv_obj_t* audio_devices_page = nullptr;    // 全屏音频设备管理页。

static void Bluetooth_show_device_lists();
static void Bluetooth_rebuild_device_detail();
static bool Bluetooth_close_device_detail();

static void CloseAudioDevices() {
    if (audio_devices_page == nullptr) {
        return;
    }
    s_detail = {};
    audio_devices_title = nullptr;
    auto* panel = Bluetooth_State().mode2_panel;
    if (panel != nullptr && Bluetooth_State().root != nullptr) {
        lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_parent(panel, Bluetooth_State().root);
        lv_obj_set_flex_grow(panel, 0);
        lv_obj_set_height(panel, UiSy(230));
    }
    lv_obj_clean(Bluetooth_State().my_list);
    lv_obj_clean(Bluetooth_State().nearby_list);
    lv_obj_clean(Bluetooth_State().detail_view);
    lv_obj_delete(audio_devices_page);
}

static void OpenAudioDevices() {
    auto* panel = Bluetooth_State().mode2_panel;
    if (audio_devices_page != nullptr || panel == nullptr || BluetoothCurrentMode() != BtMode::kMode2 ||
        BluetoothCommandsBusy()) {
        return;
    }
    auto* page = lv_obj_create(lv_screen_active());
    audio_devices_page = page;
    Bluetooth_strip_container(page);
    const int status = ScreenStatusBarHeight();
    lv_obj_set_size(page, LV_HOR_RES, LV_VER_RES - status - SettingsNavigationHeight());
    lv_obj_align(page, LV_ALIGN_TOP_MID, 0, status);
    lv_obj_set_style_bg_color(page, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    const int side = ScreenPageInset(kBluetoothContentPad);
    lv_obj_set_style_pad_hor(page, side, 0);
    lv_obj_set_style_pad_bottom(page, kBluetoothContentPad, 0);
    lv_obj_set_style_pad_row(page, kSettingsSectionGap, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_event_cb(
        page, [](lv_event_t*) {
            audio_devices_page = nullptr;
            audio_devices_title = nullptr;
        }, LV_EVENT_DELETE, nullptr);
    auto* header = ScreenCreatePageHeader(page, 0);
    auto* back = ScreenCreateBackButton(header, [](lv_event_t*) {
        if (!Bluetooth_close_device_detail()) {
            CloseAudioDevices();
        }
    });
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 0, 0);
    audio_devices_title = ScreenCreatePageTitle(header, LangString_BT_AUDIO_DEVICES, side + kScreenBackButtonWidth);
    lv_obj_set_parent(panel, page);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(panel, 0);
    lv_obj_set_flex_grow(panel, 1);
    s_detail = {};
    Bluetooth_show_device_lists();
    s_mount_generation = SdAccessMountGeneration();
    BluetoothLoadDevices();
    BluetoothScanDevices();
}

static bool ReleaseHidAlt() {
    if (!hid_alt_held) {
        return true;
    }
    if (!Bluetooth_send_hid_shortcut("ALT,UP")) {
        return false;
    }
    hid_alt_held = false;
    return true;
}

static bool OnHidTestNavigationKey(const char* key) {
    if (key == nullptr || strcmp(key, "vk_home") != 0) {
        return false;
    }
    if (ReleaseHidAlt()) {
        ScreenNavigateBack();
    }
    return true;
}

static void OnHidAltEvent(lv_event_t* e) {
    const auto code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        if (!hid_alt_held && Bluetooth_screen_active) {
            hid_alt_held = Bluetooth_send_hid_shortcut("ALT,DOWN");
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_DELETE) {
        ReleaseHidAlt();
    }
}

static void OnFirmwareUpgradeClicked(lv_event_t*) {
    if (!Bluetooth_screen_active || BluetoothCommandsBusy() || BtChipUpdate::IsBusy()) {
        return;
    }
    BtChipUpdate::RequestFromSd();
}

static void Bluetooth_strip_container(lv_obj_t* obj) {
    lv_obj_remove_style_all(obj);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

static void Bluetooth_show_status(const char* text) {
    if (hid_test_status != nullptr && lv_screen_active() == hid_test_screen) {
        lv_label_set_text(hid_test_status, text);
        return;
    }
    // 设备管理页与其它蓝牙提示统一用顶部 Toast 弹层。
    ScreenShowToast(text);
}

static void Bluetooth_refresh_mode_buttons() {
    if (auto* label = Bluetooth_State().mode_description_label) {
        const char* description = LangString_COMMON_UNKNOWN;
        switch (BluetoothCurrentMode()) {
            case BtMode::kMode1:
                description = LangString_BT_MODE1_DESC;
                break;
            case BtMode::kMode2:
                description = LangString_BT_MODE2_DESC;
                break;
            case BtMode::kMode3:
                description = LangString_BT_MODE3_DESC;
                break;
            case BtMode::kMode5:
                description = LangString_BT_MODE5_DESC;
                break;
            default:
                break;
        }
        lv_label_set_text(label, description);
    }
    if (BluetoothCurrentMode() != BtMode::kMode5) {
        ReleaseHidAlt();
    }
    auto* hid_entry = Bluetooth_State().hid_entry;
    if (hid_entry != nullptr) {
        if (BluetoothCurrentMode() == BtMode::kMode5) {
            lv_obj_clear_flag(hid_entry, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(hid_entry, LV_OBJ_FLAG_HIDDEN);
        }
    }
    const auto mode = BluetoothCurrentMode();
    lv_obj_set_flag(Bluetooth_State().mode_features_section, LV_OBJ_FLAG_HIDDEN,
                    mode != BtMode::kMode2 && mode != BtMode::kMode5);
    for (int i = 0; i < kBluetoothModeCount; ++i) {
        if (Bluetooth_State().mode_rows[i] == nullptr) {
            continue;
        }
        const bool active = (BluetoothCurrentMode() == kBluetoothModes[i]);
        SettingsSetListRowCurrent(Bluetooth_State().mode_rows[i], active);
    }
}

static void Bluetooth_show_mode2_panel(bool show) {
    auto* entry = Bluetooth_State().mode2_entry;
    if (entry != nullptr) {
        if (show) {
            lv_obj_clear_flag(entry, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(entry, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (!show) {
        CloseAudioDevices();
    }
}

static void Bluetooth_list_message(lv_obj_t* parent, const char* text) {
    auto* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_width(box, LV_PCT(100));
    lv_obj_set_height(box, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(box, UiSy(64), 0);
    lv_obj_set_style_pad_ver(box, UiSy(12), 0);
    lv_obj_clear_flag(box, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    auto* label = lv_label_create(box);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_label_set_text(label, text ? text : "");
}

static const char* Bluetooth_saved_status_text(const char* address) {
    const bool is_active = strcasecmp(address, s_control.last_address) == 0;
    if (is_active && s_control.connection == ConnState::kConnected) {
        return LangString_QUICK_CONNECTED;
    }
    if (is_active && s_control.connection == ConnState::kConnecting) {
        return LangString_BT_CONNECTING;
    }
    return LangString_SETTINGS_NOT_CONNECTED;
}

static void Bluetooth_show_device_lists() {
    auto& ui = Bluetooth_State();
    if (ui.my_section) {
        lv_obj_clear_flag(ui.my_section, LV_OBJ_FLAG_HIDDEN);
    }
    if (ui.nearby_section) {
        lv_obj_clear_flag(ui.nearby_section, LV_OBJ_FLAG_HIDDEN);
    }
    if (ui.detail_view) {
        lv_obj_add_flag(ui.detail_view, LV_OBJ_FLAG_HIDDEN);
    }
    if (audio_devices_title) {
        lv_label_set_text(audio_devices_title, LangString_BT_AUDIO_DEVICES);
    }
}

static bool Bluetooth_close_device_detail() {
    if (!s_detail.address[0]) {
        return false;
    }
    s_detail = {};
    Bluetooth_show_device_lists();
    Bluetooth_rebuild_my_devices_ui();
    Bluetooth_rebuild_nearby_ui();
    return true;
}

static void Bluetooth_rebuild_device_detail() {
    auto* detail = Bluetooth_State().detail_view;
    if (detail == nullptr || !s_detail.address[0]) {
        return;
    }
    lv_obj_clean(detail);
    auto* info = SettingsCreateListGroup(detail);
    SettingsCreateListRow(info, LangString_BT_NAME_TITLE, s_detail.name[0] ? s_detail.name : s_detail.address);
    SettingsCreateListRow(info, LangString_SETTINGS_WIFI_STATUS, Bluetooth_saved_status_text(s_detail.address));
    auto* actions = SettingsCreateOptionGrid(detail, 2, 1);
    ScreenCreateSelectableOption(actions, LangString_SETTINGS_PAGER_CONNECT, [](lv_event_t*) {
        BluetoothConnectDevice(s_detail);
    }, 0);
    ScreenCreateSelectableOption(actions, LangString_SETTINGS_PAGER_FORGET, [](lv_event_t* event) {
        auto* screen = lv_obj_get_screen(lv_event_get_target_obj(event));
        ScreenConfirmDelete(screen, [device = s_detail, card = s_mount_generation] {
            if (card == SdAccessMountGeneration()) {
                BluetoothForgetDevice(device);
            } else {
                Bluetooth_show_status(LangString_BT_DEVICES_SAVE_FAILED);
            }
        }, LangString_BT_FORGET_CONFIRM);
    }, 0);
}

static void Bluetooth_open_device_detail(lv_event_t* event) {
    const auto index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
    if (index >= s_control.saved.size()) {
        return;
    }
    s_detail = s_control.saved[index];
    auto& ui = Bluetooth_State();
    if (ui.my_section) {
        lv_obj_add_flag(ui.my_section, LV_OBJ_FLAG_HIDDEN);
    }
    if (ui.nearby_section) {
        lv_obj_add_flag(ui.nearby_section, LV_OBJ_FLAG_HIDDEN);
    }
    if (ui.detail_view) {
        lv_obj_clear_flag(ui.detail_view, LV_OBJ_FLAG_HIDDEN);
    }
    if (audio_devices_title) {
        lv_label_set_text(audio_devices_title, s_detail.name[0] ? s_detail.name : s_detail.address);
    }
    Bluetooth_rebuild_device_detail();
}

static void Bluetooth_on_nearby_device_clicked(lv_event_t* event) {
    const auto index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
    if (index < s_control.devices.size()) {
        BluetoothConnectDevice(s_control.devices[index]);
    }
}

static void Bluetooth_rebuild_my_devices_ui() {
    auto* list = Bluetooth_State().my_list;
    if (list == nullptr) {
        return;
    }
    lv_obj_clean(list);
    const auto& saved = s_control.saved;
    if (saved.empty()) {
        Bluetooth_list_message(list, LangString_BT_MY_DEVICES_EMPTY);
        return;
    }
    for (size_t i = 0; i < saved.size(); ++i) {
        const auto& device = saved[i];
        SettingsCreateListRow(list, device.name[0] ? device.name : device.address,
                              Bluetooth_saved_status_text(device.address), Bluetooth_open_device_detail, i);
    }
}

static void Bluetooth_rebuild_nearby_ui() {
    auto* list = Bluetooth_State().nearby_list;
    if (list == nullptr) {
        return;
    }
    lv_obj_clean(list);
    const auto& saved = s_control.saved;
    bool any = false;
    for (size_t i = 0; i < s_control.devices.size(); ++i) {
        const auto& device = s_control.devices[i];
        const bool known = std::any_of(saved.begin(), saved.end(), [&](const BtDevice& item) {
            return strcasecmp(item.address, device.address) == 0;
        });
        if (known) {
            continue;
        }
        any = true;
        SettingsCreateListRow(list, device.name[0] ? device.name : device.address, "",
                              Bluetooth_on_nearby_device_clicked, i);
    }
    if (!any) {
        Bluetooth_list_message(list, s_control.scanning ? LangString_BT_NEARBY_SCANNING_HINT : LangString_BT_NEARBY_SCAN_HINT);
    }
}

static void Bluetooth_on_mode_btn_clicked(lv_event_t* e) {
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx < 0 || idx >= kBluetoothModeCount) {
        return;
    }
    if (!ReleaseHidAlt()) {
        return;
    }
    Bluetooth_send_mode_command(kBluetoothModes[idx]);
}

static void Bluetooth_on_reset_bt_clicked(lv_event_t*) {
    if (!ReleaseHidAlt() || BluetoothCommandsBusy()) {
        return;
    }
    Bluetooth_show_status(LangString_BT_PWR_RESETTING);
    const auto sequence = EpdGetStats().submitted + 1;
    if (!BluetoothResetModule([sequence] { return EpdWait(sequence, 5000); })) {
        Bluetooth_show_status(LangString_BT_PWR_RESET_FAILED);
    }
}

static lv_obj_t* CreateHidTestScreen() {
    lv_obj_t* screen = lv_obj_create(nullptr);
    hid_test_screen = screen;
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(screen, UiFont(), 0);
    lv_obj_set_style_text_color(screen, UiColorForeground(), 0);
    const auto status_bar = ScreenCreateStatusBar(screen);

    lv_obj_t* page = lv_obj_create(screen);
    Bluetooth_strip_container(page);
    lv_obj_set_size(page, LV_HOR_RES, LV_VER_RES - status_bar.height);
    lv_obj_align(page, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_pad_all(page, kBluetoothContentPad, 0);
    lv_obj_set_style_pad_row(page, kScreenOptionGap, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);

    for (const char* text : {LangString_BT_HID_TITLE, LangString_BT_HID_HINT}) {
        lv_obj_t* label = lv_label_create(page);
        lv_label_set_text(label, text);
        lv_obj_set_width(label, lv_pct(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
        if (text == LangString_BT_HID_TITLE) {
            lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        }
    }

    lv_obj_t* keys = lv_obj_create(page);
    Bluetooth_strip_container(keys);
    lv_obj_set_width(keys, lv_pct(100));
    lv_obj_set_height(keys, 0);
    lv_obj_set_flex_grow(keys, 1);
    lv_obj_set_flex_flow(keys, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(keys, kScreenOptionGap, 0);
    lv_obj_add_flag(keys, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(keys, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scroll_dir(keys, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(keys, LV_SCROLLBAR_MODE_AUTO);
    const char* labels[] = {"A",
                            "B",
                            "1",
                            LangString_BT_HID_ENTER,
                            LangString_BT_HID_SPACE,
                            LangString_BT_HID_TAB,
                            LangString_BT_HID_ESC,
                            LangString_BT_HID_BACKSPACE,
                            LangString_BT_HID_DELETE,
                            LangString_BT_HID_LEFT,
                            LangString_BT_HID_RIGHT,
                            LangString_BT_HID_UP,
                            LangString_BT_HID_DOWN,
                            "Ctrl+A",
                            "Ctrl+C",
                            "Ctrl+V",
                            "Alt+Tab",
                            "Win+D"};
    static const char* const shortcuts[] = {"A",    "B",         "1",      "ENTER",  "SPACE",   "TAB",
                                            "ESC",  "BACKSPACE", "DELETE", "LEFT",   "RIGHT",   "UP",
                                            "DOWN", "CTRL+A",    "CTRL+C", "CTRL+V", "ALT+TAB", "WIN+D"};
    for (int i = 0; i < 18; i += 3) {
        lv_obj_t* row = lv_obj_create(keys);
        Bluetooth_strip_container(row);
        lv_obj_set_width(row, lv_pct(100));
        lv_obj_set_height(row, kScreenOptionH);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(row, kScreenOptionGap, 0);
        for (int j = i; j < i + 3; ++j) {
            lv_obj_t* button = Bluetooth_make_action_button(row, labels[j], [](lv_event_t* e) {
                const char* shortcut = static_cast<const char*>(lv_obj_get_user_data(lv_event_get_target_obj(e)));
                Bluetooth_send_hid_shortcut(shortcut);
            });
            lv_obj_set_user_data(button, const_cast<char*>(shortcuts[j]));
            lv_obj_set_width(button, 0);
            lv_obj_set_flex_grow(button, 1);
            lv_obj_add_event_cb(button, ScreenFitButtonLabelOnSize, LV_EVENT_SIZE_CHANGED, lv_obj_get_child(button, 0));
        }
    }
    lv_obj_t* alt_button = Bluetooth_make_action_button(page, LangString_BT_HID_HOLD_ALT, OnHidAltEvent);
    lv_obj_set_width(alt_button, lv_pct(100));
    for (auto code : {LV_EVENT_PRESSED, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST, LV_EVENT_DELETE}) {
        lv_obj_add_event_cb(alt_button, OnHidAltEvent, code, nullptr);
    }
    lv_obj_t* release = Bluetooth_make_action_button(page, LangString_BT_HID_RELEASE, [](lv_event_t*) {
        if (Bluetooth_send_hid_shortcut("RELEASE")) {
            hid_alt_held = false;
        }
    });
    lv_obj_set_width(release, lv_pct(100));
    hid_test_status = lv_label_create(page);
    lv_obj_set_width(hid_test_status, lv_pct(100));
    lv_obj_set_height(hid_test_status, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(hid_test_status, UiSy(88), 0);
    lv_label_set_long_mode(hid_test_status, LV_LABEL_LONG_WRAP);
    lv_label_set_text(hid_test_status, LangString_BT_HID_READY);
    lv_obj_clear_flag(hid_test_status, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_add_event_cb(
        screen,
        [](lv_event_t* e) {
            const auto code = lv_event_get_code(e);
            if (code == LV_EVENT_SCREEN_LOADED) {
                Bluetooth_screen_active = true;
                BluetoothStartControl();
                s_hid_page.Bind(hid_test_screen, {PollBluetoothControl, [](UiPagePowerEvent event) {
                    if (event == UiPagePowerEvent::PauseViews) {
                        ReleaseHidAlt();
                    }
                }, [] { ReleaseHidAlt(); }, 150});
            } else if (code == LV_EVENT_SCREEN_UNLOADED) {
                ReleaseHidAlt();
                hid_test_status = nullptr;
                auto* root = Bluetooth_State().root;
                // 返回设置页时，新页已接管 UART，不能由旧测试页注销。
                if (root == nullptr || lv_obj_get_screen(root) != lv_screen_active()) {
                    Bluetooth_screen_active = false;
                    BluetoothLeaveControlPage();
                }
            } else if (code == LV_EVENT_DELETE) {
                if (lv_event_get_target_obj(e) == hid_test_screen) {
                    hid_test_screen = nullptr;
                }
            }
        },
        LV_EVENT_ALL, nullptr);
    ScreenSetIsHome(false);
    VkKeyScreenDesc navigation{CreateHidTestScreen};
    navigation.on_key = OnHidTestNavigationKey;
    navigation.on_key_long_press = OnHidTestNavigationKey;
    VkKey_AttachScreen(screen, "bluetooth_hid_test", navigation);
    return screen;
}

static void BuildBluetoothHelp(lv_obj_t* content) {
    const char* titles[] = {LangString_BT_MODE1, LangString_BT_MODE2, LangString_BT_MODE3, LangString_BT_MODE5};
    const char* descriptions[] = {LangString_BT_MODE1_HELP, LangString_BT_MODE2_HELP,
                                  LangString_BT_MODE3_HELP, LangString_BT_MODE5_HELP};
    for (int i = 0; i < kBluetoothModeCount; ++i) {
        auto* title = SettingsCreateSectionHint(content, titles[i]);
        lv_obj_set_style_text_font(title, UiFont(UiFontRole::Emphasis), 0);
        lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_LEFT, 0);
        auto* description = SettingsCreateSectionHint(content, descriptions[i]);
        lv_obj_set_style_text_align(description, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_line_space(description, UiSy(4), 0);
    }
}

void BluetoothScreen::BuildInto(lv_obj_t* parent) {
    BluetoothReadControl(s_control);
    s_control.revision = 0;
    s_shown_mode = BtMode::kNone;
    s_page.Bind(parent, {PollBluetoothControl, [](UiPagePowerEvent event) {
        if (event == UiPagePowerEvent::PauseViews) {
            ReleaseHidAlt();
        }
    }, BluetoothScreen::OnDeactivated, 150}, true);
    Bluetooth_State().root = parent;
    lv_obj_set_style_pad_row(parent, kSettingsSectionGap, 0);
    lv_obj_scroll_to_y(parent, 0, LV_ANIM_OFF);

    auto* info = SettingsCreateListGroup(parent);
    auto info_row = [info](const char* title, const char* value, lv_event_cb_t callback) {
        auto* row = SettingsCreateListRow(info, title, value, callback);
        auto* value_label = lv_obj_get_child(row, 1);
        return value_label;
    };
    Bluetooth_State().name_label =
        info_row(LangString_BT_NAME_TITLE, LangString_COMMON_UNKNOWN, nullptr);
    lv_label_set_long_mode(Bluetooth_State().name_label, LV_LABEL_LONG_DOT);
    lv_obj_set_height(Bluetooth_State().name_label, UiFont(UiFontRole::Caption)->line_height);
    info_row(LangString_BT_OTA_TITLE, LangString_OTA_UPGRADE_NOW, OnFirmwareUpgradeClicked);
    info_row(LangString_BT_RESET_TITLE, LangString_BT_RESET_ACTION, Bluetooth_on_reset_bt_clicked);

    auto* mode_section = SettingsCreateSection(parent, LangString_BT_MODE_TITLE);

    auto* mode_group = SettingsCreateListGroup(mode_section);
    const char* mode_labels[] = {LangString_BT_MODE1, LangString_BT_MODE2, LangString_BT_MODE3, LangString_BT_MODE5};
    for (int i = 0; i < kBluetoothModeCount; ++i) {
        Bluetooth_State().mode_rows[i] =
            SettingsCreateListRow(mode_group, mode_labels[i], "", Bluetooth_on_mode_btn_clicked, i, false);
    }
    SettingsCreateSectionHint(mode_section, LangString_COMMON_UNKNOWN);
    Bluetooth_State().mode_description_label = lv_obj_get_child(mode_section, -1);
    lv_obj_set_style_text_align(Bluetooth_State().mode_description_label, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_align(Bluetooth_State().mode_description_label, LV_ALIGN_TOP_LEFT, 0);

    auto* help_section = SettingsCreateSection(parent, LangString_BT_MODE_HELP_TITLE);
    auto* help_group = SettingsCreateListGroup(help_section);
    SettingsCreateListRow(help_group, LangString_BT_HELP, "", [](lv_event_t* event) {
        SettingsShowFunctionHelp(lv_obj_get_screen(lv_event_get_target_obj(event)),
                                 LangString_BT_HELP, BuildBluetoothHelp);
    });

    auto* features = SettingsCreateSection(parent, LangString_BT_MODE_FEATURES);
    Bluetooth_State().mode_features_section = features;
    auto* features_group = SettingsCreateListGroup(features);
    Bluetooth_State().mode2_entry = SettingsCreateListRow(
        features_group, LangString_BT_AUDIO_DEVICES, "", [](lv_event_t*) { OpenAudioDevices(); });
    Bluetooth_State().hid_entry = SettingsCreateListRow(
        features_group, LangString_BT_HID_TITLE, "", [](lv_event_t*) {
            if (!BluetoothCommandsBusy()) {
                ScreenNavigateTo(CreateHidTestScreen, SettingsScreen::CreateBluetooth);
            }
        });

    lv_obj_t* panel = lv_obj_create(parent);
    Bluetooth_State().mode2_panel = panel;
    Bluetooth_strip_container(panel);
    lv_obj_set_width(panel, lv_pct(100));
    lv_obj_set_height(panel, UiSy(230));
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(panel, kSettingsSectionGap, 0);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(panel, LV_DIR_VER);

    Bluetooth_State().my_section = SettingsCreateSection(panel, LangString_BT_MY_DEVICES);
    Bluetooth_State().my_list = SettingsCreateListGroup(Bluetooth_State().my_section);

    Bluetooth_State().nearby_section = SettingsCreateSection(panel, LangString_BT_NEARBY_DEVICES);
    Bluetooth_State().nearby_list = SettingsCreateListGroup(Bluetooth_State().nearby_section);

    auto* detail = lv_obj_create(panel);
    Bluetooth_State().detail_view = detail;
    Bluetooth_strip_container(detail);
    lv_obj_set_width(detail, lv_pct(100));
    lv_obj_set_height(detail, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(detail, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(detail, kSettingsSectionGap, 0);
    lv_obj_add_flag(detail, LV_OBJ_FLAG_HIDDEN);

    Bluetooth_restore_mode_ui();
}

void BluetoothScreen::ResetUi() {
    s_page.Unbind();
    CloseAudioDevices();
    ReleaseHidAlt();
    Bluetooth_reset_ui_state();
}

void BluetoothScreen::OnActivated() {
    ESP_LOGI(TAG, "activate: bluetooth tab");
    Bluetooth_screen_active = true;
    ReleaseHidAlt();
    BluetoothStartControl();
    if (!Bluetooth_query_name()) {
        Bluetooth_show_status(LangString_BT_NAME_FAILED);
    }
}

void BluetoothScreen::OnDeactivated() {
    s_page.Unbind();
    ESP_LOGI(TAG, "deactivate: bluetooth tab");
    CloseAudioDevices();
    ReleaseHidAlt();
    // 设置旧页延迟删除时，HID 测试页已接管同一 UART 回调。
    if (hid_test_screen != nullptr && lv_screen_active() == hid_test_screen) {
        return;
    }
    BluetoothLeaveControlPage();
    Bluetooth_screen_active = false;
}

bool BluetoothScreen::DismissOverlay() {
    if (Bluetooth_close_device_detail()) {
        return true;
    }
    if (audio_devices_page != nullptr) {
        CloseAudioDevices();
        return true;
    }
    return false;
}

static void Bluetooth_reset_ui_state() {
    Bluetooth_State() = {};
    s_control = {};
}

static lv_obj_t* Bluetooth_make_action_button(lv_obj_t* parent, const char* label, lv_event_cb_t cb) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_height(btn, kScreenOptionH);
    lv_obj_set_style_pad_hor(btn, kScreenOptionPad, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, label);
    lv_obj_set_style_text_font(lbl, UiFont(), 0);
    lv_obj_center(lbl);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    ScreenStyleSelectable(btn, lbl, false);
    return btn;
}

static void Bluetooth_restore_mode_ui() {
    Bluetooth_refresh_mode_buttons();
    Bluetooth_show_mode2_panel(BluetoothCurrentMode() == BtMode::kMode2);
}

static void PollBluetoothControl() {
    if (audio_devices_page && s_mount_generation != SdAccessMountGeneration()) {
        s_mount_generation = SdAccessMountGeneration();
        s_detail = {};
        Bluetooth_show_device_lists();
        BluetoothLoadDevices();
    }
    const auto saved = s_control.saved_revision;
    const auto nearby = s_control.devices_revision;
    const auto status = s_control.status_revision;
    const auto connection = s_control.connection;
    char previous[kAddrHexLen + 1];
    std::memcpy(previous, s_control.last_address, sizeof(previous));
    if (!BluetoothReadControl(s_control)) {
        return;
    }
    if (s_shown_mode != BluetoothCurrentMode()) {
        s_shown_mode = BluetoothCurrentMode();
        Bluetooth_restore_mode_ui();
    }
    if (s_control.name[0] && Bluetooth_State().name_label &&
        std::strcmp(lv_label_get_text(Bluetooth_State().name_label), s_control.name) != 0) {
        lv_label_set_text(Bluetooth_State().name_label, s_control.name);
    }
    if (status != s_control.status_revision && s_control.status[0]) {
        Bluetooth_show_status(s_control.status);
    }
    if (!audio_devices_page) {
        return;
    }
    const bool saved_changed = saved != s_control.saved_revision;
    const bool link_changed = connection != s_control.connection || std::strcmp(previous, s_control.last_address) != 0;
    if (s_detail.address[0]) {
        if (saved_changed && std::none_of(s_control.saved.begin(), s_control.saved.end(), [](const auto& device) {
                return strcasecmp(device.address, s_detail.address) == 0;
            })) {
            Bluetooth_close_device_detail();
        } else if (link_changed) {
            Bluetooth_rebuild_device_detail();
        }
        return;
    }
    if (saved_changed || link_changed) {
        Bluetooth_rebuild_my_devices_ui();
    }
    if (saved_changed || nearby != s_control.devices_revision) {
        Bluetooth_rebuild_nearby_ui();
    }
}
