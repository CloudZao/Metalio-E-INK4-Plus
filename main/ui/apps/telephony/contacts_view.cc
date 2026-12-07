#include <algorithm>
#include <new>
#include <string>
#include <esp_log.h>
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "business/telephony/phone_contacts.h"
#include "ui/apps/telephony/phone_views.h"
#include "ui/common/drawing/font/font_awesome.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/widgets/screen_common.h"

static constexpr lv_coord_t kPad = UiSx(14);
static constexpr lv_coord_t kRowH = UiSy(66);
static constexpr lv_coord_t kAvatar = UiSx(40);
static constexpr lv_coord_t kCallBtn = UiSx(40);
static constexpr lv_coord_t kBarTop = UiSy(12);
static constexpr lv_coord_t kBarH = UiSy(40);
static constexpr lv_coord_t kBarBorder = 2;
static constexpr uint32_t kDeleteHoldMs = 800;     // 长于 LVGL 默认长按，避免点按稍慢就弹删除
static constexpr lv_coord_t kHoldSlop = UiSx(12);  // 按住期间位移超过此值视为滑动，不再触发长按或点击

struct PhoneContactPress {
    lv_point_t origin = {};   // 本次按下位置
    uint32_t pressed_at = 0;  // 本次按下时刻
    bool moved = false;       // 是否已进入拖动
    bool held = false;        // 已弹出删除确认，松手不再进入修改页
};

struct PhoneContactsUi {
    lv_obj_t* root = nullptr;            // 页面内容容器
    lv_obj_t* bar = nullptr;             // 搜索栏
    lv_obj_t* search_input = nullptr;    // 联系人搜索输入框
    lv_obj_t* keyboard_panel = nullptr;  // 挂在屏幕上，切页由 ContactsViewCloseOverlay 关闭
    lv_obj_t* list = nullptr;            // 分页视口，子项为联系人行
    lv_coord_t list_w = 0;               // 列表可用宽度
    std::string query;                   // 当前搜索内容
};

static PhoneContactsUi s_ui;
static PhoneContactList s_all;
static uint32_t s_seen_version = UINT32_MAX;
static PhoneContactPress s_press;
static lv_obj_t* s_delete_mask = nullptr;  // 挂在屏幕上，切页由 ContactsViewCloseOverlay 关闭

static void OnCallClicked(lv_event_t* e) {
    const size_t index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(e));
    if (s_all && index < s_all->size()) {
        PhoneShellDial((*s_all)[index].number);
    }
}

