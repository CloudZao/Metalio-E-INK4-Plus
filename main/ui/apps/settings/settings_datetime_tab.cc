#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <new>
#include <vector>
#include <esp_log.h>
#include "ui/apps/settings/settings_datetime_tab.h"
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "assets/lang_network.h"
#include "boards/common/board/board.h"
#include "infra/network/time/ntp_server.h"
#include "infra/time/time_service.h"
#include "sysmgmt/tasks/task_executor.h"
#include "sysmgmt/time/network_time.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/common/drawing/display.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_scrollbar.h"

static constexpr const char* TAG = "SettingsDateTime";

enum class DateTimeView : uint8_t { Main, EditTime, EditTimezone };

enum class DateTimeSaveKind { Time, Timezone };

struct DateTimeSave {
    DateTimeSaveKind kind;
    std::array<int, 5> fields{}; // 年、月、日、时、分的提交快照
    int offset = 0;
    bool ok = false;
    bool rtc_ok = true;
    std::atomic<bool> done{false};
};

struct SettingsDateTimeUi {
    lv_obj_t* root = nullptr;
    lv_obj_t* current_time = nullptr;
    lv_obj_t* auto_time = nullptr;
    lv_obj_t* current_tz = nullptr;
    lv_obj_t* field_labels[5] = {};
    DateTimeView view = DateTimeView::Main;
    std::array<int, 5> edit{2026, 1, 1, 0, 0};
    int locked_offset = 0;
    int draft_tz_offset = 0;
};

static constexpr int kTzOffsetsMinutes[] = {
    -12 * 60, -11 * 60, -10 * 60, -9 * 60 - 30, -9 * 60, -8 * 60, -7 * 60, -6 * 60, -5 * 60, -4 * 60,
    -3 * 60 - 30, -3 * 60, -2 * 60, -60, 0, 60, 2 * 60, 3 * 60, 3 * 60 + 30, 4 * 60, 4 * 60 + 30,
    5 * 60, 5 * 60 + 30, 5 * 60 + 45, 6 * 60, 6 * 60 + 30, 7 * 60, 8 * 60, 8 * 60 + 45, 9 * 60, 9 * 60 + 30,
    10 * 60, 10 * 60 + 30, 11 * 60, 12 * 60, 12 * 60 + 45, 13 * 60, 14 * 60,
};
static constexpr int kTzOffsetCount = sizeof(kTzOffsetsMinutes) / sizeof(kTzOffsetsMinutes[0]);

static SettingsDateTimeUi s_ui;
static UiPageLifecycle s_page;
static std::vector<std::shared_ptr<DateTimeSave>> s_saves;
static std::shared_ptr<const TimeSyncRequest> s_sync;
static std::shared_ptr<const AutoTimeSettingRequest> s_auto_save;
static bool s_step_changed = false;
static lv_obj_t* s_tz_rows[kTzOffsetCount] = {};

static void BuildMainView();
static void BuildEditTimeView();
static void BuildEditTimezoneView();
static void RefreshMainDynamic();
static void RefreshTimezoneSelection();
static void SubmitSave(DateTimeSaveKind kind);

static void FormatOffset(int offset_seconds, char* buffer, size_t size, bool with_beijing) {
    const char sign = offset_seconds < 0 ? '-' : '+';
    const int magnitude = offset_seconds < 0 ? -offset_seconds : offset_seconds;
    const int hours = magnitude / 3600;
    const int minutes = (magnitude / 60) % 60;
    if (with_beijing && offset_seconds == 8 * 3600) {
        std::snprintf(buffer, size, "UTC%c%02d:%02d (%s)", sign, hours, minutes, LangString_SETTINGS_DATETIME_BEIJING);
    } else {
        std::snprintf(buffer, size, "UTC%c%02d:%02d", sign, hours, minutes);
    }
}

