#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <new>
#include <esp_log.h>
#include "assets/lang_cellular.h"
#include "assets/lang_screen.h"
#include "business/telephony/phone_call.h"
#include "business/telephony/phone_contacts.h"
#include "ui/apps/telephony/phone_screen.h"
#include "ui/apps/telephony/phone_views.h"
#include "ui/common/drawing/font/font_awesome.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/ime/zh_CN/screen_pinyin_input.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_scrollbar.h"

static constexpr const char* kScreenId = "phone";
static constexpr lv_coord_t kPad = UiSx(14);
static constexpr lv_coord_t kTitleH = UiSy(52);
static constexpr lv_coord_t kBackSize = UiSx(36);
static constexpr lv_coord_t kTabBarH = UiSy(64);
static constexpr lv_coord_t kTabInset = UiSx(8);
static constexpr lv_coord_t kRadius = UiSx(10);
static constexpr uint32_t kPollMs = 200;

// 前三项对应底部分栏顺序；AddContact / EditContact 为通讯录的子页，隐藏分栏
enum class PhoneTab : uint8_t {
    CallLog,      // 通话记录
    Contacts,     // 通讯录
    Dialpad,      // 拨号键盘
    AddContact,   // 新增联系人
    EditContact,  // 修改联系人
};

struct PhoneShellUi {
    lv_obj_t* screen = nullptr;     // 页面根控件
    lv_obj_t* title_row = nullptr;  // 子页标题栏
    lv_obj_t* title = nullptr;      // 子页标题
    lv_obj_t* content = nullptr;    // 当前分栏内容
    lv_obj_t* tab_bar = nullptr;    // 底部分栏容器
    lv_obj_t* tabs[3] = {};         // 底部分栏按钮
    lv_coord_t content_top = 0;     // 状态栏下沿
    lv_coord_t content_w = 0;       // 内容区宽度
    lv_coord_t content_h = 0;       // 状态栏以下的整屏高度
    lv_coord_t tab_bar_h = 0;       // 底部分栏实际高度
};

static PhoneShellUi s_ui;
static UiPageLifecycle s_page;
static PhoneTab s_tab = PhoneTab::Dialpad;
static PhoneTab s_pending_tab = PhoneTab::Dialpad;
static std::string s_pending_dial;
static PhoneContact s_editing_contact;
static uint32_t s_seen_call_sequence = 0;  // 所有电话分栏共用错误通知，避免重复提示

static bool ScrollPhoneList(void* context, int delta) {
    auto* list = static_cast<lv_obj_t*>(context);
    ScreenScrollbarShow(list);
    return ScreenScrollViewportPage(list, delta, list);
}

static bool IsContactForm(PhoneTab tab) {
    return tab == PhoneTab::AddContact || tab == PhoneTab::EditContact;
}

static const char* TabTitle(PhoneTab tab) {
    switch (tab) {
        case PhoneTab::CallLog:
            return LangString_PHONE_TAB_CALLS;
        case PhoneTab::Contacts:
            return LangString_PHONE_TAB_CONTACTS;
        case PhoneTab::AddContact:
            return LangString_PHONE_ADD_TITLE;
        case PhoneTab::EditContact:
            return LangString_PHONE_EDIT_TITLE;
        case PhoneTab::Dialpad:
        default:
            return LangString_PHONE_TAB_DIALPAD;
    }
}

// clean 离页时为 false：屏幕可能正在删除，只重置页面状态不操作控件
static void DestroyActiveView(bool clean) {
    if (clean && IsContactForm(s_tab)) {
        AddContactViewCloseOverlay();
    }
    if (clean && s_tab == PhoneTab::Contacts) {
        ContactsViewCloseOverlay();
    }
    switch (s_tab) {
        case PhoneTab::CallLog:
            CallLogViewDestroy();
            break;
        case PhoneTab::Contacts:
            ContactsViewDestroy();
            break;
        case PhoneTab::Dialpad:
            DialpadViewDestroy();
            break;
        case PhoneTab::AddContact:
        case PhoneTab::EditContact:
            AddContactViewDestroy();
            break;
    }
    if (clean && s_ui.content != nullptr) {
        lv_obj_clean(s_ui.content);
    }
}

