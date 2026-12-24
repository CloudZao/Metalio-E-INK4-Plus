#include <cstdint>
#include <algorithm>
#include <new>
#include <string>
#include <esp_log.h>
#include "assets/lang_bluetooth.h"
#include "ui/common/widgets/screen_keyboard.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/drawing/adapter/epd_refresh.h"

struct ScreenKeyboardSession {
    lv_obj_t* root = nullptr; // 会话所属的键盘卡片
    lv_obj_t* input = nullptr; // 输入框删除时解除绑定
    lv_obj_t* field = nullptr; // 允许继续编辑的输入区域
    lv_obj_t* content = nullptr; // 随键盘收缩的内容视口，输入栏始终由页面持有
    lv_coord_t content_height = 0; // 键盘收起时恢复的原始高度样式
    lv_coord_t content_limit = 0; // 展开前的实际视口高度
    std::string hint; // 编辑期间暂存的占位提示
    std::function<void()> dismiss; // 可选的业务布局或容器清理
    UiModal modal; // 返回及离页事件的所有权
    ScreenKeyboardSession* next = nullptr; // UI 任务内维护的会话链表
    bool active = false; // 当前是否处于编辑状态
};

static ScreenKeyboardSession* s_keyboard_sessions = nullptr;

static bool KeyboardContains(lv_obj_t* parent, lv_obj_t* object) {
    for (; object; object = lv_obj_get_parent(object)) {
        if (object == parent) {
            return true;
        }
    }
    return false;
}

static ScreenKeyboardSession* KeyboardSession(lv_obj_t* root) {
    for (auto* session = s_keyboard_sessions; session; session = session->next) {
        if (session->root == root) {
            return session;
        }
    }
    return nullptr;
}

static void KeyboardFitContent(ScreenKeyboardSession* session) {
    if (!session->content) {
        return;
    }
    lv_coord_t height = session->content_height;
    if (session->active) {
        lv_area_t parent, content;
        lv_obj_get_content_coords(lv_obj_get_parent(session->root), &parent);
        lv_obj_get_coords(session->content, &content);
        height = std::min<lv_coord_t>(session->content_limit,
            parent.y2 + 1 - lv_obj_get_style_height(session->root, LV_PART_MAIN) - content.y1 - UiSy(8));
    }
    lv_obj_set_height(session->content, session->active ? std::max<lv_coord_t>(1, height) : height);
    if (!session->active) {
        lv_obj_update_layout(session->content);
    }
}