static void ShowDeleteDialog(const PhoneContact& contact) try {
    if (s_delete_mask != nullptr || s_ui.root == nullptr) {
        return;
    }
    const std::string title =
        std::string(LangString_COMMON_DELETE_CONFIRM) + "\n" + contact.name + "\n" + PhoneFormatNumber(contact.number);
    ScreenDialogAction actions[] = {
        {LangString_COMMON_DELETE,
         [number = contact.number]() {
             const auto result = PhoneContactsRemove(number);
             if (result != PhoneContactAddResult::Ok) {
                 ScreenShowToast(result == PhoneContactAddResult::NotFound
                                     ? LangString_PHONE_CONTACT_NOT_FOUND
                                     : LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD);
             }
         }},
        {LangString_COMMON_CANCEL, {}},
    };
    s_delete_mask = ScreenShowChoiceDialog(lv_obj_get_screen(s_ui.root), title.c_str(), actions, 2);
    if (s_delete_mask) {
        lv_obj_add_event_cb(s_delete_mask, [](lv_event_t*) { s_delete_mask = nullptr; }, LV_EVENT_DELETE, nullptr);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE("PhoneContactsUi", "operation=delete_dialog result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

// 自行计时长按：按住需更久且手指基本不动才弹删除，滑动翻页或稍慢的点按都不会误触；长按后松手不再进入修改页
static void OnRowPressEvent(lv_event_t* e) {
    const lv_event_code_t code = lv_event_get_code(e);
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
        } else if (lv_tick_elaps(s_press.pressed_at) >= kDeleteHoldMs && s_all && index < s_all->size()) {
            s_press.held = true;
            ShowDeleteDialog((*s_all)[index]);
        }
    } else if (code == LV_EVENT_CLICKED) {
        if (!s_press.moved && !s_press.held && s_all && index < s_all->size()) {
            PhoneShellShowContactForm(&(*s_all)[index]);
        }
    }
}

static void CreateRow(lv_obj_t* list, size_t index, lv_coord_t row_y) {
    const PhoneContact& c = (*s_all)[index];
    const lv_coord_t width = s_ui.list_w;
    lv_obj_t* parent = PhoneCreateListRow(list, c.name, width, kRowH, row_y, kPad, kAvatar);

    const lv_coord_t text_x = kPad + kAvatar + UiSx(10);
    const lv_coord_t text_w = width - text_x - kPad - kCallBtn - UiSx(8);
    const std::string formatted = PhoneFormatNumber(c.number);
    PhoneCreateListTitle(parent, c.name.empty() ? formatted.c_str() : c.name.c_str(),
                         text_x, UiSy(8), text_w);
    lv_obj_t* number = lv_label_create(parent);
    lv_label_set_text(number, formatted.c_str());
    lv_obj_set_style_text_font(number, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_pos(number, text_x, kRowH / 2 + UiSy(4));

    // 头像与姓名号码区域点击进入修改页、长按弹删除确认，覆盖在其上方，不含右侧拨号按钮
    lv_obj_t* hit = lv_obj_create(parent);
    lv_obj_remove_style_all(hit);
    lv_obj_set_size(hit, text_x + text_w - kPad, kRowH);
    lv_obj_set_pos(hit, kPad, 0);
    lv_obj_clear_flag(hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(hit);
    lv_obj_add_event_cb(hit, OnRowPressEvent, LV_EVENT_ALL, reinterpret_cast<void*>(static_cast<uintptr_t>(index)));

    PhoneCreateListCallButton(parent, width - kPad - kCallBtn, (kRowH - kCallBtn) / 2, kCallBtn,
                              OnCallClicked, reinterpret_cast<void*>(static_cast<uintptr_t>(index)));
    PhoneCreateListDivider(parent, kPad, kRowH - 1, width - 2 * kPad);
}

// 姓名按子串匹配；号码忽略输入中的空格，便于按分组显示的格式输入
static bool MatchesQuery(const PhoneContact& c, const std::string& number_query) {
    if (s_ui.query.empty() || c.name.find(s_ui.query) != std::string::npos) {
        return true;
    }
    return !number_query.empty() && c.number.find(number_query) != std::string::npos;
}

static void Rebuild() {
    s_all = PhoneContactsGet();
    const int32_t scroll_y = lv_obj_get_scroll_y(s_ui.list);
    lv_obj_clean(s_ui.list);
    lv_obj_scroll_to_y(s_ui.list, 0, LV_ANIM_OFF);
    if (s_all->empty()) {
        PhoneCreateEmptyHint(s_ui.list, LangString_PHONE_CONTACTS_EMPTY);
        return;
    }
    std::string number_query = s_ui.query;
    number_query.erase(std::remove(number_query.begin(), number_query.end(), ' '), number_query.end());
    lv_coord_t y = 0;
    for (size_t i = 0; i < s_all->size(); ++i) {
        if (!MatchesQuery((*s_all)[i], number_query)) {
            continue;
        }
        CreateRow(s_ui.list, i, y);
        y += kRowH;
    }
    if (y == 0) {
        PhoneCreateEmptyHint(s_ui.list, LangString_PHONE_CONTACTS_SEARCH_EMPTY);
        return;
    }
    PhoneRestoreListScroll(s_ui.list, scroll_y);
}

// 输入时隐藏占位提示并显示光标
static void SetSearchActive(bool active) {
    lv_obj_t* input = s_ui.search_input;
    lv_obj_set_style_opa(input, active ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_CURSOR);
    lv_textarea_set_placeholder_text(input, active ? "" : LangString_PHONE_CONTACTS_SEARCH_HINT);
    if (active) {
        lv_obj_add_state(input, LV_STATE_FOCUSED);
    } else {
        lv_obj_remove_state(input, LV_STATE_FOCUSED);
    }
}

static void CloseSearchKeyboard() {
    if (s_ui.keyboard_panel == nullptr) {
        return;
    }
    SetSearchActive(false);
    lv_obj_delete(s_ui.keyboard_panel);
    s_ui.keyboard_panel = nullptr;
}

static void OpenSearchKeyboard(lv_event_t*) {
    if (s_ui.keyboard_panel != nullptr || s_delete_mask != nullptr) {
        return;
    }
    s_ui.keyboard_panel = PhoneCreateKeyboardOverlay(
        s_ui.search_input, s_ui.bar, [](lv_event_t*) { CloseSearchKeyboard(); }, CloseSearchKeyboard);
    if (s_ui.keyboard_panel == nullptr) {
        return;
    }
    SetSearchActive(true);
}

static void OnSearchChanged(lv_event_t*) try {
    const char* text = lv_textarea_get_text(s_ui.search_input);
    if (s_ui.query == text) {
        return;
    }
    s_ui.query = text;
    lv_obj_scroll_to_y(s_ui.list, 0, LV_ANIM_OFF);
    Rebuild();
} catch (const std::bad_alloc&) {
    ESP_LOGE("PhoneContactsUi", "operation=update_ui result=no_memory");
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
    lv_obj_add_event_cb(btn, [](lv_event_t*) { PhoneShellShowContactForm(); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* plus = lv_label_create(btn);
    lv_label_set_text(plus, "+");
    lv_obj_set_style_text_font(plus, UiFont(UiFontRole::LargeEmphasis), 0);
    lv_obj_t* label = lv_label_create(btn);
    lv_label_set_text(label, LangString_PHONE_ADD_TITLE);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_clear_flag(plus, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
}

// 左侧搜索框与右侧新增按钮共用一个圆角描边框，中间竖线分隔
static void CreateSearchBar(lv_obj_t* parent, lv_coord_t width) {
    lv_obj_t* bar = lv_obj_create(parent);
    s_ui.bar = bar;
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, width - 2 * kPad, kBarH);
    lv_obj_set_pos(bar, kPad, kBarTop);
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

    lv_obj_t* input = PhoneCreateSingleLineInput(box, LangString_PHONE_CONTACTS_SEARCH_HINT, 0, kBarH - UiSy(8), 2);
    s_ui.search_input = input;
    lv_obj_set_flex_grow(input, 1);
    lv_obj_add_event_cb(input, OpenSearchKeyboard, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(input, OnSearchChanged, LV_EVENT_VALUE_CHANGED, nullptr);

    lv_obj_t* divider = lv_obj_create(bar);
    lv_obj_remove_style_all(divider);
    lv_obj_set_size(divider, kBarBorder, lv_pct(100));
    lv_obj_set_style_bg_color(divider, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    lv_obj_clear_flag(divider, LV_OBJ_FLAG_CLICKABLE);

    CreateAddButton(bar);
}

void ContactsViewCreate(const PhoneViewArea& area) {
    s_ui = {};
    s_ui.root = area.root;
    PhoneContactsRequestLoad();

    CreateSearchBar(area.root, area.width);

    const lv_coord_t list_top = kBarTop + kBarH + UiSy(12);
    s_ui.list_w = area.width;
    s_ui.list = lv_obj_create(area.root);
    lv_obj_remove_style_all(s_ui.list);
    lv_obj_set_size(s_ui.list, area.width, area.height - list_top);
    lv_obj_set_pos(s_ui.list, 0, list_top);
    ScreenConfigurePagedViewport(s_ui.list, false, PhoneListGesture);

    s_seen_version = PhoneContactsVersion();
    Rebuild();
}

void ContactsViewPoll() {
    if (s_ui.list == nullptr) {
        return;
    }
    if (PhoneContactsTakeSaveFailure()) {
        ScreenShowToast(LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD);
    }
    const uint32_t version = PhoneContactsVersion();
    if (version != s_seen_version) {
        s_seen_version = version;
        Rebuild();
    }
}

bool ContactsViewPage(int delta) {
    return PhoneListPage(s_ui.list, delta);
}

void ContactsViewCloseOverlay() {
    CloseSearchKeyboard();
    if (s_delete_mask != nullptr) {
        lv_obj_delete(s_delete_mask);
    }
}

void ContactsViewDestroy() {
    s_ui = {};
    s_all.reset();
    s_press = {};
}
