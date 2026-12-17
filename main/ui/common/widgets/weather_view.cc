#include <cstdio>
#include <cstring>
#include <ctime>
#include <esp_log.h>
#include "ui/common/widgets/weather_view.h"
#include "assets/lang_config.h"
#include "ui/common/drawing/rendering/home_icon_source.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

static constexpr lv_coord_t kMetaGap = UiSx(16);
static constexpr lv_coord_t kMetaSplitW = UiSx(2);
static constexpr lv_coord_t kWeatherIcon = UiSx(70);
static constexpr lv_coord_t kWeatherGap = UiSx(12);
static constexpr lv_coord_t kCalendarIconW = UiSx(62);
static constexpr lv_coord_t kCalendarIconH = UiSy(59);
static constexpr lv_coord_t kCalendarGap = UiSx(12);

static constexpr const char* TAG = "WeatherView";
static constexpr int kWeatherListenerCount = 2;
static WeatherUiListener s_weather_listeners[kWeatherListenerCount] = {};

static void NotifyWeatherListeners() {
    for (int i = 0; i < kWeatherListenerCount; ++i) {
        if (s_weather_listeners[i] != nullptr) {
            s_weather_listeners[i]();
        }
    }
}

bool WeatherView_Copy(WeatherUiView* out) {
    if (out == nullptr) {
        return false;
    }
    *out = WeatherUiView{};
    const WeatherSnap snap = WeatherCacheSnapshot();
    if (!snap.valid) {
        return false;
    }
    out->valid = true;
    out->has_temp = snap.has_temp;
    out->temp = snap.temp;
    strlcpy(out->text, WeatherView_LocalizedPhenomText(snap), sizeof(out->text));
    strlcpy(out->icon_code, snap.icon_code, sizeof(out->icon_code));
    strlcpy(out->lunar, snap.lunar, sizeof(out->lunar));
    return true;
}

void WeatherView_AddListener(WeatherUiListener cb) {
    if (cb == nullptr) {
        return;
    }
    for (int i = 0; i < kWeatherListenerCount; ++i) {
        if (s_weather_listeners[i] == cb) {
            return;
        }
    }
    for (int i = 0; i < kWeatherListenerCount; ++i) {
        if (s_weather_listeners[i] == nullptr) {
            s_weather_listeners[i] = cb;
            return;
        }
    }
    ESP_LOGW(TAG, "weather listener slots full");
}

void WeatherView_RemoveListener(WeatherUiListener cb) {
    if (cb == nullptr) {
        return;
    }
    for (int i = 0; i < kWeatherListenerCount; ++i) {
        if (s_weather_listeners[i] == cb) {
            s_weather_listeners[i] = nullptr;
        }
    }
}

void WeatherView_RequestEnsure() {
    WeatherRequestEnsure(WeatherView_Refresh);
}

void WeatherView_FormatLunarOrWeekday(char* out, size_t out_len, const char* lunar_zh) {
    if (out == nullptr || out_len == 0) {
        return;
    }
    out[0] = '\0';
    if (std::strcmp(LangCode, "zh-CN") == 0) {
        if (lunar_zh != nullptr) {
            strlcpy(out, lunar_zh, out_len);
        }
        return;
    }
    time_t now = time(nullptr);
    struct tm tm_info = {};
    if (localtime_r(&now, &tm_info) == nullptr) {
        return;
    }
    strlcpy(out, WeatherView_WeekdayShortName(tm_info.tm_wday), out_len);
}

const char* WeatherView_LocalizedPhenomText(const WeatherSnap& snap) {
    const WeatherPhenom* p = WeatherFindPhenom(snap.icon_code);
    if (p == nullptr && snap.text[0] != '\0') {
        if (const char* code = WeatherMapTextToCode(snap.text)) {
            p = WeatherFindPhenom(code);
        }
    }
    if (p == nullptr) {
        return snap.text;
    }
    return (std::strcmp(LangCode, "zh-CN") == 0) ? p->zh : p->en_day;
}

void WeatherView_Refresh() {
    if (!ScreenLvAsync([](void*) { NotifyWeatherListeners(); })) {
        ESP_LOGW(TAG, "operation=weather_refresh stage=ui_enqueue result=full");
    }
}

const char* WeatherView_WeekdayShortName(int wday) {
    switch (wday) {
        case 0:
            return LangString_HOME_WDAY_SUN;
        case 1:
            return LangString_HOME_WDAY_MON;
        case 2:
            return LangString_HOME_WDAY_TUE;
        case 3:
            return LangString_HOME_WDAY_WED;
        case 4:
            return LangString_HOME_WDAY_THU;
        case 5:
            return LangString_HOME_WDAY_FRI;
        case 6:
            return LangString_HOME_WDAY_SAT;
        default:
            return "";
    }
}