static void KeyboardSetActive(ScreenKeyboardSession* session, bool active) {
    session->active = active;
    KeyboardFitContent(session);
    if (!session->input) {
        return;
    }
    auto* input = session->input;
    lv_textarea_set_placeholder_text(input, active ? "" : session->hint.c_str());
    lv_obj_set_state(input, LV_STATE_FOCUSED, active);
    // 显式指定光标边框透明度，避免清除主题后只设置宽度仍不可见。
    lv_obj_set_style_anim_duration(input, 0, LV_PART_CURSOR);
    lv_obj_set_style_bg_opa(input, LV_OPA_TRANSP, LV_PART_CURSOR);
    lv_obj_set_style_border_color(input, UiColorForeground(), LV_PART_CURSOR);
    lv_obj_set_style_border_opa(input, LV_OPA_COVER, LV_PART_CURSOR);
    lv_obj_set_style_border_width(input, UiSx(2), LV_PART_CURSOR);
    lv_obj_set_style_border_side(input, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_pad_all(input, 0, LV_PART_CURSOR);
    lv_obj_set_style_pad_left(input, -UiSx(2), LV_PART_CURSOR);
    lv_obj_set_style_opa(input, active ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_CURSOR);
    if (active) {
        lv_obj_send_event(input, LV_EVENT_FOCUSED, nullptr);
    }
}

static void KeyboardHide(ScreenKeyboardSession* session) {
    KeyboardSetActive(session, false);
    lv_obj_add_flag(session->root, LV_OBJ_FLAG_HIDDEN);
    lv_display_send_event(lv_obj_get_display(session->root), LV_EVENT_INDEV_RESET, nullptr);
    EpdRequestScreenChange();
    // 回调可以销毁会话及其父页面，调用后不再访问会话。
    auto dismiss = session->dismiss;
    if (dismiss) {
        dismiss();
    }
}

static void KeyboardPointerEvent(lv_event_t* event) {
    auto* session = static_cast<ScreenKeyboardSession*>(lv_event_get_user_data(event));
    if (!session->active || !UiModal::IsTop(session->root)) {
        return;
    }
    auto* target = static_cast<lv_obj_t*>(lv_event_get_param(event));
    if (KeyboardContains(session->root, target) || KeyboardContains(session->input, target) ||
        KeyboardContains(session->field, target)) {
        return;
    }
    auto* indev = static_cast<lv_indev_t*>(lv_event_get_target(event));
    lv_indev_reset(indev, nullptr);
    lv_indev_wait_release(indev);
    KeyboardHide(session);
}

static void KeyboardInputEvent(lv_event_t* event) {
    auto* session = static_cast<ScreenKeyboardSession*>(lv_event_get_user_data(event));
    if (lv_event_get_target_obj(event) == session->content && lv_event_get_code(event) == LV_EVENT_DELETE) {
        KeyboardSetActive(session, false);
        lv_obj_add_flag(session->root, LV_OBJ_FLAG_HIDDEN);
        session->content = nullptr;
        session->field = nullptr;
        return;
    }
    if (lv_event_get_target_obj(event) != session->input) {
        return;
    }
    if (lv_event_get_code(event) == LV_EVENT_DELETE) {
        session->input = nullptr;
        session->field = nullptr;
        KeyboardSetActive(session, false);
        lv_obj_add_flag(session->root, LV_OBJ_FLAG_HIDDEN);
    } else if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        ScreenKeyboardShow(session->root);
    }
}

static void KeyboardCardEvent(lv_event_t* event) {
    auto* session = static_cast<ScreenKeyboardSession*>(lv_event_get_user_data(event));
    if (lv_event_get_target_obj(event) != session->root) {
        return;
    }
    if (lv_event_get_code(event) == LV_EVENT_SIZE_CHANGED) {
        KeyboardFitContent(session);
        return;
    }
    if (lv_event_get_code(event) != LV_EVENT_DELETE) {
        return;
    }
    KeyboardSetActive(session, false);
    EpdRequestScreenChange();
    if (session->input) {
        lv_obj_remove_event_cb_with_user_data(session->input, KeyboardInputEvent, session);
    }
    if (session->content) {
        lv_obj_remove_event_cb_with_user_data(session->content, KeyboardInputEvent, session);
    }
    for (auto* indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev)) {
        lv_indev_remove_event_cb_with_user_data(indev, KeyboardPointerEvent, session);
    }
    auto** link = &s_keyboard_sessions;
    while (*link && *link != session) {
        link = &(*link)->next;
    }
    if (*link) {
        *link = session->next;
    }
    delete session;
}

void ScreenKeyboardPrepareInput(lv_obj_t* input) {
    lv_obj_remove_state(input, LV_STATE_FOCUSED);
    lv_obj_set_style_anim_duration(input, 0, LV_PART_CURSOR);
    lv_obj_set_style_opa(input, LV_OPA_TRANSP, LV_PART_CURSOR);
}

void ScreenKeyboardBindInput(lv_obj_t* keyboard, lv_obj_t* input, std::function<void()> dismiss,
                             lv_obj_t* field, lv_obj_t* content) {
    auto* session = KeyboardSession(keyboard);
    if (!session) {
        return;
    }
    if (session->input != input) {
        std::string hint = input ? lv_textarea_get_placeholder_text(input) : "";
        KeyboardSetActive(session, false);
        if (session->input) {
            lv_obj_remove_event_cb_with_user_data(session->input, KeyboardInputEvent, session);
        }
        session->input = input;
        session->hint = std::move(hint);
        if (input) {
            lv_obj_add_event_cb(input, KeyboardInputEvent, LV_EVENT_ALL, session);
        }
    }
    if (session->content != content) {
        if (session->content) {
            KeyboardSetActive(session, false);
            lv_obj_remove_event_cb_with_user_data(session->content, KeyboardInputEvent, session);
        }
        session->content = nullptr;
        if (content) {
            lv_obj_update_layout(content);
            session->content_height = lv_obj_get_style_height(content, LV_PART_MAIN);
            session->content_limit = lv_obj_get_height(content);
            lv_obj_add_event_cb(content, KeyboardInputEvent, LV_EVENT_DELETE, session);
        }
        session->content = content;
    }
    session->field = field ? field : input;
    session->dismiss = std::move(dismiss);
    KeyboardFitContent(session);
    ScreenKeyboardShow(keyboard);
}

