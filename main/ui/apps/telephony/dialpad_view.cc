#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <esp_timer.h>
#include "assets/lang_cellular.h"
#include "business/telephony/phone_call.h"
#include "ui/apps/telephony/phone_views.h"
#include "ui/common/drawing/font/font_awesome.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/widgets/screen_text.h"

static constexpr lv_coord_t kPad = UiSx(23);
static constexpr lv_coord_t kKeyGapX = UiSx(15);
static constexpr lv_coord_t kKeyGapY = UiSy(22);
static constexpr lv_coord_t kKeyRadius = UiSx(16);
static constexpr lv_coord_t kRadius = UiSx(10);
static constexpr lv_coord_t kNumberAreaH = UiSy(110);  // 号码区高度，即分隔线位置
static constexpr lv_coord_t kBackspaceSize = UiSx(40);
static constexpr lv_coord_t kBackspaceGlyphW = UiSx(22);
static constexpr lv_coord_t kBackspaceGlyphH = UiSx(16);
static constexpr lv_coord_t kKeysTopGap = UiSy(30);  // 分隔线到按键，状态行居中其中
static constexpr lv_coord_t kKeysBottomGap = UiSy(36);
static constexpr lv_coord_t kKeyTextGap = UiSy(4);  // 按键数字底与字母顶之间
static constexpr lv_coord_t kActionH = UiSy(62);
static constexpr lv_coord_t kActionGap = UiSy(34);

struct PhoneDialKey {
    const char* digit;    // 拨号字符
    const char* letters;  // 按键对应的字母提示
    int row;              // 键盘行位置
    int col;              // 键盘列位置
};

static const PhoneDialKey kKeys[] = {
    {"1", "", 0, 0},     {"2", "ABC", 0, 1}, {"3", "DEF", 0, 2},  {"4", "GHI", 1, 0},
    {"5", "JKL", 1, 1},  {"6", "MNO", 1, 2}, {"7", "PQRS", 2, 0}, {"8", "TUV", 2, 1},
    {"9", "WXYZ", 2, 2}, {"*", "", 3, 0},    {"0", "+", 3, 1},    {"#", "", 3, 2},
};

struct PhoneDialpadUi {
    lv_obj_t* number_lbl = nullptr;   // 拨号号码标签
    lv_obj_t* status_lbl = nullptr;   // 通话状态标签
    lv_obj_t* action_btn = nullptr;   // 拨号或挂断按钮
    lv_obj_t* action_icon = nullptr;  // 拨号或挂断图标
    lv_obj_t* action_lbl = nullptr;   // 拨号或挂断文案
};

struct PhoneGlyphSpan {
    lv_coord_t top;     // 墨迹上沿，相对标签顶部
    lv_coord_t bottom;  // 墨迹下沿，相对标签顶部
};

static PhoneDialpadUi s_ui;
static char s_number[kPhoneNumberMaxChars + 1] = {};
static uint32_t s_seen_sequence = 0;
static int s_seen_elapsed = -1;
static bool s_calling = false;
static bool s_long_pressed = false;  // 长按 0 输入 + 后吞掉随后的 CLICKED

static const lv_font_t* DigitFont() {
    return UiFont(UiFontRole::LargeEmphasis);
}

static void RefreshNumber() {
    if (s_ui.number_lbl == nullptr) {
        return;
    }
    lv_label_set_text(s_ui.number_lbl, PhoneFormatNumber(s_number).c_str());
}

static void RefreshActionButton() {
    if (s_ui.action_btn == nullptr) {
        return;
    }
    const lv_color_t fill = s_calling ? UiColorBackground() : UiColorForeground();
    const lv_color_t text = s_calling ? UiColorForeground() : UiColorBackground();
    lv_obj_set_style_bg_color(s_ui.action_btn, fill, 0);
    lv_obj_set_style_border_width(s_ui.action_btn, s_calling ? 3 : 0, 0);
    lv_obj_set_style_text_color(s_ui.action_icon, text, 0);
    lv_obj_set_style_text_color(s_ui.action_lbl, text, 0);
    lv_label_set_text(s_ui.action_lbl, s_calling ? LangString_PHONE_HANGUP : LangString_PHONE_DIAL);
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
        case PhoneCallEnd::None:
        default:
            return "";
    }
}

