#include <cstdio>
#include <cstring>
#include <ctime>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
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

static constexpr lv_coord_t kAvatar = UiSx(40);
static constexpr lv_coord_t kCallBtn = UiSx(40);
static constexpr lv_coord_t kArrow = UiSx(11);
static constexpr uint32_t kDeleteHoldMs = 800;     // 与通讯录一致：长于 LVGL 默认长按，避免点按稍慢就弹删除
static constexpr lv_coord_t kHoldSlop = UiSx(12);  // 按住期间位移超过此值视为滑动，不再触发长按或点击

struct CallLogPress {
    lv_point_t origin = {};   // 本次按下位置
    uint32_t pressed_at = 0;  // 本次按下时刻
    bool moved = false;       // 是否已进入拖动
    bool held = false;        // 已弹出删除确认，本次按住不再重复触发
};

struct PhoneCallLogUi {
    lv_obj_t* list = nullptr;   // 通话记录分页视口
    lv_coord_t list_w = 0;      // 列表可用宽度
};

static PhoneCallLogUi s_ui;
static CallLogList s_log;            // 持有不可变通话记录快照
static PhoneContactList s_contacts;  // 持有不可变联系人快照
static bool s_missed_only = false;
static uint32_t s_seen_log = UINT32_MAX;
static uint32_t s_seen_contacts = UINT32_MAX;
static CallLogPress s_press;
static lv_obj_t* s_delete_mask = nullptr;  // 挂在屏幕上，切页由 CallLogViewCloseOverlay 关闭