void ScreenKeyboardShow(lv_obj_t* keyboard) {
    if (auto* session = KeyboardSession(keyboard)) {
        if (session->active && !lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN)) {
            return;
        }
        // 切换输入目标时由公共层结束旧会话，避免两个输入框同时持有焦点。
        while (true) {
            ScreenKeyboardSession* previous = nullptr;
            for (auto* current = s_keyboard_sessions; current; current = current->next) {
                if (current != session && current->active && lv_obj_is_visible(current->root)) {
                    previous = current;
                    break;
                }
            }
            if (!previous) {
                break;
            }
            KeyboardHide(previous);
            session = KeyboardSession(keyboard);
            if (!session) {
                return;
            }
        }
        lv_obj_remove_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
        KeyboardSetActive(session, true);
        lv_obj_move_foreground(keyboard);
        EpdRequestScreenChange();
    }
}

bool ScreenKeyboardDismiss() {
    for (auto* session = s_keyboard_sessions; session; session = session->next) {
        if (session->active && UiModal::IsTop(session->root)) {
            KeyboardHide(session);
            return true;
        }
    }
    return false;
}

enum class ScreenKeyboardKbMode : uint8_t { kEn = 0, kSym = 1, kMore = 2 };  // 英文、数字符号、扩展符号
static constexpr int kKbCols = 10;                                           // 每行键位上限
static constexpr int kKbRows = 4;                                            // 固定四行
static constexpr int kKbKeysCap = kKbCols * kKbRows;                         // 键位容量
static constexpr lv_coord_t kKbGap = UiSx(7);                                // 按键间距

enum class ScreenKeyboardKbAction : uint8_t {
    kChar = 0,   // 输入字符
    kBackspace,  // 删除末尾字符
    kLanguage,   // 切换输入语言
    kShift,      // 切换大小写
    kModeEn,     // 切换英文
    kModeSym,    // 切换数字与常用符号
    kModeMore,   // 切换扩展符号
    kConfirm,    // 确认当前输入
    kSpace,      // 输入空格
    kReturn,     // 输入回车
    kEmpty,      // 不创建按键
};

struct ScreenKeyboardKbKeyDesc {
    const char* label = nullptr;                                    // 显示
    ScreenKeyboardKbAction action = ScreenKeyboardKbAction::kChar;  // 按键动作
};

