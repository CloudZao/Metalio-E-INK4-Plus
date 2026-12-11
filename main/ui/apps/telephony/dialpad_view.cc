#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include "assets/lang_cellular.h"
#include "business/telephony/phone_call.h"
#include "ui/apps/telephony/phone_views.h"
#include "ui/common/drawing/font/font_awesome.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/screen_text.h"

static constexpr lv_coord_t kPad = UiSx(24);
static constexpr lv_coord_t kNumberAreaH = UiSy(88);
static constexpr lv_coord_t kBackspaceGlyphW = UiSx(26);
static constexpr lv_coord_t kBackspaceGlyphH = UiSx(18);
static constexpr lv_coord_t kKeysTopGap = UiSy(16);  // 分隔线到按键区，状态行居中其中
static constexpr lv_coord_t kBottomPad = UiSy(12);

struct PhoneDialpadUi {
    lv_obj_t* number_lbl = nullptr;
    lv_obj_t* status_lbl = nullptr;
};

static PhoneDialpadUi s_ui;
static char s_number[kPhoneNumberMaxChars + 1] = {};
static uint32_t s_seen_sequence = 0;
static bool s_long_pressed = false;

static const lv_font_t* DigitFont() {
    return UiFont(UiFontRole::LargeEmphasis);
}

static void RefreshNumber() {
    if (s_ui.number_lbl == nullptr) {
        return;
    }
    lv_label_set_text(s_ui.number_lbl, PhoneFormatNumber(s_number).c_str());
}

static const char* EndText(PhoneCallEnd end) {
    switch (end) {
        case PhoneCallEnd::LocalHangup:
            return LangString_PHONE_ENDED;
        case PhoneCallEnd::RemoteHangup:
            return LangString_PHONE_REMOTE_ENDED;
        case PhoneCallEnd::NeedCellular:
            return LangString_PHONE_NEED_4G;
        case PhoneCallEnd::CellularOff:
            return LangString_CELLULAR_DISABLED;
        case PhoneCallEnd::InternalSim:
            return LangString_PHONE_INTERNAL_SIM;
        case PhoneCallEnd::SimNotReady:
            return LangString_PHONE_SIM_NOT_READY;
        case PhoneCallEnd::ModemBusy:
            return LangString_PHONE_MODEM_BUSY;
        case PhoneCallEnd::DialFailed:
            return LangString_PHONE_DIAL_FAILED;
        case PhoneCallEnd::Busy:
            return LangString_PHONE_BUSY;
        case PhoneCallEnd::NetworkLost:
            return LangString_PHONE_NETWORK_LOST;
        case PhoneCallEnd::StartFailed:
            return LangString_PHONE_START_FAILED;
        case PhoneCallEnd::NoVolte:
            return LangString_PHONE_NO_VOLTE;
        case PhoneCallEnd::AudioRouteFailed:
            return LangString_PHONE_AUDIO_ROUTE_FAILED;
        case PhoneCallEnd::Rejected:
            return LangString_PHONE_REJECTED;
        case PhoneCallEnd::Missed:
            return LangString_PHONE_MISSED;
        case PhoneCallEnd::AnswerFailed:
            return LangString_PHONE_ANSWER_FAILED;
        case PhoneCallEnd::None:
        default:
            return "";
    }
}

// 通话操作由整屏通话页处理，拨号页只显示结束原因。
static void ApplySnapshot(const PhoneCallSnapshot& snap) {
    if (snap.phase != PhoneCallPhase::Idle) {
        lv_label_set_text(s_ui.status_lbl, "");
        return;
    }
    const char* status = snap.incoming && snap.last_end == PhoneCallEnd::AudioRouteFailed
                             ? LangString_PHONE_ANSWER_FAILED
                             : EndText(snap.last_end);
    lv_label_set_text(s_ui.status_lbl, status);
}

static void AppendChar(char c) {
    const size_t len = std::strlen(s_number);
    if (len >= kPhoneNumberMaxChars || (c == '+' && len != 0)) {
        return;
    }
    s_number[len] = c;
    s_number[len + 1] = '\0';
    RefreshNumber();
}

static void OnKeyClicked(lv_event_t* e) {
    const auto* key = static_cast<const PhoneDialKey*>(lv_event_get_user_data(e));
    if (s_long_pressed) {
        s_long_pressed = false;
        return;
    }
    if (key != nullptr) {
        AppendChar(key->digit[0]);
    }
}

static void OnZeroLongPressed(lv_event_t*) {
    s_long_pressed = true;
    AppendChar('+');
}

static void OnBackspaceClicked(lv_event_t*) {
    const size_t len = std::strlen(s_number);
    if (len > 0) {
        s_number[len - 1] = '\0';
        RefreshNumber();
    }
}

static void OnBackspaceLongPressed(lv_event_t*) {
    s_number[0] = '\0';
    RefreshNumber();
}

static void StartDial() {
    if (s_number[0] == '\0') {
        return;
    }
    PhoneCallDial(s_number);
    DialpadViewPoll();
}

static void OnActionClicked(lv_event_t*) {
    StartDial();
}