static void FormatLocalNow(char* buffer, size_t size) {
    const time_t now = time(nullptr);
    struct tm local = {};
    if (!localtime_r(&now, &local) || local.tm_year + 1900 < 2000) {
        std::snprintf(buffer, size, "--");
        return;
    }
    if (LangCode && std::strcmp(LangCode, "zh-CN") == 0) {
        std::snprintf(buffer, size, "%04d年%02d月%02d日 %02d:%02d", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                      local.tm_hour, local.tm_min);
    } else {
        std::snprintf(buffer, size, "%04d-%02d-%02d %02d:%02d", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                      local.tm_hour, local.tm_min);
    }
}

static void ShowView(DateTimeView view) {
    if (!s_ui.root) {
        return;
    }
    lv_obj_clean(s_ui.root);
    s_ui.current_time = nullptr;
    s_ui.auto_time = nullptr;
    s_ui.current_tz = nullptr;
    for (auto& label : s_ui.field_labels) {
        label = nullptr;
    }
    for (auto& row : s_tz_rows) {
        row = nullptr;
    }
    s_ui.view = view;
    if (view == DateTimeView::EditTime) {
        BuildEditTimeView();
    } else if (view == DateTimeView::EditTimezone) {
        BuildEditTimezoneView();
    } else {
        BuildMainView();
    }
}

static void SetListRowTitle(lv_obj_t* row, const char* text) {
    if (!row) {
        return;
    }
    auto* title = lv_obj_get_child(row, 0);
    if (title && lv_obj_check_type(title, &lv_label_class) && std::strcmp(lv_label_get_text(title), text) != 0) {
        lv_label_set_text(title, text);
    }
}

static void RefreshMainDynamic() {
    if (s_ui.view != DateTimeView::Main || !s_ui.root) {
        return;
    }
    char text[64];
    FormatLocalNow(text, sizeof(text));
    if (s_ui.current_time) {
        SetListRowTitle(s_ui.current_time, text);
    }
    FormatOffset(NtpServer::GetInstance().UtcOffset(), text, sizeof(text), true);
    if (s_ui.current_tz) {
        SetListRowTitle(s_ui.current_tz, text);
    }

    const bool auto_time = TimeServiceAutoTimeEnabled();
    if (s_ui.auto_time) {
        lv_obj_set_state(s_ui.auto_time, LV_STATE_CHECKED, auto_time);
    }
}

static void RefreshStatusClock() {
    if (auto* display = Board::GetInstance().GetDisplay()) {
        display->UpdateStatusBar(true);
    }
}

static void SubmitSave(DateTimeSaveKind kind) try {
    auto job = std::make_shared<DateTimeSave>();
    job->kind = kind;
    job->fields = s_ui.edit;
    job->offset = kind == DateTimeSaveKind::Time ? s_ui.locked_offset : s_ui.draft_tz_offset;
    s_saves.push_back(job);
    bool scheduled = false;
    try {
        scheduled = TaskExecutor::Schedule([job] {
            try {
                if (job->kind == DateTimeSaveKind::Time) {
                    const auto& f = job->fields;
                    job->ok = TimeServiceSetLocalCivilTime(f[0], f[1], f[2], f[3], f[4], job->offset, &job->rtc_ok);
                } else {
                    job->ok = NtpServer::GetInstance().SetTimezone(job->offset);
                }
            } catch (const std::bad_alloc&) {
                ESP_LOGE(TAG, "operation=save result=no_memory");
            }
            job->done.store(true, std::memory_order_release);
        }, TaskDomain::Storage);
    } catch (...) {
        s_saves.pop_back();
        throw;
    }
    if (scheduled) {
        return;
    }
    s_saves.pop_back();
    ESP_LOGE(TAG, "operation=save stage=schedule result=failed");
    ScreenShowToast(LangString_COMMON_SAVE_FAILED);
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=save stage=prepare result=no_memory");
    ScreenShowToast(LangString_COMMON_SAVE_FAILED);
}

