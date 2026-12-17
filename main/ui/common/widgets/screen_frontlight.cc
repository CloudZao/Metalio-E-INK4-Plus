#pragma GCC optimize("O1")

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <new>
#include <cJSON.h>
#include <esp_log.h>
#include <esp_wifi.h>
#include <wifi_station.h>
#include <font_awesome.h>
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "ui/common/runtime/input/input_dispatch.h"
#include "ui/common/widgets/screen_frontlight.h"
#include "boards/common/board/board.h"
#include "boards/common/board/dual_network_board.h"
#include "boards/common/display/frontlight.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_text.h"
#include "business/network/network_settings.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/network/http/api_http.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/drawing/rendering/quick_control_icons.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"

LV_FONT_DECLARE(font_awesome_30_1);

#define TAG "QuickControls"

static void (*s_changed)() = nullptr;

static UiModal s_window_modal;

void ScreenFrontlightSetChangedCallback(void (*changed)()) {
    s_changed = changed;
}

static constexpr int kDesignWidth = 743;  // 参考布局宽度

enum class ScreenFrontlightWifiState {
    Unknown = -1,  // 尚未绘制
    Switching,     // 开关切换中
    Failed,        // 开关操作失败
    Off,           // Wi-Fi 已关闭或当前为蜂窝网络
    AccessPoint,   // 热点已开启
    Connected,     // 已连接无线网络
    Connecting,    // 正在连接无线网络
    Disconnected,  // 已开启但未连接
};

struct ScreenFrontlightPanelUi {
    lv_obj_t* root = nullptr;                                                   // 全屏触摸遮罩
    EpdStatusBar previous_status;                                               // 原页面状态栏绑定
    lv_obj_t* panel_status_label = nullptr;                                     // 下拉状态栏绑定标识
    lv_obj_t* wifi = nullptr;                                                   // Wi-Fi 用户开关
    lv_obj_t* wifi_icon = nullptr;                                              // Wi-Fi 图标
    lv_obj_t* wifi_title = nullptr;                                             // Wi-Fi 标题
    lv_obj_t* wifi_status = nullptr;                                            // 网络状态
    lv_obj_t* wifi_paw = nullptr;                                               // Wi-Fi 右侧猫爪
    lv_obj_t* light_switch = nullptr;                                           // 前光开关
    lv_obj_t* light_title = nullptr;                                            // 前光标题
    lv_obj_t* light_status = nullptr;                                           // 前光开关状态
    lv_obj_t* light_icon = nullptr;                                             // 前光开关图标
    lv_obj_t* brightness = nullptr;                                             // 亮度滑条
    lv_obj_t* warmth = nullptr;                                                 // 色温滑条
    lv_obj_t* refresh_mode = nullptr;  // 当前刷新模式
    lv_obj_t* refresh_interval = nullptr;  // 当前全刷间隔
    lv_obj_t* theme_icon = nullptr;  // 当前显示模式图标
    lv_obj_t* theme_mode = nullptr;  // 当前白天或黑夜模式
    lv_obj_t* balance_bar = nullptr;  // 套餐余额进度条
    lv_obj_t* balance_percent = nullptr;  // 套餐余额百分比
    lv_timer_t* timer = nullptr;                                                // 网络状态刷新
    ScreenFrontlightWifiState wifi_state = ScreenFrontlightWifiState::Unknown;  // 已绘制的网络状态
    int light_state = -1;                                                       // 已绘制的前光开关状态
};

struct BalanceFetchResult {
    uint32_t generation;
    double percent;
};

static ScreenFrontlightPanelUi s_ui;
static bool s_light_dirty = false;  // 保存请求失败时保留待保存状态
static std::atomic<uint32_t> s_balance_generation{0};  // 离开已连接状态或销毁面板时递增，使旧请求失效

static void SaveLight() {
    if (s_light_dirty && Frontlight::GetInstance().SavePreferences()) {
        s_light_dirty = false;
    }
}

static bool LightIsOn() {
    auto& light = Frontlight::GetInstance();
    return light.cct() != FrontlightCct::kOff && light.target_brightness() > 0;
}

static void RefreshLightSwitch() {
    const bool on = LightIsOn();
    if (s_ui.light_state == static_cast<int>(on)) {
        return;
    }
    s_ui.light_state = static_cast<int>(on);
    lv_obj_set_style_bg_color(s_ui.light_switch, on ? UiColorForeground() : UiColorBackground(), 0);
    for (auto* label : {s_ui.light_title, s_ui.light_status}) {
        lv_obj_set_style_text_color(label, on ? UiColorBackground() : UiColorForeground(), 0);
    }
    lv_label_set_text(s_ui.light_status, on ? LangString_QUICK_ENABLED : LangString_QUICK_DISABLED);
    for (auto* slider : {s_ui.brightness, s_ui.warmth}) {
        lv_obj_set_style_bg_color(slider, on ? UiColorForeground() : UiColorBackground(), LV_PART_INDICATOR);
    }
    lv_obj_set_style_image_recolor(s_ui.light_icon, on ? UiColorBackground() : UiColorForeground(), 0);
    lv_obj_set_style_image_recolor_opa(s_ui.light_icon, LV_OPA_COVER, 0);
}