static void RefreshTabBar();

static void ShowTab(PhoneTab tab) try {
    if (s_ui.screen == nullptr) {
        return;
    }
    DestroyActiveView(true);
    s_tab = tab;
    // 三个分栏页无标题行，内容紧贴状态栏；新增/修改联系人页显示带返回键的标题行并隐藏底部分栏
    const bool sub_page = IsContactForm(tab);
    const lv_coord_t top = sub_page ? kTitleH : 0;
    const lv_coord_t height = s_ui.content_h - top - (sub_page ? 0 : s_ui.tab_bar_h);
    lv_obj_set_pos(s_ui.content, 0, s_ui.content_top + top);
    lv_obj_set_height(s_ui.content, height);
    if (sub_page) {
        lv_label_set_text(s_ui.title, TabTitle(tab));
        lv_obj_remove_flag(s_ui.title_row, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_ui.tab_bar, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ui.title_row, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_ui.tab_bar, LV_OBJ_FLAG_HIDDEN);
        RefreshTabBar();
    }
    const PhoneViewArea area{s_ui.content, s_ui.content_w, height};
    switch (tab) {
        case PhoneTab::CallLog:
            CallLogViewCreate(area);
            break;
        case PhoneTab::Contacts:
            ContactsViewCreate(area);
            break;
        case PhoneTab::Dialpad:
            DialpadViewCreate(area);
            break;
        case PhoneTab::AddContact:
        case PhoneTab::EditContact:
            AddContactViewCreate(area, s_ui.tab_bar_h, tab == PhoneTab::EditContact ? &s_editing_contact : nullptr);
            break;
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE("PhoneUi", "operation=update_ui result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

// 推迟到下一轮 UI 再切页，避免在触发按钮自身的事件里删除它
static void RequestTab(PhoneTab tab) {
    s_pending_tab = tab;
    if (!ScreenLvAsync([](void*) {
            if (s_ui.screen != nullptr && s_pending_tab != s_tab) {
                ShowTab(s_pending_tab);
            }
        })) {
        ESP_LOGW("PhoneUi", "operation=switch_tab stage=schedule result=unavailable");
    }
}

static void CreateGridGlyph(lv_obj_t* parent, lv_color_t color) {
    // 九宫格图标：图标字体中没有，用 3×3 圆点绘制
    const lv_coord_t dot = UiSx(5);
    const lv_coord_t gap = UiSx(3);
    lv_obj_t* grid = lv_obj_create(parent);
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, dot * 3 + gap * 2, dot * 3 + gap * 2);
    lv_obj_clear_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(grid, LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < 9; ++i) {
        lv_obj_t* d = lv_obj_create(grid);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, dot, dot);
        lv_obj_set_pos(d, (i % 3) * (dot + gap), (i / 3) * (dot + gap));
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, color, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE);
    }
}