static const char* NameFor(const char* number) {
    const PhoneContact* contact = PhoneFindContact(s_contacts, number);
    return contact != nullptr ? contact->name.c_str() : "";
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

// 与列表重建相同的合并规则：收集当前行展示的一组记录下标
static std::vector<size_t> CollectGroupIndices(size_t index) {
    std::vector<size_t> indices;
    if (!s_log || index >= s_log->size()) {
        return indices;
    }
    const auto& entry = (*s_log)[index];
    if (s_missed_only && entry.direction != CallLogDirection::Missed) {
        return indices;
    }
    indices.push_back(index);
    for (size_t next = index + 1; next < s_log->size(); ++next) {
        const auto& candidate = (*s_log)[next];
        if (s_missed_only && candidate.direction != CallLogDirection::Missed) {
            continue;
        }
        if (candidate.direction != entry.direction || !PhoneNumbersMatch(entry.number, candidate.number)) {
            break;
        }
        indices.push_back(next);
    }
    return indices;
}

static void ShowDeleteDialog(size_t index) try {
    if (s_delete_mask || s_ui.list == nullptr || !s_log || index >= s_log->size()) {
        return;
    }
    const CallLogEntry& entry = (*s_log)[index];
    const char* name = NameFor(entry.number);
    const std::string formatted = PhoneFormatNumber(entry.number);
    const std::string title = std::string(LangString_COMMON_DELETE_CONFIRM) + "\n" +
        (*name == '\0' ? formatted : std::string(name) + "\n" + formatted);
    const std::vector<size_t> group = CollectGroupIndices(index);
    if (group.empty()) {
        return;
    }
    // 按记录内容匹配删除，避免确认期间有新通话插入导致按下标误删
    std::vector<CallLogEntry> targets;
    targets.reserve(group.size());
    for (size_t i : group) {
        targets.push_back((*s_log)[i]);
    }
    s_delete_mask = ScreenConfirmDelete(lv_obj_get_screen(s_ui.list), [targets = std::move(targets)] {
        const CallLogList log = CallLogGet();
        if (!log) {
            ScreenShowToast(LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD);
            return;
        }
        std::vector<uint8_t> used(targets.size(), 0);
        std::vector<size_t> indices;
        indices.reserve(targets.size());
        for (size_t i = 0; i < log->size(); ++i) {
            const CallLogEntry& candidate = (*log)[i];
            for (size_t t = 0; t < targets.size(); ++t) {
                if (used[t]) {
                    continue;
                }
                const CallLogEntry& target = targets[t];
                if (candidate.direction == target.direction && candidate.start_epoch == target.start_epoch &&
                    candidate.duration_s == target.duration_s &&
                    std::strcmp(candidate.number, target.number) == 0) {
                    used[t] = 1;
                    indices.push_back(i);
                    break;
                }
            }
        }
        if (indices.empty() || !CallLogRemove(indices.data(), indices.size())) {
            ScreenShowToast(LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD);
        }
    }, title.c_str());
    if (s_delete_mask) {
        lv_obj_null_on_delete(&s_delete_mask);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE("PhoneCallLogUi", "operation=delete_dialog result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

// 自行计时长按：与通讯录一致，按住更久且手指基本不动才弹删除；滑动翻页不会误触
static void OnRowPressEvent(lv_event_t* e) try {
    const lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING) {
        return;
    }
    const size_t index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(e));
    lv_indev_t* indev = lv_indev_active();
    if (code == LV_EVENT_PRESSED) {
        s_press = {};
        s_press.pressed_at = lv_tick_get();
        if (indev != nullptr) {
            lv_indev_get_point(indev, &s_press.origin);
        }
        return;
    }
    if (s_press.moved || s_press.held || indev == nullptr) {
        return;
    }
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    if (LV_ABS(point.x - s_press.origin.x) > kHoldSlop || LV_ABS(point.y - s_press.origin.y) > kHoldSlop) {
        s_press.moved = true;
    } else if (lv_tick_elaps(s_press.pressed_at) >= kDeleteHoldMs && s_log && index < s_log->size()) {
        s_press.held = true;
        ShowDeleteDialog(index);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE("PhoneCallLogUi", "operation=select result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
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
    const auto inset = ScreenPageInset(kPhoneListPad);
    lv_obj_t* parent = PhoneCreateListRow(list, name, width, kPhoneListRowH, row_y, inset, kAvatar);

    char time_text[32];
    FormatTime(entry.start_epoch, recent_start, time_text, sizeof(time_text));
    lv_obj_t* call = PhoneCreateListCallButton(parent, width - inset - kCallBtn, (kPhoneListRowH - kCallBtn) / 2,
                                               kCallBtn, OnCallClicked,
                                               reinterpret_cast<void*>(static_cast<uintptr_t>(index)));
    lv_obj_t* time_lbl = lv_label_create(parent);
    lv_label_set_text(time_lbl, time_text);
    lv_obj_set_style_text_font(time_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_align_to(time_lbl, call, LV_ALIGN_OUT_LEFT_MID, -UiSx(10), 0);

    const lv_coord_t text_x = inset + kAvatar + UiSx(10);
    const lv_coord_t text_w = width - text_x - inset - kCallBtn - UiSx(110);
    const bool missed = entry.direction == CallLogDirection::Missed;
    PhoneCreateListTitle(parent, *name == '\0' ? PhoneFormatNumber(entry.number).c_str() : name,
                         text_x, kPhoneListTitleTop, text_w);

    const lv_coord_t sub_y = kPhoneListRowH / 2 + UiSy(4);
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

    // 左侧可点区域用于长按删除；右侧拨号按钮独立，避免覆盖
    auto* hit = lv_obj_create(parent);
    lv_obj_remove_style_all(hit);
    lv_obj_set_size(hit, width - inset - kCallBtn - UiSx(8), kPhoneListRowH);
    lv_obj_set_pos(hit, 0, 0);
    lv_obj_clear_flag(hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(hit);
    lv_obj_add_event_cb(hit, OnRowPressEvent, LV_EVENT_ALL, reinterpret_cast<void*>(static_cast<uintptr_t>(index)));

    PhoneCreateListDivider(parent, inset, kPhoneListRowH - 1, width - 2 * inset);
}

static void Rebuild(bool reset_scroll) {
    s_contacts = PhoneContactsGet();
    s_log = CallLogGet();
    const int32_t scroll_y = reset_scroll ? 0 : lv_obj_get_scroll_y(s_ui.list);
    lv_obj_clean(s_ui.list);
    lv_obj_scroll_to_y(s_ui.list, 0, LV_ANIM_OFF);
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
        CreateRow(s_ui.list, index, static_cast<lv_coord_t>(row * kPhoneListRowH), count, recent_start);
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


void CallLogViewCreate(const PhoneViewArea& area) {
    s_ui = {};
    s_missed_only = false;
    CallLogRequestLoad();
    PhoneContactsRequestLoad();

    const char* labels[] = {LangString_CLOUD_TAB_ALL, LangString_PHONE_FILTER_MISSED};
    const lv_coord_t list_top = PhoneCreateListFilterBar(area.root, area.width, kPhoneListBarTop,
                                                       labels, 2, OnFilterClicked);
    s_ui.list_w = area.width;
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

void CallLogViewCloseOverlay() {
    if (s_delete_mask != nullptr) {
        lv_obj_delete(s_delete_mask);
    }
}

void CallLogViewDestroy() {
    s_ui = {};
    s_log.reset();
    s_contacts.reset();
    s_press = {};
}