static void PollDateTimePage() {
    if (s_auto_save && s_auto_save->done.load(std::memory_order_acquire)) {
        if (!s_auto_save->ok) {
            ScreenShowToast(LangString_COMMON_SAVE_FAILED);
        }
        s_auto_save.reset();
    }
    for (auto it = s_saves.begin(); it != s_saves.end();) {
        const auto& job = *it;
        if (!job->done.load(std::memory_order_acquire)) {
            ++it;
            continue;
        }
        if (!job->ok) {
            ScreenShowToast(LangString_COMMON_SAVE_FAILED);
        } else if (!job->rtc_ok) {
            ScreenShowToast(LangString_SETTINGS_DATETIME_SET_RTC_WARN);
        }
        RefreshStatusClock();
        it = s_saves.erase(it);
    }
    if (s_ui.view == DateTimeView::EditTimezone && s_saves.empty() &&
        s_ui.draft_tz_offset != NtpServer::GetInstance().UtcOffset()) {
        s_ui.draft_tz_offset = NtpServer::GetInstance().UtcOffset();
        RefreshTimezoneSelection();
    }
    if (s_sync && s_sync->done.load(std::memory_order_acquire)) {
        const char* text = nullptr;
        switch (s_sync->result) {
            case TimeSyncResult::Ok: text = LangString_SETTINGS_DATETIME_SYNC_TIME_OK; break;
            case TimeSyncResult::WifiOff: text = LangString_WIFI_DISABLED_RETRY; break;
            case TimeSyncResult::CellularOff: text = LangString_CELLULAR_DISABLED; break;
            case TimeSyncResult::NetworkTimeout: text = LangString_COMMON_CONNECT_TIMEOUT; break;
            case TimeSyncResult::ConfigMode: text = LangString_COMMON_NO_NETWORK; break;
            case TimeSyncResult::Failed: text = LangString_SETTINGS_DATETIME_SYNC_FAIL; break;
            case TimeSyncResult::Cancelled: break;
        }
        if (text) {
            ScreenShowToast(text);
        }
        s_sync.reset();
        RefreshStatusClock();
    }
    RefreshMainDynamic();
}

static void RequestCalibration(bool force) {
    if (s_sync && !s_sync->done.load(std::memory_order_acquire)) {
        return;
    }
    s_sync = TimeServiceRequestNetworkSync(force);
    if (!s_sync) {
        ScreenShowToast(LangString_SETTINGS_DATETIME_SYNC_FAIL);
    }
}

static void OnAutoTimeClicked(lv_event_t* e) {
    const bool enable = lv_obj_has_state(lv_event_get_current_target_obj(e), LV_STATE_CHECKED);
    if (TimeServiceAutoTimeEnabled() == enable) {
        return;
    }
    s_auto_save = TimeServiceSetAutoTimeEnabledAsync(enable);
    if (!s_auto_save) {
        ScreenShowToast(LangString_COMMON_SAVE_FAILED);
    }
    if (enable && s_auto_save) {
        RequestCalibration(false);
    }
    RefreshMainDynamic();
}

static void OnSyncNowClicked(lv_event_t*) {
    RequestCalibration(true);
}

static void OnManualTimeClicked(lv_event_t*) {
    if (TimeServiceAutoTimeEnabled()) {
        ScreenShowToast(LangString_SETTINGS_DATETIME_MANUAL_DISABLED);
        return;
    }
    const time_t now = time(nullptr);
    struct tm local = {};
    if (!localtime_r(&now, &local)) {
        return;
    }
    s_ui.locked_offset = NtpServer::GetInstance().UtcOffset();
    s_ui.edit[0] = local.tm_year + 1900;
    if (s_ui.edit[0] < 2000 || s_ui.edit[0] > 2099) {
        s_ui.edit[0] = 2026;
    }
    s_ui.edit[1] = local.tm_mon + 1;
    s_ui.edit[2] = local.tm_mday;
    s_ui.edit[3] = local.tm_hour;
    s_ui.edit[4] = local.tm_min;
    const int max_day = TimeServiceDaysInMonth(s_ui.edit[0], s_ui.edit[1]);
    if (s_ui.edit[2] > max_day) {
        s_ui.edit[2] = max_day;
    }
    ShowView(DateTimeView::EditTime);
}

