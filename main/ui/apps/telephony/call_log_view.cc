#include <cstdio>
#include <ctime>
#include <new>
#include <string>
#include <string_view>
#include <esp_log.h>
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "business/telephony/call_log.h"
#include "business/telephony/phone_contacts.h"
#include "ui/apps/telephony/phone_views.h"
#include "ui/common/drawing/font/font_awesome.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/weather_view.h"

static constexpr lv_coord_t kPad = UiSx(14);
static constexpr lv_coord_t kFilterTop = UiSy(12);
static constexpr lv_coord_t kFilterH = UiSy(32);
static constexpr lv_coord_t kFilterW = UiSx(76);
static constexpr lv_coord_t kRowH = UiSy(76);
static constexpr lv_coord_t kAvatar = UiSx(40);
static constexpr lv_coord_t kCallBtn = UiSx(40);
static constexpr lv_coord_t kArrow = UiSx(11);

struct PhoneCallLogUi {
    lv_obj_t* list = nullptr;   // 通话记录分页视口
    lv_obj_t* filters[2] = {};  // 通话记录筛选按钮
    lv_coord_t list_w = 0;      // 列表可用宽度
};

static PhoneCallLogUi s_ui;
static CallLogList s_log;            // 持有不可变通话记录快照
static PhoneContactList s_contacts;  // 持有不可变联系人快照
static bool s_missed_only = false;
static uint32_t s_seen_log = UINT32_MAX;
static uint32_t s_seen_contacts = UINT32_MAX;

// 忽略非数字字符，只比较末 11 位；不构造临时字符串。
static bool PhoneNumbersMatch(std::string_view left, std::string_view right) {
    size_t l = left.size();
    size_t r = right.size();
    for (unsigned digits = 0; digits < 11; ++digits) {
        while (l && (left[l - 1] < '0' || left[l - 1] > '9')) {
            --l;
        }
        while (r && (right[r - 1] < '0' || right[r - 1] > '9')) {
            --r;
        }
        if (!l || !r) {
            return l == r;
        }
        if (left[--l] != right[--r]) {
            return false;
        }
    }
    return true;
}

static const char* NameFor(const char* number) {
    for (const auto& contact : *s_contacts) {
        if (!contact.name.empty() && PhoneNumbersMatch(contact.number, number)) {
            return contact.name.c_str();
        }
    }
    return "";
}

// 整次列表重建使用同一个本地日期分界。
static std::time_t RecentCallStart() {
    const std::time_t now = std::time(nullptr);
    std::tm midnight{};
    localtime_r(&now, &midnight);
    midnight.tm_hour = midnight.tm_min = midnight.tm_sec = 0;
    return std::mktime(&midnight) - 6 * 86400;
}

static void FormatTime(int64_t epoch, std::time_t recent_start, char* out, size_t size) {
    if (epoch < kCallLogMinValidEpoch) {
        out[0] = '\0';
        return;
    }
    const std::time_t call_time = static_cast<std::time_t>(epoch);
    std::tm date{};
    localtime_r(&call_time, &date);
    if (call_time >= recent_start) {
        std::snprintf(out, size, "%s", WeatherView_WeekdayShortName(date.tm_wday));
    } else {
        std::snprintf(out, size, LangString_HOME_DATE_FMT, date.tm_mon + 1, date.tm_mday);
    }
}

static void OnCallClicked(lv_event_t* e) {
    const size_t index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(e));
    if (s_log && index < s_log->size()) {
        PhoneShellDial((*s_log)[index].number);
    }
}

// 已拨画右上箭头，已接画左下箭头；单条折线回描，避免多个控件
static void CreateArrow(lv_obj_t* parent, bool outgoing, lv_coord_t x, lv_coord_t y) {
    static const lv_point_precise_t kOut[] = {{4, 0}, {kArrow, 0}, {kArrow, kArrow - 4}, {kArrow, 0}, {0, kArrow}};
    static const lv_point_precise_t kIn[] = {{0, 4}, {0, kArrow}, {kArrow - 4, kArrow}, {0, kArrow}, {kArrow, 0}};
    lv_obj_t* line = lv_line_create(parent);
    lv_line_set_points(line, outgoing ? kOut : kIn, 5);
    lv_obj_set_style_line_width(line, 2, 0);
    lv_obj_set_style_line_color(line, UiColorForeground(), 0);
    lv_obj_set_pos(line, x, y);
}

