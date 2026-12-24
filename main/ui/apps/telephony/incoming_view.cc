#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <esp_timer.h>
#include "assets/lang_cellular.h"
#include "business/telephony/phone_call.h"
#include "business/telephony/phone_contacts.h"
#include "ui/apps/telephony/phone_views.h"
#include "ui/common/drawing/font/font_awesome.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"

static constexpr lv_coord_t kPad = UiSx(14);
static constexpr lv_coord_t kAvatar = UiSx(130);
static constexpr lv_coord_t kInfoTopPct = 12;  // 通话卡片：内容区顶部到头像
static constexpr lv_coord_t kDialpadTop = UiSy(16);
static constexpr lv_coord_t kNameGap = UiSy(24);
static constexpr lv_coord_t kNumberGap = UiSy(10);
static constexpr lv_coord_t kStatusGap = UiSy(12);
static constexpr lv_coord_t kDialpadNameGap = UiSy(8);
static constexpr lv_coord_t kCircleSize = UiSx(128);
static constexpr lv_coord_t kFooterGap = UiSy(18);
static constexpr lv_coord_t kButtonGap = UiSx(48);
static constexpr lv_coord_t kIconTextGap = UiSy(4);
static constexpr lv_coord_t kHeaderRuleGap = UiSy(12);
static constexpr lv_coord_t kDtmfAreaH = UiSy(56);
static constexpr unsigned kDtmfMaxChars = 32;

enum class CallFooterMode : uint8_t {
    Incoming,  // 拒接 / 接听
    InCall,    // 结束 / 拨号键盘或收起
};

struct PhoneIncomingUi {
    lv_obj_t* root = nullptr;
    lv_obj_t* info = nullptr;
    lv_obj_t* avatar = nullptr;
    lv_obj_t* name_lbl = nullptr;
    lv_obj_t* number_lbl = nullptr;
    lv_obj_t* status_lbl = nullptr;
    lv_obj_t* dialpad = nullptr;
    lv_obj_t* dtmf_lbl = nullptr;
    lv_obj_t* footer = nullptr;
    lv_obj_t* buttons[2] = {};
    lv_coord_t width = 0;
    lv_coord_t height = 0;
    lv_coord_t text_w = 0;
    lv_coord_t footer_top = 0;
};

static PhoneIncomingUi s_ui;
static uint32_t s_seen_sequence = 0;
static uint32_t s_seen_contacts = 0;
static int s_seen_elapsed = -1;
static std::string s_shown_name;
static std::string s_shown_number;
static CallFooterMode s_footer_mode = CallFooterMode::Incoming;
static bool s_buttons_enabled = false;
static char s_dtmf[kDtmfMaxChars + 1] = {};

static void BuildFooter(CallFooterMode mode);
static void CreateDialpadPanel();
static void CloseDialpadPanel();

static void DisableButtons() {
    if (!s_buttons_enabled) {
        return;
    }
    s_buttons_enabled = false;
    for (lv_obj_t* btn : s_ui.buttons) {
        if (btn != nullptr) {
            lv_obj_add_state(btn, LV_STATE_DISABLED);
            lv_obj_remove_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        }
    }
}

static void OnRejectClicked(lv_event_t*) {
    PhoneCallReject();
    DisableButtons();
}

static void OnAnswerClicked(lv_event_t*) {
    PhoneCallAnswer();
    DisableButtons();
}

static void OnHangupClicked(lv_event_t*) {
    CloseDialpadPanel();
    PhoneCallHangup();
    DisableButtons();
}

static void OnDialpadClicked(lv_event_t*) {
    if (s_ui.dialpad != nullptr) {
        CloseDialpadPanel();
        return;
    }
    CreateDialpadPanel();
}

static void OnDtmfKeyClicked(lv_event_t* e) {
    const auto* key = static_cast<const PhoneDialKey*>(lv_event_get_user_data(e));
    if (key == nullptr || key->digit[0] == '\0') {
        return;
    }
    const char digit = key->digit[0];
    PhoneCallSendDtmf(digit);
    const size_t len = std::strlen(s_dtmf);
    if (len < kDtmfMaxChars) {
        s_dtmf[len] = digit;
        s_dtmf[len + 1] = '\0';
        lv_label_set_text(s_ui.dtmf_lbl, s_dtmf);
    }
}