static void OnManualTimezoneClicked(lv_event_t*) {
    s_ui.draft_tz_offset = NtpServer::GetInstance().UtcOffset();
    ShowView(DateTimeView::EditTimezone);
}

static void BuildMainView() {
    auto* time_section = SettingsCreateSection(s_ui.root, LangString_COMMON_TIME);
    auto* time_group = SettingsCreateListGroup(time_section);
    char text[64];
    FormatLocalNow(text, sizeof(text));
    s_ui.current_time = SettingsCreateListRow(time_group, text, "");
    s_ui.auto_time = SettingsCreateToggle(time_group, LangString_SETTINGS_DATETIME_AUTO_TIME, OnAutoTimeClicked);
    SettingsCreateListRow(time_group, LangString_SETTINGS_DATETIME_MANUAL_TIME, "", OnManualTimeClicked);
    SettingsCreateListRow(time_group, LangString_SETTINGS_DATETIME_SYNC_NOW, "", OnSyncNowClicked);
    SettingsCreateSectionHint(time_section, LangString_SETTINGS_DATETIME_AUTO_TIME_HINT);

    auto* tz_section = SettingsCreateSection(s_ui.root, LangString_SETTINGS_DATETIME_CURRENT_TZ);
    auto* tz_group = SettingsCreateListGroup(tz_section);
    FormatOffset(NtpServer::GetInstance().UtcOffset(), text, sizeof(text), true);
    s_ui.current_tz = SettingsCreateListRow(tz_group, text, "");
    SettingsCreateListRow(tz_group, LangString_SETTINGS_DATETIME_MANUAL_TZ, "", OnManualTimezoneClicked);

    RefreshMainDynamic();
}

static void ClampEditDay() {
    const int max_day = TimeServiceDaysInMonth(s_ui.edit[0], s_ui.edit[1]);
    if (s_ui.edit[2] > max_day) {
        s_ui.edit[2] = max_day;
    }
}

static void RefreshEditTimeLabels() {
    ClampEditDay();
    for (size_t i = 0; i < s_ui.edit.size(); ++i) {
        char text[16];
        std::snprintf(text, sizeof(text), i == 0 ? "%04d" : "%02d", s_ui.edit[i]);
        lv_label_set_text(s_ui.field_labels[i], text);
    }
}

static void OnStepClicked(lv_event_t* e) {
    const auto code = lv_event_get_code(e);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_step_changed) {
            s_step_changed = false;
            SubmitSave(DateTimeSaveKind::Time);
        }
        return;
    }
    const intptr_t data = reinterpret_cast<intptr_t>(lv_event_get_user_data(e));
    const int field = static_cast<int>(data >> 8);
    const int delta = (data & 0xff) == 1 ? 1 : -1;
    const auto previous = s_ui.edit;
    const int minimum[] = {2000, 1, 1, 0, 0};
    const int maximum[] = {2099, 12, TimeServiceDaysInMonth(s_ui.edit[0], s_ui.edit[1]), 23, 59};
    int& value = s_ui.edit[field];
    value += delta;
    if (value < minimum[field]) {
        value = maximum[field];
    } else if (value > maximum[field]) {
        value = minimum[field];
    }
    RefreshEditTimeLabels();
    s_step_changed |= s_ui.edit != previous;
}

static void AddStepButton(lv_obj_t* row, const char* symbol, int field_index, int plus) {
    auto* button = lv_button_create(row);
    auto* label = lv_label_create(button);
    lv_label_set_text(label, symbol);
    SettingsStyleBrightnessButton(button);
    lv_obj_set_size(button, kSettingsRoundButtonSize, kSettingsRoundButtonSize);
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_ext_click_area(button, UiSx(6));
    lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    HapticAttachClick(button);
    for (auto code : {LV_EVENT_PRESSED, LV_EVENT_LONG_PRESSED_REPEAT, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST}) {
        lv_obj_add_event_cb(button, OnStepClicked, code, reinterpret_cast<void*>((field_index << 8) | plus));
    }
}

