#include <cstdio>
#include <cstring>
#include <esp_log.h>
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/apps/settings/settings_test/settings_test_battery_screen.h"
#include "assets/lang_config.h"
#include "boards/common/power/battery_gauge/battery_gauge.h"
#include "boards/common/power/cx25601n/cx25601n.h"
#include "sdkconfig.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/screen_common_nav.h"

static UiPageLifecycle s_page_lifecycle;

static constexpr const char* TAG = "SettingsTestBat";
static constexpr const char* kScreenId = "settings_test_battery";
static constexpr uint32_t kPollPeriodMs = 1000;
static constexpr lv_coord_t kRowH = UiSy(48);
static constexpr lv_coord_t kTitleW = UiSx(168);

struct SettingsTestBatRow {
    lv_obj_t* value = nullptr;
};

static lv_obj_t* s_scr = nullptr;
static lv_obj_t* s_body = nullptr;
static bool s_alive = false;

static SettingsTestBatRow s_gauge;
static SettingsTestBatRow s_soc;
static SettingsTestBatRow s_mode;
static SettingsTestBatRow s_chip;
static SettingsTestBatRow s_design;
static SettingsTestBatRow s_fcc;
static SettingsTestBatRow s_rm;
static SettingsTestBatRow s_soc_raw;
static SettingsTestBatRow s_volt;
static SettingsTestBatRow s_volt_range;
static SettingsTestBatRow s_curr;
static SettingsTestBatRow s_gauge_chg;
static SettingsTestBatRow s_vbus;
static SettingsTestBatRow s_chrg;
static SettingsTestBatRow s_chg_en;
static SettingsTestBatRow s_ichg;
static SettingsTestBatRow s_vreg;
static SettingsTestBatRow s_mismatch;

static bool s_have_volt = false;
static uint16_t s_volt_min = 0;
static uint16_t s_volt_max = 0;

static const char* ChrgStatUi(uint8_t stat) {
    switch (stat) {
        case CX25601N_CHG_STAT_NOT:
            return LangString_SETTINGS_TEST_BATTERY_CHG_NOT;
        case CX25601N_CHG_STAT_CC:
            return LangString_SETTINGS_TEST_BATTERY_CHG_CC;
        case CX25601N_CHG_STAT_CV:
            return LangString_SETTINGS_TEST_BATTERY_CHG_CV;
        case CX25601N_CHG_STAT_TOPOFF:
            return LangString_SETTINGS_TEST_BATTERY_CHG_TOPOFF;
        default:
            return LangString_COMMON_UNKNOWN;
    }
}

static const char* VbusStatUi(uint8_t stat) {
    switch (stat) {
        case 0:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_NONE;
        case 1:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_SDP;
        case 2:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_CDP;
        case 3:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_DCP;
        case 4:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_UNK_ADP;
        case 5:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_NONSTD;
        case 7:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_OTG;
        default:
            return LangString_SETTINGS_TEST_BATTERY_VBUS_ADP;
    }
}

static void SetValue(SettingsTestBatRow& row, const char* text) {
    if (!s_alive || row.value == nullptr || !lv_obj_is_valid(row.value)) {
        return;
    }
    const char* value = text != nullptr ? text : "--";
    if (std::strcmp(lv_label_get_text(row.value), value) != 0) {
        lv_label_set_text(row.value, value);
    }
}

