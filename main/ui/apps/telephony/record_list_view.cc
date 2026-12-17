#include <algorithm>
#include <cstdio>
#include <ctime>
#include <new>
#include <string>
#include <esp_log.h>
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "business/telephony/phone_contacts.h"
#include "business/sms/sms_store.h"
#include "ui/apps/telephony/phone_views.h"
#include "ui/common/drawing/font/font_awesome.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/ime/zh_CN/screen_pinyin_input.h"

static constexpr lv_coord_t kAvatar = UiSx(40);
static constexpr lv_coord_t kCallBtn = UiSx(40);
static constexpr lv_coord_t kBarBorder = 2;
static constexpr uint32_t kDeleteHoldMs = 800;     // 长于 LVGL 默认长按，避免点按稍慢就弹删除
static constexpr lv_coord_t kHoldSlop = UiSx(12);  // 按住期间位移超过此值视为滑动，不再触发长按或点击

struct CellularListPress {
    lv_point_t origin = {};   // 本次按下位置
    uint32_t pressed_at = 0;  // 本次按下时刻
    bool moved = false;       // 是否已进入拖动
    bool held = false;        // 已弹出删除确认，松手不再进入修改页
};

struct CellularListUi {
    lv_obj_t* root = nullptr;            // 页面内容容器
    lv_obj_t* bar = nullptr;             // 搜索栏
    lv_obj_t* search_input = nullptr;    // 联系人搜索输入框
    lv_obj_t* list = nullptr;            // 分页视口，子项为联系人行
    lv_coord_t list_w = 0;               // 列表可用宽度
    lv_obj_t* keyboard = nullptr; // 搜索输入法对象
    lv_obj_t* clear = nullptr; // 清空搜索按钮
    unsigned filter = 0; // 全部、未读、已读
    std::string query;                   // 当前搜索内容
};

static CellularListUi s_ui;
static PhoneContactList s_all;
static SmsThreadList s_threads;
static CellularListMode s_mode = CellularListMode::Contacts;
static void (*s_choose)(const PhoneContact&) = nullptr;
static uint32_t s_seen_sms = 0;
static uint32_t s_seen_version = UINT32_MAX;
static CellularListPress s_press;
static lv_obj_t* s_delete_mask = nullptr;  // 挂在屏幕上，切页由 CellularListViewCloseOverlay 关闭

static void OnCallClicked(lv_event_t* e) {
    const size_t index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(e));
    if (s_all && index < s_all->size()) {
        PhoneShellDial((*s_all)[index].number);
    }
}