static const lv_font_t* NameFont(const char* name) {
    const lv_font_t* large = UiFont(UiFontRole::LargeEmphasis);
    lv_point_t size{};
    lv_text_get_size(&size, name, large, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return size.x <= s_ui.text_w ? large : UiFont(UiFontRole::Emphasis);
}

static void ApplyDialpadCallerLayout() {
    if (s_ui.info == nullptr) {
        return;
    }
    if (s_ui.dialpad != nullptr) {
        lv_obj_set_pos(s_ui.info, 0, kDialpadTop);
        if (s_ui.avatar != nullptr) {
            lv_obj_add_flag(s_ui.avatar, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_add_flag(s_ui.number_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_margin_top(s_ui.name_lbl, 0, 0);
        lv_obj_set_style_margin_top(s_ui.status_lbl, kDialpadNameGap, 0);
        lv_obj_remove_flag(s_ui.name_lbl, LV_OBJ_FLAG_HIDDEN);
        if (s_shown_name.empty()) {
            const char* title = s_shown_number.empty() ? LangString_PHONE_UNKNOWN_NUMBER
                                                       : lv_label_get_text(s_ui.number_lbl);
            lv_label_set_text(s_ui.name_lbl, title);
            lv_obj_set_style_text_font(s_ui.name_lbl, UiFont(UiFontRole::LargeEmphasis), 0);
        }
    } else {
        lv_obj_set_pos(s_ui.info, 0, s_ui.height * kInfoTopPct / 100);
        if (s_ui.avatar != nullptr) {
            lv_obj_remove_flag(s_ui.avatar, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_remove_flag(s_ui.number_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_margin_top(s_ui.name_lbl, kNameGap, 0);
        lv_obj_set_style_margin_top(s_ui.status_lbl, kStatusGap, 0);
        if (s_shown_name.empty()) {
            lv_obj_add_flag(s_ui.name_lbl, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_margin_top(s_ui.number_lbl, kNameGap, 0);
        } else {
            lv_label_set_text(s_ui.name_lbl, s_shown_name.c_str());
            lv_obj_set_style_text_font(s_ui.name_lbl, NameFont(s_shown_name.c_str()), 0);
            lv_obj_remove_flag(s_ui.name_lbl, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_margin_top(s_ui.number_lbl, kNumberGap, 0);
        }
    }
}

static void UpdateCaller(const PhoneCallSnapshot& snap) {
    const auto contacts = PhoneContactsGet();
    const PhoneContact* contact = PhoneFindContact(contacts, snap.number);
    const std::string name = contact != nullptr ? contact->name : std::string();
    const std::string number = snap.number;
    if (s_ui.avatar != nullptr && name == s_shown_name && number == s_shown_number) {
        return;
    }
    if (s_ui.avatar == nullptr || name != s_shown_name) {
        if (s_ui.avatar != nullptr) {
            lv_obj_delete(s_ui.avatar);
        }
        s_ui.avatar = PhoneCreateAvatar(s_ui.info, name, kAvatar);
        if (lv_obj_t* glyph = lv_obj_get_child(s_ui.avatar, 0)) {
            if (!name.empty()) {
                lv_obj_set_style_text_font(glyph, UiFont(UiFontRole::LargeEmphasis), 0);
            }
        }
        lv_obj_move_to_index(s_ui.avatar, 0);
    }
    if (name.empty()) {
        lv_obj_add_flag(s_ui.name_lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(s_ui.name_lbl, name.c_str());
        lv_obj_set_style_text_font(s_ui.name_lbl, NameFont(name.c_str()), 0);
        lv_obj_remove_flag(s_ui.name_lbl, LV_OBJ_FLAG_HIDDEN);
    }
    const std::string formatted = number.empty() ? std::string() : PhoneFormatNumber(number);
    lv_label_set_text(s_ui.number_lbl, number.empty() ? LangString_PHONE_UNKNOWN_NUMBER : formatted.c_str());
    lv_obj_set_style_text_font(s_ui.number_lbl, UiFont(name.empty() ? UiFontRole::LargeEmphasis : UiFontRole::Body),
                               0);
    s_shown_name = name;
    s_shown_number = number;
    ApplyDialpadCallerLayout();
}

static void UpdateStatus(const PhoneCallSnapshot& snap, int elapsed_s) {
    char text[48];
    const char* status = LangString_PHONE_INCOMING_TITLE;
    switch (snap.phase) {
        case PhoneCallPhase::Preparing:
            status = LangString_PHONE_PREPARING;
            break;
        case PhoneCallPhase::Dialing:
            status = LangString_PHONE_DIALING;
            break;
        case PhoneCallPhase::Alerting:
            status = LangString_PHONE_ALERTING;
            break;
        case PhoneCallPhase::Answering:
            status = LangString_PHONE_ANSWERING;
            break;
        case PhoneCallPhase::Active:
            std::snprintf(text, sizeof(text), "%02d:%02d", elapsed_s / 60, elapsed_s % 60);
            status = text;
            break;
        case PhoneCallPhase::Ending:
            status = LangString_PHONE_ENDING;
            break;
        case PhoneCallPhase::Incoming:
        default:
            status = snap.incoming ? LangString_PHONE_INCOMING_TITLE : LangString_PHONE_DIALING;
            break;
    }
    if (std::strcmp(lv_label_get_text(s_ui.status_lbl), status) != 0) {
        lv_label_set_text(s_ui.status_lbl, status);
    }
}

static lv_obj_t* CreateActionButton(bool filled, const char* glyph, bool use_grid, const char* text,
                                    int16_t icon_angle_0_1deg, lv_event_cb_t callback) {
    lv_obj_t* btn = filled ? PhoneCreateFilledButton(s_ui.footer, kCircleSize, kCircleSize, LV_RADIUS_CIRCLE)
                           : PhoneCreateOutlinedButton(s_ui.footer, kCircleSize, kCircleSize, LV_RADIUS_CIRCLE);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(btn, kIconTextGap, 0);
    const lv_color_t fg = filled ? UiColorBackground() : UiColorForeground();
    if (use_grid) {
        PhoneCreateGridGlyph(btn, fg);
    } else {
        lv_obj_t* icon = lv_label_create(btn);
        lv_label_set_text(icon, glyph);
        lv_obj_set_style_text_font(icon, &font_awesome_30_1, 0);
        lv_obj_set_style_text_color(icon, fg, 0);
        lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);
        if (icon_angle_0_1deg != 0) {
            lv_obj_set_style_transform_pivot_x(icon, lv_pct(50), 0);
            lv_obj_set_style_transform_pivot_y(icon, lv_pct(50), 0);
            lv_obj_set_style_transform_angle(icon, icon_angle_0_1deg, 0);
        }
    }
    lv_obj_t* label = lv_label_create(btn);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::CaptionEmphasis), 0);
    lv_obj_set_style_text_color(label, fg, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(label, kCircleSize - UiSx(16));
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn, callback, LV_EVENT_CLICKED, nullptr);
    return btn;
}

static void PlaceFooterButtons(lv_obj_t* left, lv_obj_t* right) {
    const lv_coord_t total_w = kCircleSize * 2 + kButtonGap;
    const lv_coord_t start_x = (s_ui.width - total_w) / 2;
    lv_obj_set_pos(left, start_x, 0);
    lv_obj_set_pos(right, start_x + kCircleSize + kButtonGap, 0);
}

static void BuildFooter(CallFooterMode mode) {
    lv_obj_clean(s_ui.footer);
    s_ui.buttons[0] = s_ui.buttons[1] = nullptr;
    if (mode == CallFooterMode::Incoming) {
        // 拒接：听筒朝下；接听：听筒略右倾
        s_ui.buttons[0] = CreateActionButton(false, FONT_AWESOME_PHONE, false, LangString_PHONE_REJECT, 1800,
                                             OnRejectClicked);
        s_ui.buttons[1] =
            CreateActionButton(true, FONT_AWESOME_PHONE, false, LangString_PHONE_ANSWER, 450, OnAnswerClicked);
    } else {
        s_ui.buttons[0] =
            CreateActionButton(true, FONT_AWESOME_PHONE, false, LangString_PHONE_END_CALL, 1350, OnHangupClicked);
        if (s_ui.dialpad != nullptr) {
            s_ui.buttons[1] = CreateActionButton(false, FONT_AWESOME_ANGLE_DOWN, false,
                                                 LangString_PHONE_COLLAPSE_KEYPAD, 0, OnDialpadClicked);
        } else {
            s_ui.buttons[1] =
                CreateActionButton(false, "", true, LangString_PHONE_TAB_DIALPAD, 0, OnDialpadClicked);
        }
    }
    PlaceFooterButtons(s_ui.buttons[0], s_ui.buttons[1]);
    s_footer_mode = mode;
    s_buttons_enabled = true;
}

static void CloseDialpadPanel() {
    const bool was_open = s_ui.dialpad != nullptr;
    if (s_ui.dialpad != nullptr) {
        lv_obj_delete(s_ui.dialpad);
        s_ui.dialpad = nullptr;
    }
    s_ui.dtmf_lbl = nullptr;
    s_dtmf[0] = '\0';
    ApplyDialpadCallerLayout();
    if (was_open && s_footer_mode == CallFooterMode::InCall) {
        BuildFooter(CallFooterMode::InCall);
    }
}

static void CreateDialpadPanel() {
    if (s_ui.root == nullptr || s_ui.dialpad != nullptr) {
        return;
    }
    s_ui.dialpad = lv_obj_create(s_ui.root);
    s_dtmf[0] = '\0';
    ApplyDialpadCallerLayout();

    const lv_coord_t content_w = s_ui.width - 2 * kPad;
    const lv_font_t* name_font = UiFont(UiFontRole::LargeEmphasis);
    const lv_font_t* status_font = UiFont(UiFontRole::Caption);
    const lv_coord_t header_h =
        name_font->line_height + kDialpadNameGap + status_font->line_height + kHeaderRuleGap;
    const lv_coord_t panel_top = kDialpadTop + header_h;
    const lv_coord_t panel_h = std::max<lv_coord_t>(0, s_ui.footer_top - panel_top);

    lv_obj_remove_style_all(s_ui.dialpad);
    lv_obj_set_size(s_ui.dialpad, s_ui.width, panel_h);
    lv_obj_set_pos(s_ui.dialpad, 0, panel_top);
    lv_obj_set_style_bg_color(s_ui.dialpad, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(s_ui.dialpad, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_ui.dialpad, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));

    const lv_font_t* digit_font = UiFont(UiFontRole::LargeEmphasis);
    const lv_coord_t dtmf_h = std::max(kDtmfAreaH, static_cast<lv_coord_t>(digit_font->line_height + UiSy(8)));
    s_ui.dtmf_lbl = lv_label_create(s_ui.dialpad);
    lv_label_set_text(s_ui.dtmf_lbl, "");
    lv_obj_set_style_text_font(s_ui.dtmf_lbl, digit_font, 0);
    lv_obj_set_style_text_align(s_ui.dtmf_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_ui.dtmf_lbl, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_ui.dtmf_lbl, content_w);
    lv_obj_set_pos(s_ui.dtmf_lbl, kPad, std::max<lv_coord_t>(0, (dtmf_h - digit_font->line_height) / 2));

    const lv_coord_t keys_h = std::max<lv_coord_t>(0, panel_h - dtmf_h);
    const PhoneDialGridLayout grid = PhoneComputeDialGrid(content_w, keys_h);
    for (const auto& key : kPhoneDialKeys) {
        lv_obj_t* btn = PhoneCreateDialKey(s_ui.dialpad, key.digit, key.letters, grid.key_size, OnDtmfKeyClicked,
                                           const_cast<PhoneDialKey*>(&key));
        lv_obj_set_pos(btn, kPad + grid.origin_x + key.col * (grid.key_size + grid.gap),
                       dtmf_h + grid.origin_y + key.row * (grid.key_size + grid.gap));
    }

    BuildFooter(CallFooterMode::InCall);
}

static void Apply(const PhoneCallSnapshot& snap, int elapsed_s, bool caller_changed) {
    if (caller_changed) {
        UpdateCaller(snap);
    }
    UpdateStatus(snap, elapsed_s);
    const CallFooterMode mode =
        snap.phase == PhoneCallPhase::Incoming ? CallFooterMode::Incoming : CallFooterMode::InCall;
    if (mode != s_footer_mode) {
        if (mode == CallFooterMode::Incoming) {
            CloseDialpadPanel();
        }
        BuildFooter(mode);
    }
    if (snap.phase == PhoneCallPhase::Ending) {
        DisableButtons();
    }
}

static int ElapsedSeconds(const PhoneCallSnapshot& snap) {
    if (snap.phase != PhoneCallPhase::Active || snap.active_since_us == 0) {
        return 0;
    }
    return static_cast<int>((esp_timer_get_time() - snap.active_since_us) / 1000000);
}

void IncomingViewCreate(const PhoneViewArea& area) {
    s_ui = {};
    s_shown_name.clear();
    s_shown_number.clear();
    s_dtmf[0] = '\0';
    s_ui.root = area.root;
    s_ui.width = area.width;
    s_ui.height = area.height;
    s_ui.text_w = area.width - 2 * kPad;
    PhoneContactsRequestLoad();

    s_ui.info = lv_obj_create(area.root);
    lv_obj_remove_style_all(s_ui.info);
    lv_obj_set_size(s_ui.info, area.width, LV_SIZE_CONTENT);
    lv_obj_set_pos(s_ui.info, 0, area.height * kInfoTopPct / 100);
    lv_obj_set_flex_flow(s_ui.info, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_ui.info, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(s_ui.info, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));

    s_ui.name_lbl = lv_label_create(s_ui.info);
    lv_label_set_long_mode(s_ui.name_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_ui.name_lbl, s_ui.text_w);
    lv_obj_set_style_text_align(s_ui.name_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_margin_top(s_ui.name_lbl, kNameGap, 0);

    s_ui.number_lbl = lv_label_create(s_ui.info);
    lv_label_set_long_mode(s_ui.number_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_ui.number_lbl, s_ui.text_w);
    lv_obj_set_style_text_align(s_ui.number_lbl, LV_TEXT_ALIGN_CENTER, 0);

    s_ui.status_lbl = lv_label_create(s_ui.info);
    lv_obj_set_style_text_font(s_ui.status_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_align(s_ui.status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_margin_top(s_ui.status_lbl, kStatusGap, 0);
    lv_label_set_text(s_ui.status_lbl, "");

    s_ui.footer_top = area.height - kCircleSize - 2 * kFooterGap;
    PhoneCreateFooterRule(area.root, area.width, s_ui.footer_top);
    s_ui.footer = lv_obj_create(area.root);
    lv_obj_remove_style_all(s_ui.footer);
    lv_obj_set_size(s_ui.footer, area.width, kCircleSize);
    lv_obj_set_pos(s_ui.footer, 0, s_ui.footer_top + kFooterGap);
    lv_obj_clear_flag(s_ui.footer, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));

    const PhoneCallSnapshot snap = PhoneCallGetSnapshot();
    BuildFooter(snap.phase == PhoneCallPhase::Incoming ? CallFooterMode::Incoming : CallFooterMode::InCall);
    s_seen_sequence = snap.sequence;
    s_seen_contacts = PhoneContactsVersion();
    s_seen_elapsed = ElapsedSeconds(snap);
    Apply(snap, s_seen_elapsed, true);
}

void IncomingViewPoll() {
    if (s_ui.info == nullptr) {
        return;
    }
    const PhoneCallSnapshot snap = PhoneCallGetSnapshot();
    const uint32_t contacts = PhoneContactsVersion();
    const int elapsed_s = ElapsedSeconds(snap);
    if (snap.sequence == s_seen_sequence && contacts == s_seen_contacts && elapsed_s == s_seen_elapsed) {
        return;
    }
    const bool caller_changed = snap.sequence != s_seen_sequence || contacts != s_seen_contacts;
    Apply(snap, elapsed_s, caller_changed);
    s_seen_sequence = snap.sequence;
    s_seen_contacts = contacts;
    s_seen_elapsed = elapsed_s;
}

void IncomingViewDestroy() {
    s_ui = {};
    s_shown_name.clear();
    s_shown_number.clear();
    s_buttons_enabled = false;
}