WeatherDateRow WeatherView_CreateDateRow(lv_obj_t* parent, const lv_font_t* font, const char* date_placeholder) {
    WeatherDateRow widgets;
    lv_obj_t* meta_row = lv_obj_create(parent);
    lv_obj_remove_style_all(meta_row);
    lv_obj_set_width(meta_row, LV_SIZE_CONTENT);
    lv_obj_set_height(meta_row, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(meta_row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(meta_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(meta_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(meta_row, kMetaGap, 0);
    lv_obj_clear_flag(meta_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(meta_row, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* date_row = lv_obj_create(meta_row);
    lv_obj_remove_style_all(date_row);
    lv_obj_set_size(date_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(date_row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(date_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(date_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(date_row, kCalendarGap, 0);
    lv_obj_clear_flag(date_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(date_row, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* cal_icon = lv_image_create(date_row);
    lv_image_set_src(cal_icon, HomeIconSource("A:ic_s_standby_calendar.spng"));
    lv_obj_set_size(cal_icon, kCalendarIconW, kCalendarIconH);
    lv_image_set_inner_align(cal_icon, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_clear_flag(cal_icon, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* date_col = lv_obj_create(date_row);
    lv_obj_remove_style_all(date_col);
    lv_obj_set_size(date_col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(date_col, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(date_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(date_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(date_col, 4, 0);
    lv_obj_clear_flag(date_col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(date_col, LV_OBJ_FLAG_CLICKABLE);

    widgets.date_lbl = lv_label_create(date_col);
    lv_label_set_text(widgets.date_lbl, date_placeholder);
    lv_obj_set_style_text_font(widgets.date_lbl, font, 0);
    lv_obj_set_style_text_color(widgets.date_lbl, UiColorForeground(), 0);
    lv_obj_set_style_text_align(widgets.date_lbl, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_clear_flag(widgets.date_lbl, LV_OBJ_FLAG_CLICKABLE);

    widgets.lunar_lbl = lv_label_create(date_col);
    lv_label_set_text(widgets.lunar_lbl, "");
    lv_obj_set_style_text_font(widgets.lunar_lbl, font, 0);
    lv_obj_set_style_text_color(widgets.lunar_lbl, UiColorForeground(), 0);
    lv_obj_set_style_text_align(widgets.lunar_lbl, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_clear_flag(widgets.lunar_lbl, LV_OBJ_FLAG_CLICKABLE);

    widgets.meta_split = lv_obj_create(meta_row);
    lv_obj_remove_style_all(widgets.meta_split);
    lv_obj_set_size(widgets.meta_split, kMetaSplitW, kWeatherIcon);
    lv_obj_set_style_bg_color(widgets.meta_split, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(widgets.meta_split, LV_OPA_COVER, 0);
    lv_obj_clear_flag(widgets.meta_split, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(widgets.meta_split, LV_OBJ_FLAG_HIDDEN);

    widgets.weather_row = lv_obj_create(meta_row);
    lv_obj_remove_style_all(widgets.weather_row);
    lv_obj_set_size(widgets.weather_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(widgets.weather_row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(widgets.weather_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(widgets.weather_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(widgets.weather_row, kWeatherGap, 0);
    lv_obj_clear_flag(widgets.weather_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(widgets.weather_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(widgets.weather_row, LV_OBJ_FLAG_HIDDEN);

    widgets.weather_icon = lv_image_create(widgets.weather_row);
    lv_obj_set_size(widgets.weather_icon, kWeatherIcon, kWeatherIcon);
    lv_image_set_inner_align(widgets.weather_icon, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_clear_flag(widgets.weather_icon, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* meta = lv_obj_create(widgets.weather_row);
    lv_obj_remove_style_all(meta);
    lv_obj_set_size(meta, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(meta, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(meta, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(meta, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(meta, 4, 0);
    lv_obj_clear_flag(meta, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(meta, LV_OBJ_FLAG_CLICKABLE);

    widgets.weather_text = lv_label_create(meta);
    lv_label_set_text(widgets.weather_text, "");
    lv_obj_set_style_text_font(widgets.weather_text, font, 0);
    lv_obj_set_style_text_color(widgets.weather_text, UiColorForeground(), 0);
    lv_obj_clear_flag(widgets.weather_text, LV_OBJ_FLAG_CLICKABLE);

    widgets.weather_temp = lv_label_create(meta);
    lv_label_set_text(widgets.weather_temp, "");
    lv_obj_set_style_text_font(widgets.weather_temp, font, 0);
    lv_obj_set_style_text_color(widgets.weather_temp, UiColorForeground(), 0);
    lv_obj_clear_flag(widgets.weather_temp, LV_OBJ_FLAG_CLICKABLE);
    widgets.row = meta_row;
    return widgets;
}