static void LightChanged(lv_event_t* event) {
    auto& light = Frontlight::GetInstance();
    const auto code = lv_event_get_code(event);
    if (code == LV_EVENT_VALUE_CHANGED) {
        auto* slider = static_cast<lv_obj_t*>(lv_event_get_target(event));
        const auto value = static_cast<uint8_t>(lv_slider_get_value(slider));
        if (slider == s_ui.brightness) {
            light.SetBrightness(value, false);
            if (light.cct() == FrontlightCct::kOff) {
                light.SetWarmth(light.warmth());
            }
        } else {
            light.SetWarmth(value);
            if (light.target_brightness() == 0) {
                light.SetBrightness(kFrontlightDefaultBrightness, false);
            }
            lv_slider_set_value(s_ui.brightness, light.target_brightness(), LV_ANIM_OFF);
        }
        s_light_dirty = true;
        RefreshLightSwitch();
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        SaveLight();
    }
}

static void ToggleLight(lv_event_t*) {
    auto& light = Frontlight::GetInstance();
    light.SetEnabled(!LightIsOn());
    lv_slider_set_value(s_ui.brightness, light.target_brightness(), LV_ANIM_OFF);
    s_light_dirty = true;
    RefreshLightSwitch();
    SaveLight();
}

static bool WifiNetworkSelected() {
    auto* dual = dynamic_cast<DualNetworkBoard*>(&Board::GetInstance());
    return dual == nullptr || dual->GetNetworkType() == NetworkType::WIFI;
}

static void ApplyBalanceResult(void* user) {
    std::unique_ptr<BalanceFetchResult> result(static_cast<BalanceFetchResult*>(user));
    if (result->generation != s_balance_generation.load()) {
        return;
    }
    const bool below_tenth = result->percent > 0 && result->percent < 0.1;
    const int tenths = below_tenth ? 1 : static_cast<int>(std::lround(result->percent * 10));
    lv_bar_set_value(s_ui.balance_bar, tenths, LV_ANIM_OFF);
    if (below_tenth) {
        lv_label_set_text(s_ui.balance_percent, "<0.1%");
    } else if (tenths % 10) {
        lv_label_set_text_fmt(s_ui.balance_percent, "%d.%d%%", tenths / 10, tenths % 10);
    } else {
        lv_label_set_text_fmt(s_ui.balance_percent, "%d%%", tenths / 10);
    }
    if (result->percent == 0) {
        ScreenShowToast(LangString_QUICK_BALANCE_EMPTY);
    }
}

static void FetchPlanBalance(uint32_t generation) {
    auto& board = Board::GetInstance();
    if (generation != s_balance_generation.load() || !board.IsNetworkReady()) {
        return;
    }
    const auto url = ApiPlanBalanceUrl(ApiDeviceId());
    if (url.empty()) {
        ESP_LOGW(TAG, "operation=plan_balance result=url_unavailable");
        return;
    }
    auto* network = board.GetNetwork();
    auto http = network ? network->CreateHttp(0) : nullptr;
    if (!http) {
        ESP_LOGW(TAG, "operation=plan_balance result=http_unavailable");
        return;
    }
    http->SetTimeout(10000);
    ApiApplyCommonHeaders(http);
    if (!http->Open("GET", url)) {
        ESP_LOGW(TAG, "operation=plan_balance stage=open code=%d", http->GetLastError());
        return;
    }
    const int status = http->GetStatusCode();
    if (status < 200 || status >= 300) {
        http->Close();
        ESP_LOGW(TAG, "operation=plan_balance stage=request status=%d", status);
        return;
    }
    const auto body = http->ReadAll();
    http->Close();
    if (generation != s_balance_generation.load()) {
        return;
    }
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_ParseWithLength(body.data(), body.size()), cJSON_Delete);
    const auto* code = cJSON_GetObjectItemCaseSensitive(root.get(), "code");
    const auto* data = cJSON_GetObjectItemCaseSensitive(root.get(), "data");
    const auto* remaining = cJSON_GetObjectItemCaseSensitive(data, "remainingPercent");
    if (!cJSON_IsNumber(code) || code->valuedouble != 0 || !cJSON_IsNumber(remaining) ||
        !std::isfinite(remaining->valuedouble) || remaining->valuedouble < 0 || remaining->valuedouble > 100) {
        ESP_LOGW(TAG, "operation=plan_balance stage=parse result=invalid_response status=%d bytes=%u",
                 status, static_cast<unsigned>(body.size()));
        return;
    }
    auto* result = new (std::nothrow) BalanceFetchResult{generation, remaining->valuedouble};
    if (!result) {
        ESP_LOGE(TAG, "operation=plan_balance stage=allocate result=no_memory");
        return;
    }
    if (!ScreenLvAsync(ApplyBalanceResult, result)) {
        delete result;
        ESP_LOGW(TAG, "operation=plan_balance stage=dispatch result=failed");
    }
}