static void RefreshTabBar() {
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* cell = s_ui.tabs[i];
        if (cell == nullptr) {
            continue;
        }
        lv_obj_clean(cell);
        const bool active = static_cast<int>(s_tab) == i;
        const lv_color_t fg = active ? UiColorBackground() : UiColorForeground();
        lv_obj_set_style_bg_color(cell, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(cell, active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        if (i == static_cast<int>(PhoneTab::Dialpad)) {
            CreateGridGlyph(cell, fg);
        } else {
            lv_obj_t* icon = lv_label_create(cell);
            lv_label_set_text(icon, i == static_cast<int>(PhoneTab::CallLog) ? FONT_AWESOME_CLOCK : FONT_AWESOME_USER);
            lv_obj_set_style_text_font(icon, &font_awesome_30_1, 0);
            lv_obj_set_style_text_color(icon, fg, 0);
        }
        lv_obj_t* label = lv_label_create(cell);
        lv_label_set_text(label, TabTitle(static_cast<PhoneTab>(i)));
        lv_obj_set_style_text_font(label, UiFont(active ? UiFontRole::CaptionEmphasis : UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(label, fg, 0);
        for (uint32_t c = 0; c < lv_obj_get_child_count(cell); ++c) {
            lv_obj_clear_flag(lv_obj_get_child(cell, c), LV_OBJ_FLAG_CLICKABLE);
        }
    }
}

static void OnTabClicked(lv_event_t* e) {
    const auto tab = static_cast<PhoneTab>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));
    if (tab != s_tab) {
        ShowTab(tab);
    }
}

static void CreateTabBar(lv_obj_t* scr) {
    // 字号不随屏幕比例缩放，按图标与说明文字的实际行高撑开分栏
    const lv_coord_t text_h = lv_font_get_line_height(&font_awesome_30_1) + UiSy(2) +
                              lv_font_get_line_height(UiFont(UiFontRole::CaptionEmphasis));
    const lv_coord_t cell_h = LV_MAX(kTabBarH - 2 * kTabInset, text_h + UiSy(4));
    const lv_coord_t bar_h = cell_h + 2 * kTabInset;
    s_ui.tab_bar_h = bar_h;
    lv_obj_t* bar = lv_obj_create(scr);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, LV_HOR_RES, bar_h);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    PhoneCreateFooterRule(bar, LV_HOR_RES, 0);
    const lv_coord_t cell_w = (LV_HOR_RES - 2 * kTabInset) / 3;
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* cell = lv_obj_create(bar);
        lv_obj_remove_style_all(cell);
        lv_obj_set_size(cell, cell_w - 2 * kTabInset, cell_h);
        lv_obj_set_pos(cell, kTabInset + i * cell_w + kTabInset, kTabInset);
        lv_obj_set_style_radius(cell, kRadius, 0);
        lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(cell, UiSy(2), 0);
        lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(cell);
        lv_obj_add_event_cb(cell, OnTabClicked, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
        s_ui.tabs[i] = cell;
    }
    s_ui.tab_bar = bar;
}