static void ShowDeleteDialog(size_t index) try {
    if (s_delete_mask || !s_ui.root) {
        return;
    }
    const bool sms = s_mode == CellularListMode::Messages;
    const std::string number = sms ? (*s_threads)[index].number : (*s_all)[index].number;
    const std::string name = sms ? SmsResolveDisplayName(number) : (*s_all)[index].name;
    const std::string title = std::string(sms ? LangString_SMS_DELETE_TITLE : LangString_COMMON_DELETE_CONFIRM) +
        "\n" + name + "\n" + PhoneFormatNumber(number);
    s_delete_mask = ScreenConfirmDelete(lv_obj_get_screen(s_ui.root), [number, sms] {
        const bool ok = sms ? SmsStoreDeleteThread(number) :
            PhoneContactsRemove(number) == PhoneContactAddResult::Ok;
        if (!ok) {
            ScreenShowToast(LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD);
        }
    }, title.c_str());
    if (s_delete_mask) {
        lv_obj_null_on_delete(&s_delete_mask);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE("CellularList", "operation=delete_dialog result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

// 自行计时长按：按住需更久且手指基本不动才弹删除，滑动翻页或稍慢的点按都不会误触；长按后松手不再进入修改页
static void OnRowPressEvent(lv_event_t* e) try {
    const lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_CLICKED) {
        return;
    }
    const size_t count = s_mode == CellularListMode::Messages
        ? (s_threads ? s_threads->size() : 0) : (s_all ? s_all->size() : 0);
    const size_t index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(e));
    lv_indev_t* indev = lv_indev_active();
    if (code == LV_EVENT_PRESSED) {
        s_press = {};
        s_press.pressed_at = lv_tick_get();
        if (indev != nullptr) {
            lv_indev_get_point(indev, &s_press.origin);
        }
    } else if (code == LV_EVENT_PRESSING) {
        if (s_press.moved || s_press.held || indev == nullptr) {
            return;
        }
        lv_point_t point;
        lv_indev_get_point(indev, &point);
        if (LV_ABS(point.x - s_press.origin.x) > kHoldSlop || LV_ABS(point.y - s_press.origin.y) > kHoldSlop) {
            s_press.moved = true;
        } else if (lv_tick_elaps(s_press.pressed_at) >= kDeleteHoldMs && s_mode != CellularListMode::ChooseContact && index < count) {
            s_press.held = true;
            ShowDeleteDialog(index);
        }
    } else if (code == LV_EVENT_CLICKED) {
        if (!s_press.moved && !s_press.held && index < count) {
            if (s_mode == CellularListMode::Messages) {
                SmsShellShowThread((*s_threads)[index].number);
            } else if (s_choose) {
                s_choose((*s_all)[index]);
            } else {
                PhoneShellShowContactForm(&(*s_all)[index]);
            }
        }
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE("CellularList", "operation=select result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}


static void FormatThreadTime(int64_t epoch, char* out, size_t cap) {
    if (epoch < kSmsMinValidEpoch) {
        std::snprintf(out, cap, "--");
        return;
    }
    const std::time_t t = static_cast<std::time_t>(epoch);
    std::tm local{};
    localtime_r(&t, &local);
    std::time_t now = std::time(nullptr);
    std::tm today{};
    localtime_r(&now, &today);
    if (local.tm_year == today.tm_year && local.tm_yday == today.tm_yday) {
        std::snprintf(out, cap, "%02d:%02d", local.tm_hour, local.tm_min);
    } else {
        static const char* kWeek[] = {LangString_HOME_WDAY_SUN, LangString_HOME_WDAY_MON, LangString_HOME_WDAY_TUE,
                                      LangString_HOME_WDAY_WED, LangString_HOME_WDAY_THU, LangString_HOME_WDAY_FRI,
                                      LangString_HOME_WDAY_SAT};
        std::snprintf(out, cap, "%s", kWeek[std::clamp(local.tm_wday, 0, 6)]);
    }
}


static void CreateRow(lv_obj_t* list, size_t index, lv_coord_t row_y) {
    const bool sms = s_mode == CellularListMode::Messages;
    const bool manage = s_mode == CellularListMode::Contacts;
    const std::string number = sms ? (*s_threads)[index].number : (*s_all)[index].number;
    const std::string name = sms ? SmsResolveDisplayName(number) : (*s_all)[index].name;
    const std::string formatted = PhoneFormatNumber(number);
    const std::string preview = sms ? (*s_threads)[index].preview : formatted;
    const lv_coord_t width = s_ui.list_w;
    const auto inset = ScreenPageInset(kPhoneListPad);
    auto* row = PhoneCreateListRow(list, name, width, kPhoneListRowH, row_y, inset, kAvatar);
    const lv_coord_t text_x = inset + kAvatar + UiSx(10);
    const lv_coord_t right = sms ? UiSx(80) : manage ? kCallBtn + UiSx(8) : 0;
    const lv_coord_t text_w = width - text_x - inset - right;
    PhoneCreateListTitle(row, name.empty() ? formatted.c_str() : name.c_str(), text_x, kPhoneListTitleTop, text_w);
    auto* second = lv_label_create(row);
    lv_label_set_text(second, preview.c_str());
    lv_obj_set_style_text_font(second, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_pos(second, text_x, kPhoneListRowH / 2 + UiSy(4));
    lv_obj_set_width(second, text_w);
    lv_label_set_long_mode(second, LV_LABEL_LONG_DOT);
    if (sms) {
        auto* time = lv_label_create(row);
        char text[32]{};
        FormatThreadTime((*s_threads)[index].time_epoch, text, sizeof(text));
        lv_label_set_text_fmt(time, "%s%s", (*s_threads)[index].unread ? "• " : "", text);
        lv_obj_set_style_text_font(time, UiFont(UiFontRole::Caption), 0);
        lv_obj_align(time, LV_ALIGN_RIGHT_MID, -inset, 0);
    }
    auto* hit = lv_obj_create(row);
    lv_obj_remove_style_all(hit);
    lv_obj_set_size(hit, manage ? text_x + text_w - inset : width, kPhoneListRowH);
    lv_obj_set_pos(hit, manage ? inset : 0, 0);
    lv_obj_clear_flag(hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(hit);
    lv_obj_add_event_cb(hit, OnRowPressEvent, LV_EVENT_ALL, reinterpret_cast<void*>(static_cast<uintptr_t>(index)));
    if (manage) {
        PhoneCreateListCallButton(row, width - inset - kCallBtn, (kPhoneListRowH - kCallBtn) / 2, kCallBtn,
            OnCallClicked, reinterpret_cast<void*>(static_cast<uintptr_t>(index)));
    }
    PhoneCreateListDivider(row, inset, kPhoneListRowH - 1, width - 2 * inset);
}

// 姓名按子串匹配；号码忽略输入中的空格，便于按分组显示的格式输入
static bool MatchesQuery(const PhoneContact& c, const std::string& number_query) {
    if (s_ui.query.empty() || c.name.find(s_ui.query) != std::string::npos) {
        return true;
    }
    return !number_query.empty() && c.number.find(number_query) != std::string::npos;
}

static void Rebuild() try {
    s_all = PhoneContactsGet();
    const bool sms = s_mode == CellularListMode::Messages;
    if (sms) {
        s_threads = SmsStoreGetThreads();
    }
    const size_t count = sms ? (s_threads ? s_threads->size() : 0) : (s_all ? s_all->size() : 0);
    const int32_t scroll_y = lv_obj_get_scroll_y(s_ui.list);
    lv_obj_clean(s_ui.list);
    lv_obj_scroll_to_y(s_ui.list, 0, LV_ANIM_OFF);
    std::string number_query = s_ui.query;
    number_query.erase(std::remove(number_query.begin(), number_query.end(), ' '), number_query.end());
    lv_coord_t y = 0;
    for (size_t i = 0; i < count; ++i) {
        if (sms) {
            const auto& thread = (*s_threads)[i];
            if ((s_ui.filter == 1 && thread.unread == 0) || (s_ui.filter == 2 && thread.unread != 0)) {
                continue;
            }
            if (!s_ui.query.empty() && thread.number.find(number_query) == std::string::npos &&
                SmsResolveDisplayName(thread.number).find(s_ui.query) == std::string::npos &&
                !SmsStoreThreadMatches(thread.number, s_ui.query)) {
                continue;
            }
        } else if (!MatchesQuery((*s_all)[i], number_query)) {
            continue;
        }
        CreateRow(s_ui.list, i, y);
        y += kPhoneListRowH;
    }
    if (y == 0) {
        PhoneCreateEmptyHint(s_ui.list, sms ? (s_ui.query.empty() ? LangString_SMS_EMPTY : LangString_SMS_SEARCH_EMPTY)
            : s_ui.query.empty() ? LangString_PHONE_CONTACTS_EMPTY : LangString_PHONE_CONTACTS_SEARCH_EMPTY);
    }
    PhoneRestoreListScroll(s_ui.list, scroll_y);
} catch (const std::bad_alloc&) {
    ESP_LOGE("CellularList", "operation=rebuild result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

static void CloseSearchKeyboard() {
    if (s_ui.keyboard == nullptr) {
        return;
    }
    lv_obj_delete(s_ui.keyboard);
    s_ui.keyboard = nullptr;
}

static void OpenSearchKeyboard(lv_event_t*) {
    if (s_ui.keyboard != nullptr || s_delete_mask != nullptr) {
        return;
    }
    s_ui.keyboard = PhoneCreateKeyboardOverlay(
        s_ui.search_input, s_ui.bar, [](lv_event_t*) { CloseSearchKeyboard(); }, CloseSearchKeyboard);
}

static void OnSearchChanged(lv_event_t*) try {
    const char* text = lv_textarea_get_text(s_ui.search_input);
    if (s_ui.query == text) {
        return;
    }
    s_ui.query = text;
    lv_obj_set_flag(s_ui.clear, LV_OBJ_FLAG_HIDDEN, s_ui.query.empty());
    lv_obj_scroll_to_y(s_ui.list, 0, LV_ANIM_OFF);
    Rebuild();
} catch (const std::bad_alloc&) {
    ESP_LOGE("CellularListUi", "operation=update_ui result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

static void CreateAddButton(lv_obj_t* parent) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, LV_SIZE_CONTENT, lv_pct(100));
    lv_obj_set_style_pad_hor(btn, UiSx(12), 0);
    lv_obj_set_style_pad_column(btn, UiSx(6), 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, [](lv_event_t*) {
        CloseSearchKeyboard();
        if (s_mode == CellularListMode::Messages) {
            SmsShellShowCompose();
        } else {
            PhoneShellShowContactForm();
        }
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* plus = lv_label_create(btn);
    lv_label_set_text(plus, "+");
    lv_obj_set_style_text_font(plus, UiFont(UiFontRole::LargeEmphasis), 0);
    lv_obj_t* label = lv_label_create(btn);
    lv_label_set_text(label, s_mode == CellularListMode::Messages ? LangString_SMS_NEW : LangString_PHONE_ADD_TITLE);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_clear_flag(plus, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
}

// 左侧搜索框与右侧新增按钮共用一个圆角描边框，中间竖线分隔
static lv_coord_t CreateSearchBar(lv_obj_t* parent, lv_coord_t width) {
    lv_obj_t* bar = lv_obj_create(parent);
    s_ui.bar = bar;
    lv_obj_remove_style_all(bar);
    const auto inset = ScreenPageInset(kPhoneListPad);
    const auto top = s_mode == CellularListMode::ChooseContact ? 0 : kPhoneListBarTop;
    lv_obj_set_size(bar, width - 2 * inset, kPhoneListBarH);
    lv_obj_set_pos(bar, inset, top);
    lv_obj_set_style_bg_color(bar, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(bar, UiColorForeground(), 0);
    lv_obj_set_style_border_width(bar, kBarBorder, 0);
    lv_obj_set_style_radius(bar, UiSx(10), 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(bar, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));

    lv_obj_t* box = lv_obj_create(bar);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 0, lv_pct(100));
    lv_obj_set_flex_grow(box, 1);
    lv_obj_set_style_pad_hor(box, UiSx(10), 0);
    lv_obj_set_style_pad_column(box, UiSx(8), 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(box);
    lv_obj_add_event_cb(box, OpenSearchKeyboard, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* search_icon = lv_label_create(box);
    lv_label_set_text(search_icon, FONT_AWESOME_MAGNIFYING_GLASS);
    lv_obj_set_style_text_font(search_icon, &font_awesome_30_1, 0);
    lv_obj_clear_flag(search_icon, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* input = PhoneCreateSingleLineInput(box, s_mode == CellularListMode::Messages ? LangString_SMS_SEARCH_HINT : LangString_PHONE_CONTACTS_SEARCH_HINT, 0, kPhoneListBarH - UiSy(8));
    s_ui.search_input = input;
    lv_obj_set_flex_grow(input, 1);
    lv_obj_add_event_cb(input, OpenSearchKeyboard, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(input, OnSearchChanged, LV_EVENT_VALUE_CHANGED, nullptr);

    s_ui.clear = PhoneCreateIconButton(box, FONT_AWESOME_XMARK, UiSx(28));
    lv_obj_add_flag(s_ui.clear, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_ui.clear, [](lv_event_t*) {
        if (s_ui.keyboard) {
            ScreenPinyinInputClear(s_ui.keyboard);
        } else {
            lv_textarea_set_text(s_ui.search_input, "");
        }
    }, LV_EVENT_CLICKED, nullptr);
    if (s_mode != CellularListMode::ChooseContact) {
        lv_obj_t* divider = lv_obj_create(bar);
        lv_obj_remove_style_all(divider);
        lv_obj_set_size(divider, kBarBorder, lv_pct(100));
        lv_obj_set_style_bg_color(divider, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
        lv_obj_clear_flag(divider, LV_OBJ_FLAG_CLICKABLE);
        CreateAddButton(bar);
    }
    return top + kPhoneListBarH + kPhoneListBarGap;
}

void CellularListViewCreate(const PhoneViewArea& area, CellularListMode mode,
                            void (*choose)(const PhoneContact&)) {
    s_mode = mode;
    s_choose = choose;
    s_ui = {};
    s_ui.root = area.root;
    PhoneContactsRequestLoad();

    lv_coord_t list_top = CreateSearchBar(area.root, area.width);
    if (mode == CellularListMode::Messages) {
        const char* labels[] = {LangString_CLOUD_TAB_ALL, LangString_SMS_FILTER_UNREAD, LangString_SMS_FILTER_READ};
        list_top = PhoneCreateListFilterBar(area.root, area.width, list_top, labels, 3, [](lv_event_t* event) {
            s_ui.filter = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
            Rebuild();
        });
    }
    s_ui.list_w = area.width;
    s_ui.list = lv_obj_create(area.root);
    lv_obj_remove_style_all(s_ui.list);
    lv_obj_set_size(s_ui.list, area.width, area.height - list_top);
    lv_obj_set_pos(s_ui.list, 0, list_top);
    ScreenConfigurePagedViewport(s_ui.list, false, PhoneListGesture);

    s_seen_version = PhoneContactsVersion();
    s_seen_sms = SmsStoreVersion();
    Rebuild();
}

void CellularListViewPoll() {
    if (s_ui.list == nullptr) {
        return;
    }
    if (PhoneContactsTakeSaveFailure()) {
        ScreenShowToast(LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD);
    }
    const uint32_t version = PhoneContactsVersion();
    const uint32_t sms = SmsStoreVersion();
    if (version != s_seen_version || (s_mode == CellularListMode::Messages && sms != s_seen_sms)) {
        s_seen_version = version;
        s_seen_sms = sms;
        Rebuild();
    }
}

bool CellularListViewPage(int delta) {
    return PhoneListPage(s_ui.list, delta);
}

bool CellularListViewHandleBack() {
    if (!s_ui.query.empty()) {
        lv_textarea_set_text(s_ui.search_input, "");
        return true;
    }
    return false;
}

void CellularListViewCloseOverlay() {
    CloseSearchKeyboard();
    if (s_delete_mask != nullptr) {
        lv_obj_delete(s_delete_mask);
    }
}

void CellularListViewDestroy() {
    s_ui = {};
    s_all.reset();
    s_threads.reset();
    s_choose = nullptr;
    s_press = {};
}