static void Strip(lv_obj_t* obj) {
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

lv_obj_t* ScreenKeyboardCreateInputBar(lv_obj_t* parent, lv_obj_t* input, lv_coord_t height, lv_event_cb_t send) {
    auto* bar = lv_obj_create(parent);
    Strip(bar);
    const lv_coord_t line_height = lv_obj_get_style_text_font(input, LV_PART_MAIN)->line_height;
    lv_obj_set_size(bar, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, UiSx(8), 0);
    lv_obj_set_parent(input, bar);
    lv_obj_set_width(input, 0);
    lv_obj_set_flex_grow(input, 1);
    lv_textarea_set_one_line(input, false);
    lv_obj_set_height(input, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(input, height, 0);
    lv_obj_set_style_max_height(input, height + 3 * line_height, 0);
    lv_obj_set_style_border_width(input, 1, 0);
    lv_obj_set_style_border_color(input, UiColorForeground(), 0);
    lv_obj_set_style_radius(input, UiSx(8), 0);
    lv_obj_set_style_pad_left(input, UiSx(8), 0);
    lv_obj_set_style_pad_ver(input, std::max<lv_coord_t>(0, (height - line_height - 2) / 2), 0);
    lv_obj_set_scroll_dir(input, LV_DIR_VER);
    lv_obj_clear_flag(input, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_set_scrollbar_mode(input, LV_SCROLLBAR_MODE_OFF);
    auto* button = lv_obj_create(bar);
    Strip(button);
    lv_obj_set_size(button, UiSx(40), height);
    lv_obj_set_style_radius(button, UiSx(8), 0);
    lv_obj_set_style_bg_color(button, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, send, LV_EVENT_CLICKED, nullptr);
    static const lv_point_precise_t arrow[] = {{0, UiSy(8)}, {UiSx(8), 0}, {UiSx(16), UiSy(8)},
                                              {UiSx(8), 0}, {UiSx(8), UiSy(20)}};
    auto* glyph = lv_line_create(button);
    lv_line_set_points(glyph, arrow, 5);
    lv_obj_set_style_line_color(glyph, lv_color_white(), 0);
    lv_obj_set_style_line_width(glyph, UiSx(2), 0);
    lv_obj_clear_flag(glyph, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(glyph);
    return bar;
}

struct ScreenKeyboardKeyboard {
    lv_obj_t* root = nullptr;                                                // 键盘容器。
    lv_obj_t* keys[kKbKeysCap] = {};                                         // 按键对象。
    ScreenKeyboardKbMode mode = ScreenKeyboardKbMode::kEn;                   // 当前字符布局。
    const char* language_label = nullptr;  // 可选语言键文案，由语言资源或静态字符串持有
    void (*switch_language)(void*) = nullptr;  // 使用原调用方上下文
    bool upper = false;                                                      // 大写状态。
    ScreenKeyboardCallback callback = nullptr;                               // 输入事件回调。
    void* context = nullptr;                                                 // 调用方上下文。
    void Fill(ScreenKeyboardKbKeyDesc out[kKbKeysCap]);
    void Pressed(lv_event_t* e);
    void Clicked(lv_event_t* e);
    static void AddIcon(lv_obj_t* btn, ScreenKeyboardKbAction action);
    void Layout();
    void Rebuild();
};

void ScreenKeyboardKeyboard::Fill(ScreenKeyboardKbKeyDesc out[kKbKeysCap]) {
    for (int i = 0; i < kKbKeysCap; ++i) {
        out[i] = {"", ScreenKeyboardKbAction::kEmpty};
    }
    auto put = [&](int index, const char* label, ScreenKeyboardKbAction action) { out[index] = {label, action}; };
    auto chars = [&](int row, const char* text) {
        static char labels[kKbKeysCap][2];
        for (int c = 0; text[c] != '\0' && c < kKbCols; ++c) {
            const int index = row * kKbCols + c;
            labels[index][0] = text[c];
            labels[index][1] = '\0';
            put(index, labels[index], ScreenKeyboardKbAction::kChar);
        }
    };
    if (mode == ScreenKeyboardKbMode::kEn) {
        chars(0, upper ? "QWERTYUIOP" : "qwertyuiop");
        chars(1, upper ? "ASDFGHJKL" : "asdfghjkl");
        chars(2, upper ? " ZXCVBNM" : " zxcvbnm");
        put(20, language_label ? language_label : "",
            language_label ? ScreenKeyboardKbAction::kLanguage : ScreenKeyboardKbAction::kShift);
        put(28, "", ScreenKeyboardKbAction::kBackspace);
        put(30, "?123", ScreenKeyboardKbAction::kModeSym);
        put(31, LangString_BT_HID_SPACE, ScreenKeyboardKbAction::kSpace);
        put(32, "", ScreenKeyboardKbAction::kReturn);
        put(33, "", ScreenKeyboardKbAction::kConfirm);
    } else {
        const bool more = mode == ScreenKeyboardKbMode::kMore;
        chars(0, more ? "[]{}<>^*+=" : "1234567890");
        chars(1, more ? "_\\|~\x60%" : "-/:;()$&@");
        chars(2, ".,?!'\"#");
        put(27, "", ScreenKeyboardKbAction::kBackspace);
        put(30, "abc", ScreenKeyboardKbAction::kModeEn);
        put(31, more ? "123" : "#+=", more ? ScreenKeyboardKbAction::kModeSym : ScreenKeyboardKbAction::kModeMore);
        put(32, LangString_BT_HID_SPACE, ScreenKeyboardKbAction::kSpace);
        put(33, "", ScreenKeyboardKbAction::kReturn);
        put(34, "", ScreenKeyboardKbAction::kConfirm);
    }
}

void ScreenKeyboardKeyboard::Pressed(lv_event_t* e) {
    const auto action = static_cast<ScreenKeyboardKbAction>(
        reinterpret_cast<uintptr_t>(lv_obj_get_user_data(lv_event_get_target_obj(e))));
    lv_obj_t* btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
    lv_obj_t* lbl = (btn != nullptr) ? lv_obj_get_child(btn, 0) : nullptr;
    const char* label = (lbl != nullptr) ? lv_label_get_text(lbl) : nullptr;

    switch (action) {
        case ScreenKeyboardKbAction::kBackspace:
            callback(ScreenKeyboardEvent::kBackspace, "", context);
            break;
        case ScreenKeyboardKbAction::kSpace:
            callback(ScreenKeyboardEvent::kInsert, " ", context);
            break;
        case ScreenKeyboardKbAction::kReturn:
            callback(ScreenKeyboardEvent::kInsert, "\n", context);
            break;
        case ScreenKeyboardKbAction::kChar:
            if (label != nullptr) {
                callback(ScreenKeyboardEvent::kInsert, label, context);
            }
            break;
        case ScreenKeyboardKbAction::kShift:
        case ScreenKeyboardKbAction::kModeEn:
        case ScreenKeyboardKbAction::kModeSym:
        case ScreenKeyboardKbAction::kModeMore:
        case ScreenKeyboardKbAction::kConfirm:
        case ScreenKeyboardKbAction::kEmpty:
        default:
            break;
    }
}

void ScreenKeyboardKeyboard::Clicked(lv_event_t* e) {
    const auto action = static_cast<ScreenKeyboardKbAction>(
        reinterpret_cast<uintptr_t>(lv_obj_get_user_data(lv_event_get_target_obj(e))));
    switch (action) {
        case ScreenKeyboardKbAction::kLanguage:
            if (switch_language) {
                switch_language(context);
            }
            break;
        case ScreenKeyboardKbAction::kShift:
            upper = !upper;
            Rebuild();
            break;
        case ScreenKeyboardKbAction::kModeEn:
            mode = ScreenKeyboardKbMode::kEn;
            Rebuild();
            break;
        case ScreenKeyboardKbAction::kModeSym:
            mode = ScreenKeyboardKbMode::kSym;
            Rebuild();
            break;
        case ScreenKeyboardKbAction::kModeMore:
            mode = ScreenKeyboardKbMode::kMore;
            Rebuild();
            break;
        case ScreenKeyboardKbAction::kConfirm:
            callback(ScreenKeyboardEvent::kConfirm, "", context);
            break;
        default:
            break;
    }
}

void ScreenKeyboardKeyboard::AddIcon(lv_obj_t* btn, ScreenKeyboardKbAction action) {
    static const lv_point_precise_t check[] = {{0, UiSx(11)}, {UiSx(8), UiSx(19)}, {UiSx(25), 0}};
    static const lv_point_precise_t ret[] = {{UiSx(8), UiSx(1)}, {UiSx(22), UiSx(1)}, {UiSx(22), UiSx(13)},
                                             {UiSx(3), UiSx(13)}, {UiSx(10), UiSx(20)}};
    static const lv_point_precise_t ret_head[] = {{UiSx(3), UiSx(13)}, {UiSx(10), UiSx(6)}};
    static const lv_point_precise_t shift[] = {{0, UiSx(12)},        {UiSx(12), 0},        {UiSx(24), UiSx(12)},
                                               {UiSx(17), UiSx(12)}, {UiSx(17), UiSx(24)}, {UiSx(7), UiSx(24)},
                                               {UiSx(7), UiSx(12)},  {0, UiSx(12)}};
    static const lv_point_precise_t erase[] = {{0, UiSx(10)},        {UiSx(9), 0},        {UiSx(29), 0},
                                               {UiSx(29), UiSx(20)}, {UiSx(9), UiSx(20)}, {0, UiSx(10)}};
    static const lv_point_precise_t cross_a[] = {{UiSx(14), UiSx(5)}, {UiSx(23), UiSx(15)}};
    static const lv_point_precise_t cross_b[] = {{UiSx(23), UiSx(5)}, {UiSx(14), UiSx(15)}};
    auto line = [&](lv_obj_t* parent, const lv_point_precise_t* points, int count) {
        lv_obj_t* obj = lv_line_create(parent);
        lv_line_set_points(obj, points, count);
        lv_obj_set_style_line_color(obj, UiColorForeground(), 0);
        lv_obj_set_style_line_width(obj, UiSx(2), 0);
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE);
        return obj;
    };
    lv_obj_t* icon = nullptr;
    if (action == ScreenKeyboardKbAction::kConfirm) {
        icon = line(btn, check, 3);
    } else if (action == ScreenKeyboardKbAction::kReturn) {
        icon = line(btn, ret, 5);
        lv_obj_t* head = line(icon, ret_head, 2);
        lv_obj_set_pos(head, 0, 0);
    } else if (action == ScreenKeyboardKbAction::kShift) {
        icon = line(btn, shift, 8);
    } else if (action == ScreenKeyboardKbAction::kBackspace) {
        icon = line(btn, erase, 6);
        lv_obj_t* a = line(icon, cross_a, 2);
        lv_obj_t* b = line(icon, cross_b, 2);
        lv_obj_set_pos(a, 0, 0);
        lv_obj_set_pos(b, 0, 0);
    }
    if (icon != nullptr) {
        lv_obj_center(icon);
    }
}

void ScreenKeyboardKeyboard::Layout() {
    if (root == nullptr) {
        return;
    }
    const int w = lv_obj_get_content_width(root);
    const int h = lv_obj_get_content_height(root);
    const int key_h = (h - kKbGap * (kKbRows - 1)) / kKbRows;
    if (w <= 0 || key_h <= 0) {
        return;
    }
    for (int r = 0; r < kKbRows; ++r) {
        int count = 0;
        int weights[kKbCols] = {};
        int total = 0;
        for (int c = 0; c < kKbCols; ++c) {
            if (keys[r * kKbCols + c] == nullptr) {
                break;
            }
            int weight = 100;
            if (r == 2 && mode == ScreenKeyboardKbMode::kEn && (c == 0 || c == 8)) {
                weight = 148;
            } else if (r == 2 && c == 7 && mode != ScreenKeyboardKbMode::kEn) {
                weight = 148;
            } else if (r == 3) {
                const int space = mode == ScreenKeyboardKbMode::kEn ? 1 : 2;
                weight = c < space ? 170 : c == space ? 480 : 200;
            }
            weights[count++] = weight;
            total += weight;
        }
        if (count == 0) {
            continue;
        }
        const bool inset = r == 1 || (r == 2 && mode != ScreenKeyboardKbMode::kEn);
        const int row_w = inset ? w * 905 / 1000 : w;
        const int usable = row_w - kKbGap * (count - 1);
        if (usable <= 0) {
            continue;
        }
        int sum = 0;
        for (int c = 0; c < count; ++c) {
            const int left = usable * sum / total;
            sum += weights[c];
            lv_obj_t* key = keys[r * kKbCols + c];
            lv_obj_set_size(key, usable * sum / total - left, key_h);
            lv_obj_set_pos(key, (w - row_w) / 2 + left + c * kKbGap, r * (key_h + kKbGap));
        }
    }
}

void ScreenKeyboardKeyboard::Rebuild() {
    if (root == nullptr) {
        return;
    }
    lv_obj_clean(root);
    for (int i = 0; i < kKbKeysCap; ++i) {
        keys[i] = nullptr;
    }

    ScreenKeyboardKbKeyDesc layout[kKbKeysCap];
    Fill(layout);

    const lv_font_t* font = UiFont(UiFontRole::Large);
    for (int i = 0; i < kKbKeysCap; ++i) {
        const ScreenKeyboardKbKeyDesc& d = layout[i];
        if (d.action == ScreenKeyboardKbAction::kEmpty) {
            continue;
        }
        lv_obj_t* btn = lv_obj_create(root);
        Strip(btn);
        keys[i] = btn;
        lv_obj_set_style_bg_color(btn, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_radius(btn, UiSx(7), 0);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(btn);
        lv_obj_set_user_data(btn, reinterpret_cast<void*>(static_cast<uintptr_t>(d.action)));
        // 输入键按下即上屏；切 英/符/大小写 仍 CLICKED，防止重建时销毁按中的键
        if (d.action == ScreenKeyboardKbAction::kChar || d.action == ScreenKeyboardKbAction::kSpace ||
            d.action == ScreenKeyboardKbAction::kBackspace || d.action == ScreenKeyboardKbAction::kReturn) {
            lv_obj_add_event_cb(
                btn, [](lv_event_t* e) { static_cast<ScreenKeyboardKeyboard*>(lv_event_get_user_data(e))->Pressed(e); },
                LV_EVENT_PRESSED, this);
        } else if (d.action == ScreenKeyboardKbAction::kLanguage || d.action == ScreenKeyboardKbAction::kShift ||
                   d.action == ScreenKeyboardKbAction::kModeEn ||
                   d.action == ScreenKeyboardKbAction::kModeSym || d.action == ScreenKeyboardKbAction::kModeMore ||
                   d.action == ScreenKeyboardKbAction::kConfirm) {
            lv_obj_add_event_cb(
                btn, [](lv_event_t* e) { static_cast<ScreenKeyboardKeyboard*>(lv_event_get_user_data(e))->Clicked(e); },
                LV_EVENT_CLICKED, this);
        }
        if (d.action == ScreenKeyboardKbAction::kBackspace) {
            // 与电话拨号页一致：短按删一字，长按清空
            lv_obj_add_event_cb(
                btn,
                [](lv_event_t* e) {
                    auto* kb = static_cast<ScreenKeyboardKeyboard*>(lv_event_get_user_data(e));
                    kb->callback(ScreenKeyboardEvent::kClear, "", kb->context);
                },
                LV_EVENT_LONG_PRESSED, this);
        }

        lv_obj_t* lbl = lv_label_create(btn);
        lv_label_set_text(lbl, d.label != nullptr ? d.label : "");
        if (font != nullptr) {
            lv_obj_set_style_text_font(lbl, font, 0);
        }
        lv_obj_center(lbl);
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
        AddIcon(btn, d.action);
        if (d.action == ScreenKeyboardKbAction::kShift && upper) {
            lv_obj_set_style_border_width(btn, UiSx(3), 0);
        }
    }
    Layout();
}

lv_coord_t ScreenKeyboardPreferredHeight() {
    auto* display = lv_display_get_default();
    return lv_display_get_vertical_resolution(display) * 13 / 40;
}

lv_coord_t ScreenKeyboardCardPreferredHeight() {
    return ScreenKeyboardPreferredHeight() + UiSy(8) + UiSy(12);
}

lv_obj_t* ScreenKeyboardCardCreate(lv_obj_t* parent) {
    if (!parent) {
        return nullptr;
    }
    auto* card = lv_obj_create(parent);
    if (!card) {
        ESP_LOGE("Keyboard", "operation=create_card stage=allocate result=no_memory");
        return nullptr;
    }
    auto* session = new (std::nothrow) ScreenKeyboardSession;
    if (!session) {
        ESP_LOGE("Keyboard", "operation=create_card stage=session result=no_memory");
        lv_obj_delete(card);
        return nullptr;
    }
    session->root = card;
    session->next = s_keyboard_sessions;
    s_keyboard_sessions = session;
    session->modal.Bind(card, [](void* context) {
        KeyboardHide(static_cast<ScreenKeyboardSession*>(context));
    }, session, UiModalPolicy::Dismissible, [](void* context) {
        auto* session = static_cast<ScreenKeyboardSession*>(context);
        KeyboardSetActive(session, false);
        lv_obj_add_flag(session->root, LV_OBJ_FLAG_HIDDEN);
    });
    lv_obj_add_event_cb(card, KeyboardCardEvent, LV_EVENT_ALL, session);
    for (auto* indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev)) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            lv_indev_add_event_cb(indev, KeyboardPointerEvent, LV_EVENT_PRESSED, session);
        }
    }
    Strip(card);
    lv_obj_add_flag(card, LV_OBJ_FLAG_FLOATING);
    lv_obj_add_flag(card, kTouchUiOwnsHorizontalDrag);
    lv_obj_set_width(card, lv_pct(100));
    lv_obj_set_height(card, ScreenKeyboardCardPreferredHeight());
    lv_obj_align(card, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_column(card, 0, 0);
    lv_obj_set_style_pad_row(card, 0, 0);
    lv_obj_set_style_pad_hor(card, UiSx(12), 0);
    lv_obj_set_style_pad_top(card, UiSy(8), 0);
    lv_obj_set_style_pad_bottom(card, UiSy(12), 0);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(card, [](lv_event_t* event) {
        if (lv_event_get_target(event) == lv_event_get_current_target(event)) {
            // 同屏关闭卡片时也作废积压输入，避免旧坐标命中底层页面。
            auto* root = lv_event_get_current_target_obj(event);
            lv_display_send_event(lv_obj_get_display(root), LV_EVENT_INDEV_RESET, nullptr);
        }
    }, LV_EVENT_DELETE, nullptr);
    return card;
}

lv_obj_t* ScreenKeyboardCreate(lv_obj_t* parent, lv_obj_t* input, ScreenKeyboardCallback callback,
                               void* context, bool embedded) {
    if (!callback || (!embedded && (!input || !lv_obj_check_type(input, &lv_textarea_class)))) {
        ESP_LOGE("Keyboard", "operation=create_panel stage=bind result=invalid_input");
        return nullptr;
    }
    auto* kb = new (std::nothrow) ScreenKeyboardKeyboard;
    if (kb == nullptr) {
        ESP_LOGE("Keyboard", "operation=create_panel stage=allocate result=no_memory");
        return nullptr;
    }
    auto* card = embedded ? parent : ScreenKeyboardCardCreate(parent);
    if (!card) {
        delete kb;
        return nullptr;
    }
    kb->root = lv_obj_create(card);
    kb->callback = callback;
    kb->context = context;
    Strip(kb->root);
    lv_obj_set_user_data(kb->root, kb);
    lv_obj_set_width(kb->root, lv_pct(100));
    lv_obj_set_height(kb->root, ScreenKeyboardPreferredHeight());
    lv_obj_set_style_bg_color(kb->root, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(kb->root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(kb->root, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(kb->root, 1, 0);
    lv_obj_set_style_border_color(kb->root, UiColorForeground(), 0);
    lv_obj_set_style_pad_top(kb->root, UiSy(8), 0);
    lv_obj_add_event_cb(
        kb->root,
        [](lv_event_t* e) {
            auto* kb = static_cast<ScreenKeyboardKeyboard*>(lv_event_get_user_data(e));
            if (lv_event_get_target_obj(e) != kb->root) {
                return;
            }
            if (lv_event_get_code(e) == LV_EVENT_DELETE) {
                delete kb;
            } else if (lv_event_get_code(e) == LV_EVENT_SIZE_CHANGED) {
                kb->Layout();
            }
        },
        LV_EVENT_ALL, kb);
    if (!embedded) {
        lv_obj_set_user_data(card, kb);
        ScreenKeyboardBindInput(card, input);
    }
    return embedded ? kb->root : card;
}

void ScreenKeyboardReset(lv_obj_t* root) {
    if (root == nullptr) {
        return;
    }
    auto* kb = static_cast<ScreenKeyboardKeyboard*>(lv_obj_get_user_data(root));
    kb->mode = ScreenKeyboardKbMode::kEn;
    kb->upper = false;
    kb->Rebuild();
}

void ScreenKeyboardSetLanguageKey(lv_obj_t* keyboard, const char* label, bool uppercase,
                                  void (*switch_language)(void*)) {
    auto* kb = static_cast<ScreenKeyboardKeyboard*>(lv_obj_get_user_data(keyboard));
    kb->language_label = label;
    kb->switch_language = switch_language;
    kb->mode = ScreenKeyboardKbMode::kEn;
    kb->upper = uppercase;
    kb->Rebuild();
}