static lv_obj_t* CreateStepperRow(lv_obj_t* group, const char* title, int field_index) {
    auto* row = SettingsCreateListRow(group, title, "");
    AddStepButton(row, LangString_SETTINGS_FRONTLIGHT_BRIGHTNESS_DEC, field_index, 0);
    auto* value = lv_label_create(row);
    lv_label_set_text(value, "");
    lv_obj_set_width(value, LV_SIZE_CONTENT);
    lv_obj_set_style_min_width(value, UiSx(56), 0);
    lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(value, UiFont(UiFontRole::Emphasis), 0);
    s_ui.field_labels[field_index] = value;
    AddStepButton(row, LangString_SETTINGS_FRONTLIGHT_BRIGHTNESS_INC, field_index, 1);
    return row;
}

static void BuildEditTimeView() {
    auto* section = SettingsCreateSection(s_ui.root, LangString_SETTINGS_DATETIME_MANUAL_TIME);
    auto* group = SettingsCreateListGroup(section);
    const char* titles[] = {LangString_SETTINGS_DATETIME_YEAR, LangString_SETTINGS_DATETIME_MONTH,
                            LangString_SETTINGS_DATETIME_DAY, LangString_SETTINGS_DATETIME_HOUR,
                            LangString_SETTINGS_DATETIME_MINUTE};
    for (int i = 0; i < 5; ++i) {
        CreateStepperRow(group, titles[i], i);
    }
    RefreshEditTimeLabels();
}

static void RefreshTimezoneSelection() {
    for (int i = 0; i < kTzOffsetCount; ++i) {
        if (s_tz_rows[i]) {
            SettingsSetListRowCurrent(s_tz_rows[i], kTzOffsetsMinutes[i] * 60 == s_ui.draft_tz_offset);
        }
    }
}

static void OnTimezoneOptionClicked(lv_event_t* e) {
    const int minutes = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    const int offset = minutes * 60;
    if (offset == s_ui.draft_tz_offset) {
        return;
    }
    s_ui.draft_tz_offset = offset;
    RefreshTimezoneSelection();
    SubmitSave(DateTimeSaveKind::Timezone);
}

static void BuildEditTimezoneView() {
    auto* section = SettingsCreateSection(s_ui.root, LangString_SETTINGS_DATETIME_MANUAL_TZ);
    auto* group = SettingsCreateListGroup(section);
    for (int i = 0; i < kTzOffsetCount; ++i) {
        char text[48];
        FormatOffset(kTzOffsetsMinutes[i] * 60, text, sizeof(text), true);
        s_tz_rows[i] = SettingsCreateListRow(group, text, "", OnTimezoneOptionClicked,
                                             static_cast<intptr_t>(kTzOffsetsMinutes[i]), false);
    }
    RefreshTimezoneSelection();
    lv_obj_t* current = nullptr;
    for (int i = 0; i < kTzOffsetCount; ++i) {
        if (s_tz_rows[i] && kTzOffsetsMinutes[i] * 60 == s_ui.draft_tz_offset) {
            current = s_tz_rows[i];
            break;
        }
    }
    SettingsScrollToListRow(s_ui.root, current);
    ScreenScrollbarShow(s_ui.root);
}

void SettingsDateTimeTab_Build(lv_obj_t* page) {
    s_ui = {};
    s_ui.root = page;
    s_page.Bind(page, {PollDateTimePage, nullptr, SettingsDateTimeTab_Reset, 200}, true);
    BuildMainView();
}

void SettingsDateTimeTab_Reset() {
    s_page.Unbind();
    // 后台任务持有提交快照，离页只释放界面引用，不中断已接受的保存。
    s_saves.clear();
    s_sync.reset();
    s_auto_save.reset();
    s_step_changed = false;
    s_ui = {};
    for (auto& row : s_tz_rows) {
        row = nullptr;
    }
}

bool SettingsDateTimeTab_Back() {
    if (s_ui.view == DateTimeView::Main || !s_ui.root) {
        return false;
    }
    ShowView(DateTimeView::Main);
    return true;
}