static void RefreshWifi(lv_timer_t*) {
    if (!s_ui.root) {
        return;
    }
    const bool cellular = !WifiNetworkSelected();
    auto* wifi = cellular ? nullptr : &WifiStation::GetInstance();
    const bool enabled = cellular ? NetworkCellularIsEnabled() : wifi->IsUserEnabled();
    const auto switch_state = cellular ? NetworkCellularGetSwitchState() : NetworkWifiGetSwitchState();
    ScreenFrontlightWifiState state = ScreenFrontlightWifiState::Off;
    if (NetworkSwitchBusy(switch_state)) {
        state = ScreenFrontlightWifiState::Switching;
    } else if (switch_state == NetworkSwitchState::kFailed) {
        state = ScreenFrontlightWifiState::Failed;
    } else if (enabled) {
        if (cellular) {
            const auto status = Board::GetInstance().GetNetworkStatus();
            if (status.phase == NetworkPhase::Ready) {
                state = ScreenFrontlightWifiState::Connected;
            } else if (status.phase == NetworkPhase::Connecting) {
                state = ScreenFrontlightWifiState::Connecting;
            } else {
                state = ScreenFrontlightWifiState::Disconnected;
            }
        } else {
            wifi_mode_t mode = WIFI_MODE_NULL;
            if (esp_wifi_get_mode(&mode) == ESP_OK && (mode & WIFI_MODE_AP) != 0) {
                state = ScreenFrontlightWifiState::AccessPoint;
            } else if (wifi->IsConnected()) {
                state = ScreenFrontlightWifiState::Connected;
            } else {
                state = wifi->IsLinkInProgress() ? ScreenFrontlightWifiState::Connecting
                                                : ScreenFrontlightWifiState::Disconnected;
            }
        }
    }
    // 网络状态不变时不改对象，避免周期性触发墨水屏刷新。
    if (state == s_ui.wifi_state) {
        return;
    }
    if (state == ScreenFrontlightWifiState::Connected) {
        const auto generation = s_balance_generation.load();
        if (!TaskExecutor::Schedule([generation] { FetchPlanBalance(generation); }, TaskDomain::NetworkIo)) {
            ESP_LOGW(TAG, "operation=plan_balance result=schedule_failed");
        }
    } else if (s_ui.wifi_state == ScreenFrontlightWifiState::Connected) {
        ++s_balance_generation;
        lv_bar_set_value(s_ui.balance_bar, 0, LV_ANIM_OFF);
        lv_label_set_text(s_ui.balance_percent, "--%");
    }
    s_ui.wifi_state = state;
    const char* status[] = {LangString_QUICK_SWITCHING,   LangString_QUICK_FAILED,    LangString_QUICK_DISABLED,
                            LangString_QUICK_ENABLED,     LangString_QUICK_CONNECTED, LangString_QUICK_CONNECTING,
                            LangString_QUICK_DISCONNECTED};
    lv_label_set_text(s_ui.wifi_status, status[static_cast<int>(state)]);
    lv_obj_update_layout(s_ui.wifi);
    ScreenFitLabel(s_ui.wifi_status, lv_obj_get_width(s_ui.wifi_status), lv_obj_get_height(s_ui.wifi) * 2 / 5 - 4,
                   UiFont(UiFontRole::Caption));
    lv_obj_set_style_text_align(s_ui.wifi_status, LV_TEXT_ALIGN_LEFT, 0);
    const auto foreground = enabled ? UiColorBackground() : UiColorForeground();
    lv_obj_set_style_bg_color(s_ui.wifi, enabled ? UiColorForeground() : UiColorBackground(), 0);
    for (auto* label : {s_ui.wifi_icon, s_ui.wifi_title, s_ui.wifi_status}) {
        lv_obj_set_style_text_color(label, foreground, 0);
    }
    lv_obj_set_style_image_recolor(s_ui.wifi_paw, foreground, 0);
    lv_obj_set_style_image_recolor_opa(s_ui.wifi_paw, LV_OPA_COVER, 0);
    lv_obj_set_state(s_ui.wifi, LV_STATE_DISABLED, !cellular && NetworkSwitchBusy(switch_state));
}