static void ApplySnapshot(const PhoneCallSnapshot& snap, int elapsed_s) {
    s_calling = snap.phase != PhoneCallPhase::Idle;
    RefreshActionButton();
    char text[48];
    const char* status = "";
    switch (snap.phase) {
        case PhoneCallPhase::Idle:
            status = EndText(snap.last_end);
            break;
        case PhoneCallPhase::Preparing:
            status = LangString_PHONE_PREPARING;
            break;
        case PhoneCallPhase::Dialing:
            status = LangString_PHONE_DIALING;
            break;
        case PhoneCallPhase::Alerting:
            status = LangString_PHONE_ALERTING;
            break;
        case PhoneCallPhase::Active:
            std::snprintf(text, sizeof(text), LangString_PHONE_ACTIVE_FMT, elapsed_s / 60, elapsed_s % 60);
            status = text;
            break;
        case PhoneCallPhase::Ending:
            status = LangString_PHONE_ENDING;
            break;
    }
    lv_label_set_text(s_ui.status_lbl, status);
}

static void AppendChar(char c) {
    const size_t len = std::strlen(s_number);
    if (s_calling || len >= kPhoneNumberMaxChars || (c == '+' && len != 0)) {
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
    if (!s_calling && len > 0) {
        s_number[len - 1] = '\0';
        RefreshNumber();
    }
}

static void OnBackspaceLongPressed(lv_event_t*) {
    if (!s_calling) {
        s_number[0] = '\0';
        RefreshNumber();
    }
}

static void StartDial() {
    if (s_number[0] == '\0') {
        return;
    }
    PhoneCallDial(s_number);
    DialpadViewPoll();
}

static void OnActionClicked(lv_event_t*) {
    if (s_calling) {
        PhoneCallHangup();
    } else {
        StartDial();
    }
}

// 单行 ASCII 文本在标签内的墨迹纵向范围；无可见字形时退回整行
static PhoneGlyphSpan MeasureGlyphSpan(const lv_font_t* font, const char* text) {
    PhoneGlyphSpan span{LV_COORD_MAX, LV_COORD_MIN};
    for (const char* p = text; *p != '\0'; ++p) {
        lv_font_glyph_dsc_t g{};
        if (!lv_font_get_glyph_dsc(font, &g, static_cast<uint8_t>(*p), 0) || g.box_h == 0) {
            continue;
        }
        const lv_coord_t top = font->line_height - font->base_line - g.box_h - g.ofs_y;
        span.top = std::min(span.top, top);
        span.bottom = std::max<lv_coord_t>(span.bottom, top + g.box_h);
    }
    if (span.top > span.bottom) {
        return {0, static_cast<lv_coord_t>(font->line_height)};
    }
    return span;
}

static lv_obj_t* CreateKey(lv_obj_t* parent, const PhoneDialKey& key, lv_coord_t w, lv_coord_t h) {
    lv_obj_t* btn = PhoneCreateOutlinedButton(parent, w, h, kKeyRadius);
    lv_obj_add_flag(btn, kTouchUiOwnsHorizontalDrag);
    lv_obj_add_event_cb(btn, OnKeyClicked, LV_EVENT_CLICKED, const_cast<PhoneDialKey*>(&key));
    if (key.digit[0] == '0') {
        lv_obj_add_event_cb(btn, OnZeroLongPressed, LV_EVENT_LONG_PRESSED, nullptr);
    }
    lv_obj_t* digit = lv_label_create(btn);
    lv_label_set_text(digit, key.digit);
    lv_obj_set_style_text_font(digit, DigitFont(), 0);
    lv_obj_clear_flag(digit, LV_OBJ_FLAG_CLICKABLE);
    // 按字形实际墨迹上下沿排版，不受各字体行框留白影响
    const PhoneGlyphSpan digit_span = MeasureGlyphSpan(DigitFont(), key.digit);
    const lv_coord_t digit_ink = digit_span.bottom - digit_span.top;
    if (key.letters[0] == '\0') {
        lv_obj_align(digit, LV_ALIGN_TOP_MID, 0, (h - digit_ink) / 2 - digit_span.top);
        return btn;
    }
    const lv_font_t* letters_font = UiFont(UiFontRole::Caption);
    const PhoneGlyphSpan letters_span = MeasureGlyphSpan(letters_font, key.letters);
    const lv_coord_t group_top = (h - digit_ink - kKeyTextGap - (letters_span.bottom - letters_span.top)) / 2;
    lv_obj_align(digit, LV_ALIGN_TOP_MID, 0, group_top - digit_span.top);
    lv_obj_t* letters = lv_label_create(btn);
    lv_label_set_text(letters, key.letters);
    lv_obj_set_style_text_font(letters, letters_font, 0);
    lv_obj_clear_flag(letters, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(letters, LV_ALIGN_TOP_MID, 0, group_top + digit_ink + kKeyTextGap - letters_span.top);
    return btn;
}

// 退格键：图标字体中没有退格符号，用折线画左尖头框加叉号
static lv_obj_t* CreateBackspaceButton(lv_obj_t* parent) {
    static constexpr lv_coord_t W = kBackspaceGlyphW;
    static constexpr lv_coord_t H = kBackspaceGlyphH;
    static constexpr lv_coord_t T = W * 3 / 10;  // 尖头宽度
    static const lv_point_precise_t kFrame[] = {{T, 1}, {W - 1, 1}, {W - 1, H - 1}, {T, H - 1}, {1, H / 2}, {T, 1}};
    static const lv_point_precise_t kCross1[] = {{W * 9 / 20, H * 3 / 10}, {W * 15 / 20, H * 7 / 10}};
    static const lv_point_precise_t kCross2[] = {{W * 15 / 20, H * 3 / 10}, {W * 9 / 20, H * 7 / 10}};

    lv_obj_t* btn = PhoneCreateIconButton(parent, "", kBackspaceSize);
    lv_obj_t* glyph = lv_obj_create(btn);
    lv_obj_remove_style_all(glyph);
    lv_obj_set_size(glyph, W, H);
    lv_obj_center(glyph);
    lv_obj_clear_flag(glyph, LV_OBJ_FLAG_CLICKABLE);
    const struct {
        const lv_point_precise_t* points;  // 折线顶点
        uint32_t count;                    // 顶点数量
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

void DialpadViewCreate(const PhoneViewArea& area) {
    s_ui = {};
    lv_obj_t* root = area.root;
    const lv_coord_t content_w = area.width - 2 * kPad;

    // 号码区：大号号码居中，右侧退格；下方分隔线
    const lv_coord_t number_mid = kNumberAreaH / 2;
    const lv_font_t* number_font = DigitFont();
    s_ui.number_lbl = lv_label_create(root);
    lv_obj_set_style_text_font(s_ui.number_lbl, number_font, 0);
    lv_obj_set_style_text_align(s_ui.number_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_ui.number_lbl, LV_LABEL_LONG_SCROLL);
    lv_obj_set_width(s_ui.number_lbl, content_w - 2 * (kBackspaceSize + UiSx(6)));
    lv_obj_set_pos(s_ui.number_lbl, kPad + kBackspaceSize + UiSx(6), number_mid - number_font->line_height / 2);

    lv_obj_t* backspace = CreateBackspaceButton(root);
    lv_obj_align(backspace, LV_ALIGN_TOP_RIGHT, -kPad, number_mid - kBackspaceSize / 2);
    lv_obj_add_event_cb(backspace, OnBackspaceClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(backspace, OnBackspaceLongPressed, LV_EVENT_LONG_PRESSED, nullptr);

    const lv_coord_t line_y = kNumberAreaH;
    lv_obj_t* line = lv_obj_create(root);
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, content_w, 1);
    lv_obj_set_pos(line, kPad, line_y);
    lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_50, 0);

    // 状态行：单行，居中于分隔线与按键之间
    const lv_coord_t status_h = ScreenTextHeight(UiFont(UiFontRole::Caption), 1);
    s_ui.status_lbl = lv_label_create(root);
    lv_label_set_text(s_ui.status_lbl, "");
    lv_obj_set_style_text_font(s_ui.status_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_align(s_ui.status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_ui.status_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_size(s_ui.status_lbl, content_w, status_h);
    lv_obj_set_pos(s_ui.status_lbl, kPad, line_y + std::max<lv_coord_t>(0, (kKeysTopGap - status_h) / 2));

    // 底部通栏「拨打」按钮
    s_ui.action_btn = lv_obj_create(root);
    lv_obj_remove_style_all(s_ui.action_btn);
    lv_obj_set_size(s_ui.action_btn, content_w, kActionH);
    lv_obj_align(s_ui.action_btn, LV_ALIGN_BOTTOM_MID, 0, -kActionGap);
    lv_obj_set_style_bg_opa(s_ui.action_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_ui.action_btn, UiColorForeground(), 0);
    lv_obj_set_style_radius(s_ui.action_btn, kRadius, 0);
    lv_obj_set_flex_flow(s_ui.action_btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ui.action_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_ui.action_btn, UiSx(10), 0);
    lv_obj_clear_flag(s_ui.action_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ui.action_btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(s_ui.action_btn);
    lv_obj_add_event_cb(s_ui.action_btn, OnActionClicked, LV_EVENT_CLICKED, nullptr);
    s_ui.action_icon = lv_label_create(s_ui.action_btn);
    lv_label_set_text(s_ui.action_icon, FONT_AWESOME_PHONE);
    lv_obj_set_style_text_font(s_ui.action_icon, &font_awesome_30_1, 0);
    s_ui.action_lbl = lv_label_create(s_ui.action_btn);
    lv_obj_set_style_text_font(s_ui.action_lbl, UiFont(UiFontRole::LargeEmphasis), 0);

    // 4×3 圆角按键，填满状态行与拨打按钮之间
    const lv_coord_t keys_top = line_y + std::max(kKeysTopGap, status_h);
    const lv_coord_t keys_bottom = area.height - kActionH - kActionGap - kKeysBottomGap;
    const lv_coord_t key_w = (content_w - 2 * kKeyGapX) / 3;
    const lv_coord_t key_h = (keys_bottom - keys_top - 3 * kKeyGapY) / 4;
    for (const auto& k : kKeys) {
        lv_obj_t* btn = CreateKey(root, k, key_w, key_h);
        lv_obj_set_pos(btn, kPad + k.col * (key_w + kKeyGapX), keys_top + k.row * (key_h + kKeyGapY));
    }

    const PhoneCallSnapshot snap = PhoneCallGetSnapshot();
    s_seen_sequence = snap.sequence;
    s_seen_elapsed = -1;
    s_calling = snap.phase != PhoneCallPhase::Idle;
    s_long_pressed = false;
    RefreshNumber();
    RefreshActionButton();
}

void DialpadViewPoll() {
    if (s_ui.status_lbl == nullptr) {
        return;
    }
    const PhoneCallSnapshot snap = PhoneCallGetSnapshot();
    int elapsed_s = -1;
    if (snap.phase == PhoneCallPhase::Active && snap.active_since_us > 0) {
        elapsed_s = static_cast<int>((esp_timer_get_time() - snap.active_since_us) / 1000000);
    }
    if (snap.sequence == s_seen_sequence && elapsed_s == s_seen_elapsed) {
        return;
    }
    s_seen_sequence = snap.sequence;
    s_seen_elapsed = elapsed_s;
    ApplySnapshot(snap, elapsed_s);
}

void DialpadViewDial(const std::string& number) {
    if (s_calling || s_ui.number_lbl == nullptr) {
        return;
    }
    std::snprintf(s_number, sizeof(s_number), "%s", number.c_str());
    RefreshNumber();
    StartDial();
}

void DialpadViewClearNumber() {
    s_number[0] = '\0';
    RefreshNumber();
}

void DialpadViewDestroy() {
    s_ui = {};
}