static lv_obj_t* CreateBackspaceButton(lv_obj_t* parent, lv_coord_t size) {
    static constexpr lv_coord_t W = kBackspaceGlyphW;
    static constexpr lv_coord_t H = kBackspaceGlyphH;
    static constexpr lv_coord_t T = W * 3 / 10;
    static const lv_point_precise_t kFrame[] = {{T, 1}, {W - 1, 1}, {W - 1, H - 1}, {T, H - 1}, {1, H / 2}, {T, 1}};
    static const lv_point_precise_t kCross1[] = {{W * 9 / 20, H * 3 / 10}, {W * 15 / 20, H * 7 / 10}};
    static const lv_point_precise_t kCross2[] = {{W * 15 / 20, H * 3 / 10}, {W * 9 / 20, H * 7 / 10}};

    lv_obj_t* btn = PhoneCreateOutlinedButton(parent, size, size, LV_RADIUS_CIRCLE);
    lv_obj_t* glyph = lv_obj_create(btn);
    lv_obj_remove_style_all(glyph);
    lv_obj_set_size(glyph, W, H);
    lv_obj_center(glyph);
    lv_obj_clear_flag(glyph, LV_OBJ_FLAG_CLICKABLE);
    const struct {
        const lv_point_precise_t* points;
        uint32_t count;
    } kParts[] = {{kFrame, 6}, {kCross1, 2}, {kCross2, 2}};
    for (const auto& part : kParts) {
        lv_obj_t* line = lv_line_create(glyph);
        lv_line_set_points(line, part.points, part.count);
        lv_obj_set_style_line_width(line, 2, 0);
        lv_obj_set_style_line_rounded(line, true, 0);
        lv_obj_set_style_line_color(line, UiColorForeground(), 0);
    }
    return btn;
}

static lv_coord_t DialColLeft(const PhoneDialGridLayout& grid, int col) {
    return kPad + grid.origin_x + col * (grid.key_size + grid.gap);
}

void DialpadViewCreate(const PhoneViewArea& area) {
    s_ui = {};
    lv_obj_t* root = area.root;
    const lv_coord_t content_w = area.width - 2 * kPad;
    const lv_font_t* number_font = DigitFont();

    s_ui.number_lbl = lv_label_create(root);
    lv_obj_set_style_text_font(s_ui.number_lbl, number_font, 0);
    lv_obj_set_style_text_align(s_ui.number_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_ui.number_lbl, LV_LABEL_LONG_SCROLL);
    lv_obj_set_width(s_ui.number_lbl, content_w);
    lv_obj_set_pos(s_ui.number_lbl, kPad, (kNumberAreaH - number_font->line_height) / 2);

    const lv_coord_t line_y = kNumberAreaH;
    lv_obj_t* line = lv_obj_create(root);
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, content_w, 1);
    lv_obj_set_pos(line, kPad, line_y);
    lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_50, 0);

    const lv_coord_t status_h = ScreenTextHeight(UiFont(UiFontRole::Caption), 1);
    s_ui.status_lbl = lv_label_create(root);
    lv_label_set_text(s_ui.status_lbl, "");
    lv_obj_set_style_text_font(s_ui.status_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_align(s_ui.status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_ui.status_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_size(s_ui.status_lbl, content_w, status_h);
    lv_obj_set_pos(s_ui.status_lbl, kPad, line_y + std::max<lv_coord_t>(0, (kKeysTopGap - status_h) / 2));

    // 4 行数字键 + 1 行操作键共用等距网格，拨打对中列、退格对右列
    const lv_coord_t block_top = line_y + std::max(kKeysTopGap, status_h);
    const lv_coord_t block_h = std::max<lv_coord_t>(0, area.height - block_top - kBottomPad);
    const PhoneDialGridLayout grid = PhoneComputeDialGrid(content_w, block_h, 5);
    for (const auto& k : kPhoneDialKeys) {
        lv_obj_t* btn = PhoneCreateDialKey(root, k.digit, k.letters, grid.key_size, OnKeyClicked,
                                           const_cast<PhoneDialKey*>(&k));
        if (k.digit[0] == '0') {
            lv_obj_add_event_cb(btn, OnZeroLongPressed, LV_EVENT_LONG_PRESSED, nullptr);
        }
        lv_obj_set_pos(btn, DialColLeft(grid, k.col),
                       block_top + grid.origin_y + k.row * (grid.key_size + grid.gap));
    }

    const lv_coord_t action_y = block_top + grid.origin_y + 4 * (grid.key_size + grid.gap);
    lv_obj_t* action_btn = PhoneCreateFilledButton(root, grid.key_size, grid.key_size, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_color(action_btn, UiColorForeground(), 0);
    lv_obj_set_pos(action_btn, DialColLeft(grid, 1), action_y);
    lv_obj_add_event_cb(action_btn, OnActionClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* action_icon = lv_label_create(action_btn);
    lv_label_set_text(action_icon, FONT_AWESOME_PHONE);
    lv_obj_set_style_text_font(action_icon, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(action_icon, UiColorBackground(), 0);
    lv_obj_center(action_icon);

    lv_obj_t* backspace_btn = CreateBackspaceButton(root, grid.key_size);
    lv_obj_set_pos(backspace_btn, DialColLeft(grid, 2), action_y);
    lv_obj_add_event_cb(backspace_btn, OnBackspaceClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(backspace_btn, OnBackspaceLongPressed, LV_EVENT_LONG_PRESSED, nullptr);

    const PhoneCallSnapshot snap = PhoneCallGetSnapshot();
    s_seen_sequence = snap.sequence;
    s_long_pressed = false;
    RefreshNumber();
    ApplySnapshot(snap);
}

void DialpadViewPoll() {
    if (s_ui.status_lbl == nullptr) {
        return;
    }
    const PhoneCallSnapshot snap = PhoneCallGetSnapshot();
    if (snap.sequence == s_seen_sequence) {
        return;
    }
    s_seen_sequence = snap.sequence;
    ApplySnapshot(snap);
}

void DialpadViewClearNumber() {
    s_number[0] = '\0';
    RefreshNumber();
}

void DialpadViewDestroy() {
    s_ui = {};
}