static void ToggleWifi(lv_event_t*) {
    if (WifiNetworkSelected()) {
        NetworkWifiToggle();
    } else if (!ScreenShowCellularBusy()) {
        NetworkCellularToggle();
    }
    RefreshWifi(nullptr);
}

static lv_obj_t* Box(lv_obj_t* parent, int x, int y, int width, int height) {
    auto* obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, width, height);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

static lv_obj_t* Label(lv_obj_t* parent, const char* text) {
    auto* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

static void RefreshScreenControls() {
    const char* profiles[] = {LangString_SETTINGS_SCREEN_REFRESH_CLEAR, LangString_SETTINGS_SCREEN_REFRESH_BALANCED,
                              LangString_SETTINGS_SCREEN_REFRESH_FAST};
    lv_label_set_text(s_ui.refresh_mode, profiles[static_cast<int>(EpdGetRefreshProfile())]);
    lv_label_set_text_fmt(s_ui.refresh_interval, "%d", EpdGetFullRefreshCount());
    lv_label_set_text(s_ui.theme_mode, UiThemeIsDark() ? LangString_QUICK_THEME_NIGHT : LangString_QUICK_THEME_DAY);
    lv_image_set_src(s_ui.theme_icon, UiThemeIsDark() ? &kQuickThemeNightMask : &kQuickThemeDayMask);
}

static void CycleScreenSetting(lv_event_t* event) {
    const auto setting = reinterpret_cast<intptr_t>(lv_event_get_user_data(event));
    const bool mode = setting == 0;
    bool ok = false;
    if (mode) {
        const EpdRefreshProfile order[] = {EpdRefreshProfile::Balanced, EpdRefreshProfile::Clear, EpdRefreshProfile::Fast};
        const auto current = EpdGetRefreshProfile();
        for (int i = 0; i < 3; ++i) {
            if (order[i] != current) {
                continue;
            }
            for (int step = 1; step <= 3; ++step) {
                const auto next = order[(i + step) % 3];
                if (EpdProfileSupported(next)) {
                    ok = EpdSetRefreshProfile(next);
                    break;
                }
            }
            break;
        }
    } else if (setting == 1) {
        const int current = EpdGetFullRefreshCount();
        for (int i = 0; i < kEpdFullRefreshOptionCount; ++i) {
            if (kEpdFullRefreshOptions[i] == current) {
                ok = EpdSetFullRefreshCount(kEpdFullRefreshOptions[(i + 1) % kEpdFullRefreshOptionCount]);
                break;
            }
        }
    } else {
        ok = UiThemeSetDark(!UiThemeIsDark());
        if (ok && UiThemeIsDark()) {
            ScreenShowToast(LangString_SETTINGS_THEME_NIGHT_HINT);
        }
    }
    if (!ok && setting != 2) {
        ESP_LOGW(TAG, "operation=screen_cycle setting=%d result=rejected", static_cast<int>(setting));
    }
    RefreshScreenControls();
}

static lv_obj_t* ScreenSetting(lv_obj_t* parent, int x, int y, int width, int height, intptr_t setting) {
    auto* button = Box(parent, x, y, width, height);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(button, UiColorForeground(), 0);
    lv_obj_set_style_border_width(button, 2, 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_radius(button, height * 2 / 5, 0);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, CycleScreenSetting, LV_EVENT_CLICKED, reinterpret_cast<void*>(setting));
    if (setting == 2) {
        const int padding = UiSx(8);
        // 与 Wi-Fi 的 30 像素字体图标使用相同的设计尺寸和屏宽缩放。
        const int icon_size = LV_HOR_RES * 45 / kDesignWidth;
        s_ui.theme_icon = lv_image_create(button);
        lv_image_set_src(s_ui.theme_icon, &kQuickThemeDayMask);
        lv_image_set_scale(s_ui.theme_icon, icon_size * 256 / 32);
        lv_obj_set_style_image_recolor(s_ui.theme_icon, UiColorBackground(), 0);
        lv_obj_set_style_image_recolor_opa(s_ui.theme_icon, LV_OPA_COVER, 0);
        lv_obj_clear_flag(s_ui.theme_icon, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(s_ui.theme_icon, LV_ALIGN_TOP_MID, 0, padding + (icon_size - 32) / 2);
        auto* value = Label(button, "");
        lv_obj_set_style_text_font(value, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(value, UiColorBackground(), 0);
        lv_obj_set_width(value, width - 2 * padding);
        lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(value, padding, std::max<int>(height * 3 / 5, padding + icon_size + UiSy(3)));
        return value;
    }
    const bool compact = setting != 0;
    auto* icon = Label(button, FONT_AWESOME_ARROWS_ROTATE);
    lv_obj_set_style_text_font(icon, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(icon, UiColorBackground(), 0);
    lv_obj_set_style_transform_scale(icon, LV_HOR_RES * (compact ? 192 : 384) / kDesignWidth, 0);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, LV_HOR_RES * (compact ? 8 : 25) / kDesignWidth,
                 -LV_HOR_RES * 8 / kDesignWidth);
    const int text_x = LV_HOR_RES * (compact ? 48 : 100) / kDesignWidth;
    const int padding = UiSx(8), gap = UiSy(3);
    const int text_w = width - text_x - padding;
    const auto* status_font = UiFont(UiFontRole::Caption);
    const int title_padding = compact ? UiSx(4) : padding;
    const int title_w = compact ? width - 2 * title_padding : text_w;
    const char* title_text = setting == 0 ? LangString_SETTINGS_SCREEN_REFRESH_TITLE : LangString_QUICK_FULL_REFRESH;
    if (setting == 1 && ScreenMeasureTextWidth(UiFont(), LangString_SETTINGS_SCREEN_FULL_REFRESH_COUNT) <= title_w) {
        title_text = LangString_SETTINGS_SCREEN_FULL_REFRESH_COUNT;
    }
    auto* title = Label(button, title_text);
    lv_obj_set_style_text_color(title, UiColorBackground(), 0);
    if (compact) {
        lv_obj_set_width(title, title_w);
        lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
    } else {
        ScreenFitLabel(title, title_w, height - 2 * padding - status_font->line_height - gap);
    }
    lv_obj_set_style_text_align(title, compact ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_update_layout(button);
    const int title_h = lv_obj_get_height(title);
    const int title_y = std::max(padding, std::min<int>(height / 5, height * 3 / 5 - gap - title_h));
    lv_obj_set_pos(title, compact ? title_padding : text_x, title_y);
    auto* value = Label(button, "");
    lv_obj_set_style_text_font(value, status_font, 0);
    lv_obj_set_style_text_color(value, UiColorBackground(), 0);
    lv_obj_set_size(value, setting == 1 ? title_w : text_w, status_font->line_height);
    lv_obj_set_style_text_align(value, setting == 1 ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(value, LV_LABEL_LONG_WRAP);
    const int value_y = std::max<int>(height * 3 / 5, title_y + title_h + gap);
    lv_obj_set_pos(value, setting == 1 ? title_padding : text_x, value_y);
    if (compact) {
        lv_obj_set_pos(icon, LV_HOR_RES * 8 / kDesignWidth, value_y);
    }
    return value;
}

static lv_obj_t* NativeIcon(lv_obj_t* parent, const lv_image_dsc_t* source) {
    auto* image = lv_image_create(parent);
    lv_image_set_src(image, source);
    lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(image, LV_OBJ_FLAG_FLOATING);
    return image;
}

static void DrawSliderIcon(lv_event_t* event) {
    auto* icon = static_cast<lv_obj_t*>(lv_event_get_target(event));
    auto* slider = lv_obj_get_parent(icon);
    auto* layer = lv_event_get_layer(event);
    lv_area_t icon_area, slider_area;
    lv_obj_get_coords(icon, &icon_area);
    lv_obj_get_coords(slider, &slider_area);
    const int fill_top = slider_area.y2 + 1 - lv_area_get_height(&slider_area) * lv_slider_get_value(slider) / 100;
    const auto clip = layer->_clip_area;
    const bool on = LightIsOn();
    lv_draw_image_dsc_t dsc;
    lv_draw_image_dsc_init(&dsc);
    dsc.src = lv_event_get_user_data(event);
    dsc.recolor_opa = LV_OPA_COVER;
    // 两段裁剪共用原尺寸透明轮廓，边界与无内边距的竖向滑条填充一致。
    for (bool filled : {false, true}) {
        lv_area_t part = icon_area;
        if (on) {
            if (filled) {
                part.y1 = std::max<int>(part.y1, fill_top);
            } else {
                part.y2 = std::min<int>(part.y2, fill_top - 1);
            }
        } else if (filled) {
            continue;
        }
        part.x1 = std::max(part.x1, clip.x1);
        part.x2 = std::min(part.x2, clip.x2);
        part.y1 = std::max(part.y1, clip.y1);
        part.y2 = std::min(part.y2, clip.y2);
        if (part.x1 > part.x2 || part.y1 > part.y2) {
            continue;
        }
        layer->_clip_area = part;
        dsc.recolor = filled ? UiColorBackground() : UiColorForeground();
        lv_draw_image(layer, &dsc, &icon_area);
    }
    layer->_clip_area = clip;
}

static lv_obj_t* Slider(lv_obj_t* parent, int x, int y, int width, int height, int value, bool warmth) {
    auto* slider = lv_slider_create(parent);
    lv_obj_remove_style_all(slider);
    lv_obj_set_pos(slider, x, y);
    lv_obj_set_size(slider, width, height);
    lv_slider_set_orientation(slider, LV_SLIDER_ORIENTATION_VERTICAL);
    lv_slider_set_range(slider, 0, 100);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, UiColorBackground(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(slider, 2, LV_PART_MAIN);
    lv_obj_set_style_border_post(slider, true, LV_PART_MAIN);
    lv_obj_set_style_border_color(slider, UiColorForeground(), LV_PART_MAIN);
    lv_obj_set_style_radius(slider, width / 5, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, UiColorForeground(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(slider, 0, LV_PART_INDICATOR);
    lv_obj_set_style_opa(slider, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_clear_flag(slider, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_clear_flag(slider, LV_OBJ_FLAG_SCROLLABLE);
    for (auto code : {LV_EVENT_VALUE_CHANGED, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST}) {
        lv_obj_add_event_cb(slider, LightChanged, code, nullptr);
    }
    const auto* mask = warmth ? &kQuickColorTempMask : &kQuickBrightnessMask;
    auto* icon = Box(slider, 0, 0, mask->header.w, mask->header.h);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(icon, LV_OBJ_FLAG_FLOATING);
    lv_obj_add_event_cb(icon, DrawSliderIcon, LV_EVENT_DRAW_MAIN, const_cast<lv_image_dsc_t*>(mask));
    lv_obj_align(icon, LV_ALIGN_BOTTOM_MID, 0, -UiSy(8));
    return slider;
}

void ScreenFrontlightShow() {
    if (!HomeIconDecoderReady()) {
        return;
    }
    if (UiInputQuickPanelBlocked() || s_ui.root || (BOARD_HAS_FRONTLIGHT && !Frontlight::GetInstance().initialized())) {
        return;
    }
    auto* root = Box(lv_layer_top(), 0, 0, LV_HOR_RES, LV_VER_RES);
    s_ui.root = root;
    s_window_modal.Bind(root, [](void*) { ScreenFrontlightHide(); });
    lv_obj_add_event_cb(
        root,
        [](lv_event_t*) {
            if (s_ui.timer) {
                lv_timer_delete(s_ui.timer);
            }
            if (auto* display = LVAdapterDisplay::Instance();
                display && display->GetBoundStatusBar().status_label == s_ui.panel_status_label) {
                auto status = s_ui.previous_status;
                if (status.status_label && !lv_obj_is_valid(status.status_label)) {
                    status = {};
                }
                display->BindStatusBar(status.status_label, status.notification_label, status.network_label,
                                       status.battery_label, status.battery_pct_label, status.mute_label);
            }
            ++s_balance_generation;
            s_ui = {};
        },
        LV_EVENT_DELETE, nullptr);
    lv_obj_add_event_cb(root, [](lv_event_t*) { ScreenFrontlightHide(); }, LV_EVENT_CLICKED, nullptr);
    if (auto* display = LVAdapterDisplay::Instance()) {
        s_ui.previous_status = display->GetBoundStatusBar();
    }
    const auto status = ScreenCreateStatusBar(root);
    s_ui.panel_status_label = status.status_label;
    lv_obj_set_style_bg_color(status.bar, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(status.bar, LV_OPA_COVER, 0);
    if (auto* display = LVAdapterDisplay::Instance()) {
        display->UpdateStatusBar(true);
    }
    const int width = LV_HOR_RES;
    const int panel_y = ScreenStatusBarHeight();
    const auto* status_font = UiFont(UiFontRole::Caption);
    if (!status_font) {
        status_font = UiFont();
    }
    const int margin = width * 40 / kDesignWidth;
    const int inset = std::max(6, width * 12 / kDesignWidth);
    const int available = LV_VER_RES - panel_y - 2 * margin;
    const int balance_h = std::max(status_font->line_height + UiSy(8), UiSy(28));
    const int minimum_h = 3 * status_font->line_height + 2 * inset + 4;
    const int maximum_h =
        BOARD_HAS_FRONTLIGHT ? (available - 3 * inset - balance_h) / 3 : (available - 2 * inset - balance_h) / 2;
    const int wifi_h = std::min(std::max<int>(width * 107 / kDesignWidth, minimum_h), std::max(minimum_h, maximum_h));
    const int slider_h = std::min(std::max(width * 249 / kDesignWidth, 2 * wifi_h + inset),
                                  available - 2 * inset - wifi_h - balance_h);
    const int content_h = BOARD_HAS_FRONTLIGHT ? slider_h : wifi_h;
    const int height = content_h + inset + wifi_h + inset + balance_h + 2 * margin;
    const int radius = width * 28 / kDesignWidth;
    auto* clip = Box(root, 0, panel_y, width, height);
    // 将顶部圆角移出矩形裁剪区，保留底部圆角和连续的两侧边框。
    auto* panel = Box(clip, 0, -radius, width, height + radius);
    lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(panel, UiColorForeground(), 0);
    lv_obj_set_style_border_width(panel, 2, 0);
    lv_obj_set_style_border_side(
        panel, static_cast<lv_border_side_t>(LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_RIGHT | LV_BORDER_SIDE_BOTTOM), 0);
    lv_obj_set_style_radius(panel, radius, 0);
    lv_obj_set_style_clip_corner(panel, true, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_EVENT_BUBBLE);
    const int top = radius + margin;
    const int slider_w = width * 122 / kDesignWidth;
    const int switch_w = BOARD_HAS_FRONTLIGHT ? width * 310 / kDesignWidth : width - 2 * margin;
    const int switch_x = BOARD_HAS_FRONTLIGHT ? width * 58 / kDesignWidth : margin;
    const int choice_w = BOARD_HAS_FRONTLIGHT ? switch_w : (width - 2 * switch_x - inset) / 2;
    const int interval_x = width - switch_x - choice_w;
    const int text_x = width * 100 / kDesignWidth;
    const int paw_edge = width * 80 / kDesignWidth;
    const int text_w = switch_w - text_x - paw_edge - inset;
    s_ui.wifi = Box(panel, switch_x, top, switch_w, wifi_h);
    lv_obj_set_style_bg_opa(s_ui.wifi, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.wifi, 2, 0);
    lv_obj_set_style_border_color(s_ui.wifi, UiColorForeground(), 0);
    lv_obj_set_style_radius(s_ui.wifi, wifi_h * 2 / 5, 0);
    HapticAttachClick(s_ui.wifi);
    lv_obj_add_event_cb(s_ui.wifi, ToggleWifi, LV_EVENT_CLICKED, nullptr);
    s_ui.wifi_icon = Label(s_ui.wifi, WifiNetworkSelected() ? FONT_AWESOME_WIFI : FONT_AWESOME_SIGNAL);
    lv_obj_set_style_text_font(s_ui.wifi_icon, &font_awesome_30_1, 0);
    lv_obj_set_style_transform_scale(s_ui.wifi_icon, width * 384 / kDesignWidth, 0);
    lv_obj_align(s_ui.wifi_icon, LV_ALIGN_LEFT_MID, width * 25 / kDesignWidth, -width * 8 / kDesignWidth);
    s_ui.wifi_title = Label(s_ui.wifi, WifiNetworkSelected() ? LangString_COMMON_WIFI : LangString_COMMON_CELLULAR_4G);
    lv_obj_set_style_text_font(s_ui.wifi_title, status_font, 0);
    lv_obj_set_pos(s_ui.wifi_title, text_x, wifi_h / 5);
    lv_obj_set_width(s_ui.wifi_title, text_w);
    lv_label_set_long_mode(s_ui.wifi_title, LV_LABEL_LONG_DOT);
    s_ui.wifi_status = Label(s_ui.wifi, "");
    lv_obj_set_pos(s_ui.wifi_status, text_x, wifi_h * 3 / 5);
    lv_obj_set_width(s_ui.wifi_status, text_w);
    lv_obj_set_style_text_font(s_ui.wifi_status, status_font, 0);
    lv_obj_set_height(s_ui.wifi_status, status_font->line_height);
    lv_label_set_long_mode(s_ui.wifi_status, LV_LABEL_LONG_DOT);
    s_ui.wifi_paw = NativeIcon(s_ui.wifi, &kQuickCatPawImage);
    lv_obj_set_size(s_ui.wifi_paw, paw_edge, paw_edge);
    lv_image_set_inner_align(s_ui.wifi_paw, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_align(s_ui.wifi_paw, LV_ALIGN_RIGHT_MID, -width * 4 / kDesignWidth, 0);
    if (BOARD_HAS_FRONTLIGHT) {
        s_ui.light_switch = Box(panel, switch_x, top + slider_h - wifi_h, switch_w, wifi_h);
        lv_obj_set_style_bg_opa(s_ui.light_switch, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_ui.light_switch, 2, 0);
        lv_obj_set_style_border_color(s_ui.light_switch, UiColorForeground(), 0);
        lv_obj_set_style_radius(s_ui.light_switch, wifi_h * 2 / 5, 0);
        HapticAttachClick(s_ui.light_switch);
        lv_obj_add_event_cb(s_ui.light_switch, ToggleLight, LV_EVENT_CLICKED, nullptr);
        s_ui.light_icon = NativeIcon(s_ui.light_switch, &kQuickBrightnessMask);
        lv_obj_align(s_ui.light_icon, LV_ALIGN_LEFT_MID, 6, -16);
        s_ui.light_title = Label(s_ui.light_switch, LangString_SETTINGS_FRONTLIGHT_TITLE);
        lv_obj_set_pos(s_ui.light_title, text_x, wifi_h / 5);
        s_ui.light_status = Label(s_ui.light_switch, "");
        lv_obj_set_style_text_font(s_ui.light_status, status_font, 0);
        lv_obj_set_pos(s_ui.light_status, text_x, wifi_h * 3 / 5);
        auto& light = Frontlight::GetInstance();
        const int slider_x = interval_x + (choice_w - 2 * slider_w - margin) / 2;
        s_ui.brightness = Slider(panel, slider_x, top, slider_w, slider_h, light.target_brightness(), false);
        s_ui.warmth = Slider(panel, slider_x + slider_w + margin, top, slider_w, slider_h, light.warmth(), true);
        RefreshLightSwitch();
    }
    const int choice_y = top + content_h + inset;
    s_ui.refresh_mode = ScreenSetting(panel, switch_x, choice_y, choice_w, wifi_h, 0);
    const int compact_w = (choice_w - inset) / 2;
    s_ui.refresh_interval = ScreenSetting(panel, interval_x, choice_y, compact_w, wifi_h, 1);
    s_ui.theme_mode = ScreenSetting(panel, interval_x + compact_w + inset, choice_y,
                                    choice_w - compact_w - inset, wifi_h, 2);
    const int balance_y = choice_y + wifi_h + inset;
    const int balance_left = switch_x;
    const int balance_right = width - switch_x;
    const int balance_gap = UiSx(8);
    const int title_w = ScreenMeasureTextWidth(UiFont(), LangString_QUICK_BALANCE);
    const int percent_w = std::max(ScreenMeasureTextWidth(status_font, "99.9%"),
                                   ScreenMeasureTextWidth(status_font, "<0.1%"));
    auto* balance_title = Label(panel, LangString_QUICK_BALANCE);
    lv_obj_set_pos(balance_title, balance_left, balance_y + (balance_h - UiFont()->line_height) / 2);
    s_ui.balance_percent = Label(panel, "--%");
    lv_obj_set_style_text_font(s_ui.balance_percent, status_font, 0);
    lv_obj_set_size(s_ui.balance_percent, percent_w, status_font->line_height);
    lv_obj_set_style_text_align(s_ui.balance_percent, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(s_ui.balance_percent, balance_right - percent_w,
                   balance_y + (balance_h - status_font->line_height) / 2);
    const int bar_h = std::clamp<int>(balance_h * 2 / 3, UiSy(12), UiSy(20));
    const int bar_x = balance_left + title_w + balance_gap;
    const int bar_w = std::max<int>(UiSx(40), balance_right - percent_w - balance_gap - bar_x);
    s_ui.balance_bar = lv_bar_create(panel);
    lv_obj_remove_style_all(s_ui.balance_bar);
    lv_obj_set_pos(s_ui.balance_bar, bar_x, balance_y + (balance_h - bar_h) / 2);
    lv_obj_set_size(s_ui.balance_bar, bar_w, bar_h);
    lv_bar_set_range(s_ui.balance_bar, 0, 1000);
    lv_bar_set_value(s_ui.balance_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_radius(s_ui.balance_bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(s_ui.balance_bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_color_t track = UiColorBackground();
    if constexpr (BOARD_DISPLAY_GRAY_LEVELS > 2) {
        track = UiThemeIsDark() ? lv_color_hex(0x555555) : lv_color_hex(0xC8C8C8);
    }
    lv_obj_set_style_bg_color(s_ui.balance_bar, track, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_ui.balance_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_ui.balance_bar, 2, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_ui.balance_bar, UiColorForeground(), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ui.balance_bar, UiColorForeground(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_ui.balance_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_clear_flag(s_ui.balance_bar, LV_OBJ_FLAG_CLICKABLE);
    RefreshScreenControls();
    RefreshWifi(nullptr);
    s_ui.timer = lv_timer_create(RefreshWifi, 1000, nullptr);
    if (auto* display = LVAdapterDisplay::Instance()) {
        display->RequestFullOnNextCommit();
    }
}

void ScreenFrontlightHide() {
    if (!s_ui.root) {
        return;
    }
    SaveLight();
    if (auto* display = LVAdapterDisplay::Instance()) {
        display->RequestFullOnNextCommit();
    }
    lv_obj_delete(s_ui.root);
    if (s_changed != nullptr) {
        s_changed();
    }
}

bool ScreenFrontlightIsVisible() {
    return s_ui.root != nullptr;
}

bool ScreenFrontlightOwnsDrag(int x, int y) {
    for (auto* slider : {s_ui.brightness, s_ui.warmth}) {
        if (!slider) {
            continue;
        }
        lv_area_t area;
        lv_obj_get_coords(slider, &area);
        if (x >= area.x1 && x <= area.x2 && y >= area.y1 && y <= area.y2) {
            return true;
        }
    }
    return false;
}