// 页面生命周期与按键
static void PollViews() try {
    if (s_ui.screen == nullptr) {
        return;
    }
    const PhoneCallSnapshot snap = PhoneCallGetSnapshot();
    if (snap.sequence != s_seen_call_sequence) {
        s_seen_call_sequence = snap.sequence;
        if (snap.phase == PhoneCallPhase::Idle && snap.last_end == PhoneCallEnd::AudioRouteFailed) {
            const char* reason = LangString_PHONE_AUDIO_IO;
            switch (snap.audio_route_error) {
                case ESP_ERR_INVALID_STATE:
                    reason = LangString_PHONE_AUDIO_NOT_READY;
                    break;
                case ESP_ERR_NOT_SUPPORTED:
                    reason = LangString_PHONE_AUDIO_UNSUPPORTED;
                    break;
                case ESP_ERR_TIMEOUT:
                    reason = LangString_PHONE_AUDIO_TIMEOUT;
                    break;
                case ESP_ERR_NO_MEM:
                    reason = LangString_COMMON_MEMORY_RETRY;
                    break;
                default:
                    break;
            }
            char message[256];
            std::snprintf(message, sizeof(message), LangString_PHONE_AUDIO_ERROR_FMT, reason,
                          int(snap.audio_route_error));
            ScreenShowToast(message);
        }
    }
    switch (s_tab) {
        case PhoneTab::CallLog:
            CallLogViewPoll();
            break;
        case PhoneTab::Contacts:
            ContactsViewPoll();
            break;
        case PhoneTab::Dialpad:
            DialpadViewPoll();
            break;
        case PhoneTab::AddContact:
        case PhoneTab::EditContact:
            break;
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE("PhoneUi", "operation=update_ui result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

static void OnBackClicked(lv_event_t*) {
    if (IsContactForm(s_tab)) {
        PhoneShellShowContacts();
    } else {
        ScreenNavigateBack();
    }
}

static void OnLeave() {
    PhoneCallHangup();
    DestroyActiveView(false);
    s_ui = {};
}

static bool OnVkKey(const char* key) {
    const bool prev = std::strcmp(key, "vk_prev") == 0;
    const bool next = std::strcmp(key, "vk_next") == 0;
    if (!prev && !next) {
        return false;
    }
    const int delta = prev ? -1 : 1;
    switch (s_tab) {
        case PhoneTab::CallLog:
            return CallLogViewPage(delta);
        case PhoneTab::Contacts:
            return ContactsViewPage(delta);
        case PhoneTab::AddContact:
        case PhoneTab::EditContact:
            if (prev) {
                PhoneShellShowContacts();
            }
            return true;
        case PhoneTab::Dialpad:
        default:
            return false;  // 拨号键盘页保持默认：PREV 返回上一页
    }
}

static bool OnPageKey(const char* key, bool long_press) {
    const int delta = std::strcmp(key, "vk_next") == 0 ? 1 : -1;
    switch (s_tab) {
        case PhoneTab::CallLog:
            if (!long_press) {
                CallLogViewPage(delta);
            }
            return true;
        case PhoneTab::Contacts:
            if (!long_press) {
                ContactsViewPage(delta);
            }
            return true;
        default:
            return false;
    }
}

lv_obj_t* PhoneCreateOutlinedButton(lv_obj_t* parent, lv_coord_t width, lv_coord_t height, lv_coord_t radius) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, width, height);
    lv_obj_set_style_bg_color(btn, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_radius(btn, radius, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    return btn;
}

lv_obj_t* PhoneCreateIconButton(lv_obj_t* parent, const char* glyph, lv_coord_t size) {
    lv_obj_t* btn = PhoneCreateOutlinedButton(parent, size, size, kRadius);
    lv_obj_t* icon = lv_label_create(btn);
    lv_label_set_text(icon, glyph);
    lv_obj_set_style_text_font(icon, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(icon, UiColorForeground(), 0);
    lv_obj_center(icon);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    return btn;
}

lv_obj_t* PhoneCreateAvatar(lv_obj_t* parent, std::string_view name, lv_coord_t size) {
    lv_obj_t* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, size, size);
    lv_obj_set_style_border_color(box, UiColorForeground(), 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_radius(box, kRadius, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* label = lv_label_create(box);
    if (name.empty()) {
        lv_label_set_text(label, FONT_AWESOME_USER);
        lv_obj_set_style_text_font(label, &font_awesome_30_1, 0);
    } else {
        // 取首个 UTF-8 字符
        const unsigned char lead = static_cast<unsigned char>(name[0]);
        const size_t len = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        char first[5] = {};
        std::memcpy(first, name.data(), std::min(len, name.size()));
        if (len == 1) {
            first[0] = static_cast<char>(std::toupper(lead));
        }
        lv_label_set_text(label, first);
        lv_obj_set_style_text_font(label, UiFont(UiFontRole::Emphasis), 0);
    }
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_center(label);
    return box;
}

std::string PhoneFormatNumber(std::string_view raw) {
    const bool mobile = raw.size() == 11 && raw[0] == '1' && std::all_of(raw.begin(), raw.end(), [](char c) {
                            return std::isdigit(static_cast<unsigned char>(c));
                        });
    if (!mobile) {
        return std::string(raw);
    }
    char formatted[13];
    std::memcpy(formatted, raw.data(), 3);
    formatted[3] = ' ';
    std::memcpy(formatted + 4, raw.data() + 3, 4);
    formatted[8] = ' ';
    std::memcpy(formatted + 9, raw.data() + 7, 4);
    return std::string(formatted, sizeof(formatted));
}

void PhoneCreateEmptyHint(lv_obj_t* parent, const char* text) {
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, lv_pct(80));
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(label);
}

lv_obj_t* PhoneCreateSingleLineInput(lv_obj_t* parent, const char* hint, lv_coord_t width, lv_coord_t height,
                                    lv_coord_t cursor_width) {
    lv_obj_t* input = lv_textarea_create(parent);
    lv_obj_remove_style_all(input);
    const lv_font_t* font = UiFont();
    lv_obj_set_style_text_font(input, font, LV_PART_MAIN);
    // LVGL 从内容区顶部绘制提示和正文，按字体行高分配上下留白。
    const lv_coord_t vertical_space = std::max<lv_coord_t>(0, height - lv_font_get_line_height(font));
    lv_obj_set_style_pad_top(input, vertical_space / 2, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(input, vertical_space - vertical_space / 2, LV_PART_MAIN);
    lv_textarea_set_one_line(input, true);
    lv_obj_set_size(input, width, height);
    lv_obj_set_scroll_dir(input, LV_DIR_HOR);
    lv_textarea_set_placeholder_text(input, hint);
    lv_obj_set_style_border_color(input, UiColorForeground(), LV_PART_CURSOR);
    lv_obj_set_style_border_width(input, cursor_width, LV_PART_CURSOR);
    lv_obj_set_style_border_side(input, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(input, 0, LV_PART_CURSOR);
    lv_obj_set_style_opa(input, LV_OPA_TRANSP, LV_PART_CURSOR);
    return input;
}

lv_obj_t* PhoneCreateKeyboardOverlay(lv_obj_t* input, lv_obj_t* field, lv_event_cb_t dismiss, void (*confirm)()) {
    lv_obj_t* screen = lv_obj_get_screen(field);
    lv_obj_t* panel = lv_obj_create(screen);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, lv_pct(100), lv_pct(100));
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_CLICKABLE);

    // 保留输入区与键盘的触摸，其余区域点击时收起键盘。
    lv_area_t bounds{};
    lv_obj_get_coords(field, &bounds);
    const lv_coord_t keyboard_top = lv_obj_get_height(screen) - ScreenPinyinInputPreferredHeight();
    auto create_dismiss_area = [&](lv_coord_t y, lv_coord_t height) {
        if (height <= 0) {
            return;
        }
        lv_obj_t* area = lv_obj_create(panel);
        lv_obj_remove_style_all(area);
        lv_obj_set_pos(area, 0, y);
        lv_obj_set_size(area, lv_obj_get_width(screen), height);
        lv_obj_add_flag(area, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(area, dismiss, LV_EVENT_CLICKED, nullptr);
    };
    create_dismiss_area(0, bounds.y1);
    create_dismiss_area(bounds.y2 + 1, keyboard_top - bounds.y2 - 1);

    if (ScreenPinyinInputCreate(panel, input, confirm) == nullptr) {
        lv_obj_delete(panel);
        return nullptr;
    }
    return panel;
}

void PhoneListGesture(lv_event_t* event) {
    ScreenHandlePagedGesture(event, ScrollPhoneList, lv_event_get_user_data(event));
}

bool PhoneListPage(lv_obj_t* list, int delta) {
    return list != nullptr && (ScrollPhoneList(list, delta) || delta > 0);
}

void PhoneRestoreListScroll(lv_obj_t* list, int32_t scroll_y) {
    lv_obj_update_layout(list);
    const int32_t maximum = std::max<int32_t>(0, lv_obj_get_scroll_bottom(list));
    lv_obj_scroll_to_y(list, std::clamp<int32_t>(scroll_y, 0, maximum), LV_ANIM_OFF);
}

lv_obj_t* PhoneCreateListRow(lv_obj_t* list, std::string_view name, lv_coord_t width, lv_coord_t height,
                            lv_coord_t y, lv_coord_t inset, lv_coord_t avatar_size) {
    lv_obj_t* row = lv_obj_create(list);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, width, height);
    lv_obj_set_pos(row, 0, y);
    lv_obj_clear_flag(row, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_t* avatar = PhoneCreateAvatar(row, name, avatar_size);
    lv_obj_set_pos(avatar, inset, (height - avatar_size) / 2);
    return row;
}

void PhoneCreateListTitle(lv_obj_t* row, const char* text, lv_coord_t x, lv_coord_t y, lv_coord_t width) {
    lv_obj_t* title = lv_label_create(row);
    lv_label_set_text(title, text);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(title, width);
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::Emphasis), 0);
    lv_obj_set_pos(title, x, y);
}

lv_obj_t* PhoneCreateListCallButton(lv_obj_t* row, lv_coord_t x, lv_coord_t y, lv_coord_t size,
                                   lv_event_cb_t callback, void* data) {
    lv_obj_t* call = PhoneCreateIconButton(row, FONT_AWESOME_PHONE, size);
    lv_obj_set_pos(call, x, y);
    lv_obj_add_event_cb(call, callback, LV_EVENT_CLICKED, data);
    return call;
}

void PhoneCreateListDivider(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t width) {
    lv_obj_t* line = lv_obj_create(parent);
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, width, 1);
    lv_obj_set_pos(line, x, y);
    lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_40, 0);
}

void PhoneCreateFooterRule(lv_obj_t* parent, lv_coord_t width, lv_coord_t y) {
    lv_obj_t* rule = lv_obj_create(parent);
    lv_obj_remove_style_all(rule);
    lv_obj_set_size(rule, width - 2 * kPad, 2);
    lv_obj_set_pos(rule, kPad, y);
    lv_obj_set_style_bg_color(rule, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
    lv_obj_clear_flag(rule, LV_OBJ_FLAG_CLICKABLE);
}

void PhoneShellShowContactForm(const PhoneContact* contact) try {
    if (contact != nullptr) {
        s_editing_contact = *contact;
    }
    RequestTab(contact == nullptr ? PhoneTab::AddContact : PhoneTab::EditContact);
} catch (const std::bad_alloc&) {
    ESP_LOGE("PhoneUi", "operation=update_ui result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

void PhoneShellShowContacts() {
    RequestTab(PhoneTab::Contacts);
}

void PhoneShellDial(const std::string& number) try {
    // 由列表行内按钮触发：推迟到下一轮 UI 再切页，避免在按钮自身的事件里删除它
    s_pending_dial = number;
    if (!ScreenLvAsync([](void*) {
            if (s_ui.screen == nullptr || s_pending_dial.empty()) {
                return;
            }
            const std::string number = std::move(s_pending_dial);
            s_pending_dial.clear();
            if (s_tab != PhoneTab::Dialpad) {
                ShowTab(PhoneTab::Dialpad);
            }
            DialpadViewDial(number);
        })) {
        s_pending_dial.clear();
        ESP_LOGW("PhoneUi", "operation=dial stage=schedule result=unavailable");
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE("PhoneUi", "operation=update_ui result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

lv_obj_t* PhoneScreen::Create() {
    s_ui = {};
    s_seen_call_sequence = PhoneCallGetSnapshot().sequence;
    s_tab = PhoneTab::Dialpad;
    ScreenSetIsHome(false);

    lv_obj_t* scr = lv_obj_create(nullptr);
    s_ui.screen = scr;
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UiFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    // 公共状态栏：左上角网络信号、时间与电量
    const EpdStatusBar status = ScreenCreateStatusBar(scr);

    s_ui.title_row = lv_obj_create(scr);
    lv_obj_remove_style_all(s_ui.title_row);
    lv_obj_set_size(s_ui.title_row, LV_HOR_RES, kTitleH);
    lv_obj_set_pos(s_ui.title_row, 0, status.height);
    lv_obj_clear_flag(s_ui.title_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* back = PhoneCreateIconButton(s_ui.title_row, FONT_AWESOME_ANGLE_LEFT, kBackSize);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, kPad, 0);
    lv_obj_add_event_cb(back, OnBackClicked, LV_EVENT_CLICKED, nullptr);
    s_ui.title = lv_label_create(s_ui.title_row);
    lv_obj_set_style_text_font(s_ui.title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_align(s_ui.title, LV_ALIGN_LEFT_MID, kPad + kBackSize + UiSx(12), 0);

    s_ui.content_top = status.height;
    s_ui.content_w = LV_HOR_RES;
    s_ui.content_h = LV_VER_RES - status.height;
    s_ui.content = lv_obj_create(scr);
    lv_obj_remove_style_all(s_ui.content);
    lv_obj_set_size(s_ui.content, s_ui.content_w, s_ui.content_h);
    lv_obj_set_pos(s_ui.content, 0, s_ui.content_top);
    lv_obj_clear_flag(s_ui.content, LV_OBJ_FLAG_SCROLLABLE);

    CreateTabBar(scr);
    DialpadViewClearNumber();
    ShowTab(PhoneTab::Dialpad);

    VkKeyScreenDesc keys{PhoneScreen::Create, OnVkKey};
    keys.on_page_key = OnPageKey;
    VkKey_AttachScreen(scr, kScreenId, keys);
    s_page.Bind(scr, {PollViews, nullptr, OnLeave, kPollMs});
    return scr;
}