static void CreateMissedTag(lv_obj_t* parent, lv_coord_t x, lv_coord_t y) {
    lv_obj_t* tag = lv_obj_create(parent);
    lv_obj_remove_style_all(tag);
    lv_obj_set_size(tag, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(tag, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(tag, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(tag, UiSx(5), 0);
    lv_obj_set_style_pad_hor(tag, UiSx(6), 0);
    lv_obj_set_style_pad_ver(tag, UiSy(1), 0);
    lv_obj_set_pos(tag, x, y);
    lv_obj_t* label = lv_label_create(tag);
    lv_label_set_text(label, LangString_PHONE_FILTER_MISSED);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_set_style_text_color(label, UiColorBackground(), 0);
}

static void CreateRow(lv_obj_t* list, size_t index, lv_coord_t row_y, int count, std::time_t recent_start) {
    const CallLogEntry& entry = (*s_log)[index];
    const lv_coord_t width = s_ui.list_w;
    const char* name = NameFor(entry.number);
    lv_obj_t* parent = PhoneCreateListRow(list, name, width, kRowH, row_y, kPad, kAvatar);

    char time_text[32];
    FormatTime(entry.start_epoch, recent_start, time_text, sizeof(time_text));
    lv_obj_t* call = PhoneCreateListCallButton(parent, width - kPad - kCallBtn, (kRowH - kCallBtn) / 2,
                                               kCallBtn, OnCallClicked,
                                               reinterpret_cast<void*>(static_cast<uintptr_t>(index)));
    lv_obj_t* time_lbl = lv_label_create(parent);
    lv_label_set_text(time_lbl, time_text);
    lv_obj_set_style_text_font(time_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_align_to(time_lbl, call, LV_ALIGN_OUT_LEFT_MID, -UiSx(10), 0);

    const lv_coord_t text_x = kPad + kAvatar + UiSx(10);
    const lv_coord_t text_w = width - text_x - kPad - kCallBtn - UiSx(110);
    const bool missed = entry.direction == CallLogDirection::Missed;
    PhoneCreateListTitle(parent, *name == '\0' ? PhoneFormatNumber(entry.number).c_str() : name,
                         text_x, UiSy(10), text_w);

    const lv_coord_t sub_y = kRowH / 2 + UiSy(4);
    char sub[32];
    if (missed) {
        CreateMissedTag(parent, text_x, sub_y);
        if (count > 1) {
            std::snprintf(sub, sizeof(sub), "(%d)", count);
            lv_obj_t* count_label = lv_label_create(parent);
            lv_label_set_text(count_label, sub);
            lv_obj_set_style_text_font(count_label, UiFont(UiFontRole::Caption), 0);
            lv_obj_set_pos(count_label, text_x + UiSx(64), sub_y);
        }
    } else {
        const bool outgoing = entry.direction == CallLogDirection::Outgoing;
        const lv_font_t* font = UiFont(UiFontRole::Caption);
        CreateArrow(parent, outgoing, text_x, sub_y + (font->line_height - kArrow) / 2);
        if (count > 1) {
            std::snprintf(sub, sizeof(sub), "%s (%d)", outgoing ? LangString_PHONE_DIR_OUT : LangString_PHONE_DIR_IN,
                          count);
        } else {
            std::snprintf(sub, sizeof(sub), "%s", outgoing ? LangString_PHONE_DIR_OUT : LangString_PHONE_DIR_IN);
        }
        lv_obj_t* label = lv_label_create(parent);
        lv_label_set_text(label, sub);
        lv_obj_set_style_text_font(label, font, 0);
        lv_obj_set_pos(label, text_x + kArrow + UiSx(10), sub_y);
    }

    PhoneCreateListDivider(parent, kPad, kRowH - 1, width - 2 * kPad);
}

static void RefreshFilters() {
    for (int i = 0; i < 2; ++i) {
        lv_obj_t* btn = s_ui.filters[i];
        const bool active = (i == 1) == s_missed_only;
        lv_obj_set_style_bg_color(btn, active ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(btn, 0), active ? UiColorBackground() : UiColorForeground(), 0);
    }
}

static void Rebuild(bool reset_scroll) {
    s_contacts = PhoneContactsGet();
    s_log = CallLogGet();
    const int32_t scroll_y = reset_scroll ? 0 : lv_obj_get_scroll_y(s_ui.list);
    lv_obj_clean(s_ui.list);
    lv_obj_scroll_to_y(s_ui.list, 0, LV_ANIM_OFF);
    RefreshFilters();
    const std::time_t recent_start = s_log->empty() ? 0 : RecentCallStart();
    size_t row = 0;
    for (size_t index = 0; index < s_log->size();) {
        const auto& entry = (*s_log)[index];
        if (s_missed_only && entry.direction != CallLogDirection::Missed) {
            ++index;
            continue;
        }
        int count = 1;
        size_t next = index + 1;
        for (; next < s_log->size(); ++next) {
            const auto& candidate = (*s_log)[next];
            if (s_missed_only && candidate.direction != CallLogDirection::Missed) {
                continue;
            }
            if (candidate.direction != entry.direction || !PhoneNumbersMatch(entry.number, candidate.number)) {
                break;
            }
            ++count;
        }
        CreateRow(s_ui.list, index, static_cast<lv_coord_t>(row * kRowH), count, recent_start);
        ++row;
        index = next;
    }
    if (row == 0) {
        PhoneCreateEmptyHint(s_ui.list, LangString_PHONE_CALLS_EMPTY);
        return;
    }
    PhoneRestoreListScroll(s_ui.list, scroll_y);
}

static void OnFilterClicked(lv_event_t* e) try {
    const bool missed = reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)) != 0;
    if (missed != s_missed_only) {
        s_missed_only = missed;
        Rebuild(true);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE("PhoneCallLogUi", "operation=update_ui result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

static lv_obj_t* CreateFilter(lv_obj_t* parent, const char* text, bool missed, lv_coord_t x) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, kFilterW, kFilterH);
    lv_obj_set_pos(btn, x, kFilterTop);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, OnFilterClicked, LV_EVENT_CLICKED,
                        reinterpret_cast<void*>(static_cast<uintptr_t>(missed)));
    lv_obj_t* label = lv_label_create(btn);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_center(label);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return btn;
}

void CallLogViewCreate(const PhoneViewArea& area) {
    s_ui = {};
    s_missed_only = false;
    CallLogRequestLoad();
    PhoneContactsRequestLoad();

    s_ui.filters[0] = CreateFilter(area.root, LangString_CLOUD_TAB_ALL, false, kPad);
    s_ui.filters[1] = CreateFilter(area.root, LangString_PHONE_FILTER_MISSED, true, kPad + kFilterW + UiSx(8));
    s_ui.list_w = area.width;
    const lv_coord_t line_y = kFilterTop + kFilterH + UiSy(12);
    PhoneCreateListDivider(area.root, kPad, line_y, s_ui.list_w - 2 * kPad);
    const lv_coord_t list_top = line_y + 1;
    s_ui.list = lv_obj_create(area.root);
    lv_obj_remove_style_all(s_ui.list);
    lv_obj_set_size(s_ui.list, area.width, area.height - list_top);
    lv_obj_set_pos(s_ui.list, 0, list_top);
    ScreenConfigurePagedViewport(s_ui.list, false, PhoneListGesture);

    s_seen_log = CallLogVersion();
    s_seen_contacts = PhoneContactsVersion();
    Rebuild(true);
}

void CallLogViewPoll() {
    if (s_ui.list == nullptr) {
        return;
    }
    const uint32_t log = CallLogVersion();
    const uint32_t contacts = PhoneContactsVersion();
    if (log != s_seen_log || contacts != s_seen_contacts) {
        s_seen_log = log;
        s_seen_contacts = contacts;
        Rebuild(false);
    }
}

bool CallLogViewPage(int delta) {
    return PhoneListPage(s_ui.list, delta);
}

void CallLogViewDestroy() {
    s_ui = {};
    s_log.reset();
    s_contacts.reset();
}