static SettingsTestBatRow CreateRow(lv_obj_t* parent, const char* title) {
    SettingsTestBatRow out;

    lv_obj_t* row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, kRowH);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(row, 2, 0);
    lv_obj_set_style_border_color(row, UiColorForeground(), 0);
    lv_obj_set_style_pad_hor(row, 4, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 6, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title_lbl = lv_label_create(row);
    lv_label_set_text(title_lbl, title);
    lv_obj_set_width(title_lbl, kTitleW);
    lv_obj_set_height(title_lbl, lv_font_get_line_height(UiFont()));
    lv_label_set_long_mode(title_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(title_lbl, UiFont(), 0);
    lv_obj_set_style_text_color(title_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(title_lbl, LV_OBJ_FLAG_CLICKABLE);

    out.value = lv_label_create(row);
    lv_label_set_text(out.value, "…");
    lv_obj_set_flex_grow(out.value, 1);
    lv_obj_set_height(out.value, lv_font_get_line_height(UiFont()));
    lv_label_set_long_mode(out.value, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(out.value, UiFont(), 0);
    lv_obj_set_style_text_color(out.value, UiColorForeground(), 0);
    lv_obj_set_style_text_align(out.value, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_clear_flag(out.value, LV_OBJ_FLAG_CLICKABLE);

    return out;
}

static void TrackVoltage(uint16_t mv) {
    if (!s_have_volt) {
        s_volt_min = mv;
        s_volt_max = mv;
        s_have_volt = true;
    } else {
        if (mv < s_volt_min) {
            s_volt_min = mv;
        }
        if (mv > s_volt_max) {
            s_volt_max = mv;
        }
    }
}

static void Poll() {
    if (!s_alive) {
        return;
    }

    char buf[48];
    auto& gauge = BatteryGauge::GetInstance();

    int level = 0;
    bool charging = false;
    bool discharging = false;
    const bool ready = gauge.IsReady();
    #if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
    const auto sample = gauge.GetCachedSample();
    const bool gauge_ok = sample.mv != 0;
    level = sample.percent;
    #else
    BatteryGauge::Sample sample;
    const bool gauge_ok = ready && gauge.GetBatteryLevel(level, charging, discharging, &sample);
    #endif
    const bool chip = sample.chip_soc;
    const uint16_t mv = sample.mv;
    const int16_t ma = sample.ma;
    const char* unavailable = ready ? LangString_SETTINGS_TEST_READ_FAIL : "--";
    SetValue(s_gauge, ready ? gauge.GetModelName() : LangString_SETTINGS_TEST_NOT_DETECTED);
    const char* mode = chip ? LangString_SETTINGS_TEST_BATTERY_CHIP : LangString_SETTINGS_TEST_BATTERY_CURVE;
    SetValue(s_mode, ready || gauge_ok ? mode : "--");
    if (lv_obj_has_flag(lv_obj_get_parent(s_chip.value), LV_OBJ_FLAG_HIDDEN) == chip) {
        lv_obj_set_flag(lv_obj_get_parent(s_soc_raw.value), LV_OBJ_FLAG_HIDDEN, chip);
        for (auto* row : {&s_chip, &s_design, &s_fcc, &s_rm}) {
            lv_obj_set_flag(lv_obj_get_parent(row->value), LV_OBJ_FLAG_HIDDEN, !chip);
        }
    }

    auto show = [&](SettingsTestBatRow& row, unsigned value, const char* unit) {
        std::snprintf(buf, sizeof(buf), "%u%s", value, unit);
        SetValue(row, gauge_ok ? buf : "--");
    };
    show(s_soc, level, "%");
    int raw_pct = sample.percent;
    if (gauge_ok && !chip) {
        raw_pct = static_cast<int>(BatteryGauge::VoltageToPercent(mv, ma > 5) + 0.5f);
    }
    show(chip ? s_chip : s_soc_raw, raw_pct, "%");
    if (chip) {
        show(s_design, sample.design_mah, " mAh");
        show(s_fcc, sample.full_mah, " mAh");
        show(s_rm, sample.remaining_mah, " mAh");
    }
    const char* gauge_state = charging ? LangString_SETTINGS_TEST_BATTERY_CHARGING
                              : discharging ? LangString_SETTINGS_TEST_BATTERY_DISCHARGING
                                            : LangString_SETTINGS_TEST_BATTERY_IDLE_LOAD;
    SetValue(s_gauge_chg, ready && gauge_ok ? gauge_state : "--");
    if (mv) {
        TrackVoltage(mv);
        std::snprintf(buf, sizeof(buf), "%u mV", static_cast<unsigned>(mv));
        SetValue(s_volt, buf);
        std::snprintf(buf, sizeof(buf), "%u~%u Δ%u", static_cast<unsigned>(s_volt_min),
                      static_cast<unsigned>(s_volt_max), static_cast<unsigned>(s_volt_max - s_volt_min));
        SetValue(s_volt_range, buf);
    } else {
        SetValue(s_volt, unavailable);
        SetValue(s_volt_range, "--");
    }
    if (ready && mv) {
        std::snprintf(buf, sizeof(buf), "%+d mA", static_cast<int>(ma));
        SetValue(s_curr, buf);
    } else {
        SetValue(s_curr, unavailable);
    }

    bool cx_ok = cx25601n_is_ready();
    uint8_t chrg_stat = 0;
    uint8_t vbus_stat = 0;
    bool chg_en = false;
    uint32_t ichg_ma = 0;
    uint32_t vreg_mv = 0;
    bool have_chrg = false;
    bool have_vbus = false;

    if (!cx_ok) {
        #if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
        if (sample.charge == LiteChargeState::Unavailable) {
            SetValue(s_vbus, LangString_SETTINGS_TEST_NOT_DETECTED);
            SetValue(s_chrg, "--");
        } else {
            charging = sample.charge == LiteChargeState::Charging;
            discharging = sample.charge == LiteChargeState::Discharging;
            SetValue(s_vbus, discharging ? LangString_SETTINGS_TEST_BATTERY_VBUS_NONE
                                         : LangString_SETTINGS_TEST_BATTERY_VBUS_UNKNOWN_IN);
            SetValue(s_chrg, charging ? LangString_SETTINGS_TEST_BATTERY_CHARGING
                             : discharging ? LangString_SETTINGS_TEST_BATTERY_DISCHARGING
                                           : LangString_SETTINGS_TEST_BATTERY_FULL);
        }
        #else
        SetValue(s_vbus, LangString_SETTINGS_TEST_NOT_DETECTED);
        SetValue(s_chrg, "--");
        #endif
        SetValue(s_chg_en, "--");
        SetValue(s_ichg, "--");
        SetValue(s_vreg, "--");
    } else {
        have_vbus = (cx25601n_get_vbus_stat(&vbus_stat) == ESP_OK);
        have_chrg = (cx25601n_get_chrg_stat(&chrg_stat) == ESP_OK);
        const bool chip_active = have_chrg && (chrg_stat == CX25601N_CHG_STAT_CC || chrg_stat == CX25601N_CHG_STAT_CV ||
                                               chrg_stat == CX25601N_CHG_STAT_TOPOFF);
        // 初始化关了 DPDM：VBUS_STAT 常为 0，但芯片仍可充电；有充电流/STAT 时按有输入显示
        if (have_vbus) {
            if (vbus_stat == 0 && (chip_active || charging)) {
                SetValue(s_vbus, LangString_SETTINGS_TEST_BATTERY_VBUS_UNKNOWN_IN);
            } else {
                SetValue(s_vbus, VbusStatUi(vbus_stat));
            }
        } else {
            SetValue(s_vbus, LangString_SETTINGS_TEST_READ_FAIL);
        }
        SetValue(s_chrg, have_chrg ? ChrgStatUi(chrg_stat) : LangString_SETTINGS_TEST_READ_FAIL);

        if (cx25601n_is_charge_enabled(&chg_en) == ESP_OK) {
            SetValue(s_chg_en,
                     chg_en ? LangString_SETTINGS_TEST_BATTERY_EN_ON : LangString_SETTINGS_TEST_BATTERY_EN_OFF);
        } else {
            SetValue(s_chg_en, LangString_SETTINGS_TEST_READ_FAIL);
        }
        if (cx25601n_get_ichg_ma(&ichg_ma) == ESP_OK) {
            std::snprintf(buf, sizeof(buf), "%lu mA", static_cast<unsigned long>(ichg_ma));
            SetValue(s_ichg, buf);
        } else {
            SetValue(s_ichg, LangString_SETTINGS_TEST_READ_FAIL);
        }
        if (cx25601n_get_vreg_mv(&vreg_mv) == ESP_OK) {
            std::snprintf(buf, sizeof(buf), "%lu mV", static_cast<unsigned long>(vreg_mv));
            SetValue(s_vreg, buf);
        } else {
            SetValue(s_vreg, LangString_SETTINGS_TEST_READ_FAIL);
        }
    }

    // 表计电流判定 vs 充电芯片状态
    if (gauge_ok && cx_ok && have_chrg) {
        const bool chip_active = (chrg_stat == CX25601N_CHG_STAT_CC || chrg_stat == CX25601N_CHG_STAT_CV ||
                                  chrg_stat == CX25601N_CHG_STAT_TOPOFF);
        const bool chip_idle = (chrg_stat == CX25601N_CHG_STAT_NOT);
        const bool vbus_typed = have_vbus && (vbus_stat != 0);
        const bool power_present = vbus_typed || chip_active || charging;

        if (chip_active && !charging) {
            SetValue(s_mismatch, LangString_SETTINGS_TEST_BATTERY_MISMATCH_CHIP);
        } else if (charging && chip_idle) {
            SetValue(s_mismatch, LangString_SETTINGS_TEST_BATTERY_MISMATCH_GAUGE);
        } else if (vbus_typed && chip_idle && !charging) {
            SetValue(s_mismatch, LangString_SETTINGS_TEST_BATTERY_MISMATCH_NO_CHG);
        } else if (!power_present && (charging || chip_active)) {
            SetValue(s_mismatch, LangString_SETTINGS_TEST_BATTERY_MISMATCH_NO_IN);
        } else if (!vbus_typed && (charging || chip_active)) {
            SetValue(s_mismatch, LangString_SETTINGS_TEST_BATTERY_MATCH_DPDM);
        } else {
            SetValue(s_mismatch, LangString_SETTINGS_TEST_BATTERY_MATCH_OK);
        }
    } else {
        SetValue(s_mismatch, "--");
    }

    if (mv) {
        ESP_LOGD(TAG, "soc=%d%% raw=%d%% mv=%u(%u~%u) ma=%+d chg=%d cx=%s/%s en=%d", gauge_ok ? level : -1, gauge_ok ? raw_pct : -1,
                 static_cast<unsigned>(mv), static_cast<unsigned>(s_volt_min), static_cast<unsigned>(s_volt_max),
                 static_cast<int>(ma), charging ? 1 : 0,
                 have_vbus ? cx25601n_vbus_stat_str(vbus_stat) : "-",
                 have_chrg ? cx25601n_chrg_stat_str(chrg_stat) : "-", chg_en ? 1 : 0);
    }
}

static bool OnBatteryKey(const char* key) {
    return s_alive && SettingsHandleScrollKey(s_body, key);
}

static bool OnBatteryPageKey(const char* key, bool long_press) {
    if (!s_alive || !s_body) {
        return false;
    }
    if (!long_press) {
        return SettingsHandleScrollKey(s_body, key, true);
    }
    return true;
}

static void OnDeleted(lv_event_t* e) {
    if (lv_event_get_target(e) != s_scr) {
        return;
    }
    s_alive = false;
    s_scr = nullptr;
    s_body = nullptr;
    s_gauge = {};
    s_soc = {};
    s_mode = {};
    s_chip = {};
    s_design = {};
    s_fcc = {};
    s_rm = {};
    s_soc_raw = {};
    s_volt = {};
    s_volt_range = {};
    s_curr = {};
    s_gauge_chg = {};
    s_vbus = {};
    s_chrg = {};
    s_chg_en = {};
    s_ichg = {};
    s_vreg = {};
    s_mismatch = {};
    s_have_volt = false;
    s_volt_min = 0;
    s_volt_max = 0;
    ESP_LOGD(TAG, "battery test screen deleted");
}


lv_obj_t* SettingsTestBatteryScreen::Create() {
    ESP_LOGD(TAG, "create battery test screen");

    s_alive = false;
    s_have_volt = false;
    s_volt_min = 0;
    s_volt_max = 0;

    lv_obj_t* scr = lv_obj_create(nullptr);
    s_scr = scr;
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UiFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);
    lv_obj_add_event_cb(scr, OnDeleted, LV_EVENT_DELETE, nullptr);

    EpdStatusBar status = ScreenCreateStatusBar(scr);

    lv_obj_t* body = lv_obj_create(scr);
    s_body = body;
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, LV_HOR_RES, LV_VER_RES - status.height);
    lv_obj_align(body, LV_ALIGN_TOP_MID, 0, status.height);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(body, kSettingsContentPad, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(body, 0, 0);
    SettingsAttachPagedScroll(body);

    lv_obj_t* title = lv_label_create(body);
    lv_label_set_text(title, LangString_SETTINGS_TEST_BATTERY);
    lv_obj_set_style_text_font(title, UiFont(), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

    s_gauge = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_GAUGE);
    s_mode = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_MODE);
    s_soc = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_SOC);
    s_soc_raw = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_SOC_RAW);
    s_chip = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_CHIP);
    lv_obj_add_flag(lv_obj_get_parent(s_soc_raw.value), LV_OBJ_FLAG_HIDDEN);
    s_design = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_DESIGN);
    s_fcc = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_FCC);
    s_rm = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_RM);
    s_volt = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_VOLT);
    s_volt_range = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_VOLT_RANGE);
    s_curr = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_CURR);
    s_gauge_chg = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_GAUGE_STAT);
    s_vbus = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_VBUS);
    s_chrg = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_CHIP_CHG);
    s_chg_en = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_CHG_EN);
    s_ichg = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_ICHG);
    s_vreg = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_VREG);
    s_mismatch = CreateRow(body, LangString_SETTINGS_TEST_BATTERY_MATCH);

    ScreenSetIsHome(false);
    VkKeyScreenDesc keys{SettingsTestBatteryScreen::Create};
    keys.on_key = OnBatteryKey;
    keys.on_page_key = OnBatteryPageKey;
    VkKey_AttachScreen(scr, kScreenId, keys);

    s_alive = true;
    Poll();
    s_page_lifecycle.Bind(scr, {Poll, nullptr, nullptr, kPollPeriodMs});
    return scr;
}
