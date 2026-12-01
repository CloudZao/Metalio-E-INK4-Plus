#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <new>
#include <utility>
#include <esp_log.h>
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "assets/lang_screen.h"
#include "boards/common/storage/sd_access.h"
#include "infra/storage/key_bindings.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/settings/settings_keys.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_screen.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/drawing/screen_draw.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/binding_dispatch.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/screen_scrollbar.h"

struct SettingsKeyActionText {
    BindingAction action; // 固定功能标识
    const char* const* name; // 当前语言名称
    const char* const* description; // 当前语言用途
};

static const SettingsKeyActionText kActions[] = {
    {BindingAction::None, &LangString_SETTINGS_KEYS_NO_ACTION,
     &LangString_SETTINGS_KEYS_HELP_DO_NOTHING},
    {BindingAction::FullRefresh, &LangString_SETTINGS_KEYS_FULL_REFRESH,
     &LangString_SETTINGS_KEYS_HELP_REFRESH_THE_SCREEN_TO_CLEAR_GHOSTING},
    {BindingAction::Back, &LangString_SETTINGS_TEST_BACK,
     &LangString_SETTINGS_KEYS_HELP_GO_BACK_ONE_LEVEL_OR_CLOSE_THE_DIALOG},
    {BindingAction::Home, &LangString_SETTINGS_KEYS_GO_TO_HOME,
     &LangString_SETTINGS_KEYS_HELP_RETURN_TO_HOME},
    {BindingAction::VolumeUp, &LangString_SETTINGS_KEYS_VOLUME_UP,
     &LangString_SETTINGS_KEYS_HELP_INCREASE_MEDIA_VOLUME},
    {BindingAction::VolumeDown, &LangString_SETTINGS_KEYS_VOLUME_DOWN,
     &LangString_SETTINGS_KEYS_HELP_DECREASE_MEDIA_VOLUME},
    {BindingAction::VolumeMax, &LangString_SETTINGS_KEYS_MAXIMUM_VOLUME,
     &LangString_SETTINGS_KEYS_HELP_SET_MEDIA_VOLUME_TO_MAXIMUM},
    {BindingAction::VolumeMin, &LangString_SETTINGS_KEYS_MINIMUM_VOLUME,
     &LangString_SETTINGS_KEYS_HELP_SET_MEDIA_VOLUME_TO_MINIMUM},
    {BindingAction::LightUp, &LangString_SETTINGS_KEYS_BRIGHTER,
     &LangString_SETTINGS_KEYS_HELP_INCREASE_FRONTLIGHT_BRIGHTNESS},
    {BindingAction::LightDown, &LangString_SETTINGS_KEYS_DIMMER,
     &LangString_SETTINGS_KEYS_HELP_DECREASE_FRONTLIGHT_BRIGHTNESS},
    {BindingAction::Standby, &LangString_SETTINGS_KEYS_ENTER_STANDBY,
     &LangString_SETTINGS_KEYS_HELP_PUT_THE_DEVICE_INTO_STANDBY},
    {BindingAction::Wake, &LangString_SETTINGS_KEYS_EXIT_STANDBY,
     &LangString_SETTINGS_KEYS_HELP_WAKE_THE_DEVICE_FROM_STANDBY},
    {BindingAction::Mute, &LangString_SETTINGS_KEYS_TOGGLE_MUTE,
     &LangString_SETTINGS_KEYS_HELP_MUTE_OR_RESTORE_THE_PREVIOUS_VOLUME},
    {BindingAction::Light, &LangString_SETTINGS_KEYS_TOGGLE_FRONTLIGHT,
     &LangString_SETTINGS_KEYS_HELP_TURN_THE_FRONTLIGHT_OFF_OR_RESTORE_ITS_BRIGHTNESS},
    {BindingAction::Shutdown, &LangString_SETTINGS_TEST_POWER_OFF,
     &LangString_SETTINGS_KEYS_HELP_POWER_OFF_TURN_ON_WITH_THE_POWER_KEY},
    {BindingAction::Previous, &LangString_BOOK_PAGE_PREV,
     &LangString_SETTINGS_KEYS_HELP_GO_TO_THE_PREVIOUS_PAGE_HOLD_TO_REPEAT},
    {BindingAction::Next, &LangString_BOOK_PAGE_NEXT,
     &LangString_SETTINGS_KEYS_HELP_GO_TO_THE_NEXT_PAGE_HOLD_TO_REPEAT},
    {BindingAction::OpenAi, &LangString_SETTINGS_KEYS_OPEN_AI_APP,
     &LangString_SETTINGS_KEYS_HELP_OPEN_AI_FROM_HOME_OR_READING},
    {BindingAction::Record, &LangString_SETTINGS_KEYS_HOLD_TO_RECORD,
     &LangString_SETTINGS_KEYS_HELP_HOLD_TO_SPEAK_ON_AN_AI_PAGE_RELEASE_TO_FINISH},
    {BindingAction::ReaderSettings, &LangString_BOOK_READING_SETTINGS,
     &LangString_SETTINGS_KEYS_HELP_SHOW_OR_HIDE_SETTINGS_WHILE_READING_A_BOOK},
    {BindingAction::Interrupt, &LangString_SETTINGS_KEYS_STOP_SPEAKING,
     &LangString_SETTINGS_KEYS_HELP_STOP_ASSISTANT_SPEECH_AND_RETURN_TO_IDLE}
};
static constexpr BindingKey kKeyOrder[] = {BindingKey::VolumeUp, BindingKey::VolumeDown, BindingKey::Boot,
                                           BindingKey::Power,    BindingKey::Previous,   BindingKey::Next,
                                           BindingKey::Home};
static const char* const* const kKeyNames[] = {
    &LangString_SETTINGS_KEY_BOOT_KEY,
    &LangString_SETTINGS_KEY_POWER_KEY,
    &LangString_SETTINGS_KEY_VOLUME_UP_KEY,
    &LangString_SETTINGS_KEY_VOLUME_DOWN_KEY,
    &LangString_SETTINGS_KEY_BOTTOM_PREVIOUS_KEY,
    &LangString_SETTINGS_KEY_BOTTOM_NEXT_KEY,
    &LangString_SETTINGS_KEY_HOME_KEY
};
static BindingKey s_key = BindingKey::Boot;
static bool s_long = false;
static lv_obj_t *s_editor = nullptr;
static lv_obj_t *s_body = nullptr;
static lv_obj_t *s_help = nullptr;
static UiModal s_help_modal;
static bool s_saving = false;
static lv_obj_t *s_gesture_toggle = nullptr;
struct SettingsKeysSaveCompletion : ScreenUiCompletion {
    BindingSaveResult result = BindingSaveResult::IoError; // 后台结果，经完成队列交给 UI
    uint32_t epoch = 0; // 提交时所在页面，离页后不再显示提示
};
static SettingsKeysSaveCompletion s_save_completion;
struct SettingsKeysHelpPages {
    lv_obj_t *body = nullptr; // 固定高度的分页视口
    int stride = 1; // 一页的像素高度
    int count = 1; // 总页数
    int page = 0; // 当前页，从零开始
};
static SettingsKeysHelpPages s_help_pages;

static const char *KeyName(BindingKey key) {
    return *kKeyNames[static_cast<unsigned>(key)];
}

static lv_obj_t *Container(lv_obj_t *parent) {
    auto *object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_set_width(object, LV_PCT(100));
    lv_obj_set_height(object, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(object, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(object, UiSy(8), 0);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    return object;
}

static lv_obj_t *Text(lv_obj_t *parent, const char *text, bool centered = false) {
    auto *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_style_text_align(label, centered ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    return label;
}

static void Arrow(lv_obj_t *parent, bool left) {
    static const lv_point_precise_t right_points[] = {{0, 0}, {UiSx(5), UiSy(5)}, {0, UiSy(10)}};
    static const lv_point_precise_t left_points[] = {{UiSx(5), 0}, {0, UiSy(5)}, {UiSx(5), UiSy(10)}};
    auto *arrow = lv_line_create(parent);
    lv_line_set_points(arrow, left ? left_points : right_points, 3);
    lv_obj_set_style_line_color(arrow, UiColorForeground(), 0);
    lv_obj_set_style_line_width(arrow, UiSx(2), 0);
    lv_obj_align(arrow, left ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID, left ? UiSx(10) : -UiSx(14), 0);
    lv_obj_clear_flag(arrow, LV_OBJ_FLAG_CLICKABLE);
}

static void BuildEditor();

static void RebuildAsync(void *) {
    if (s_editor && s_body && lv_screen_active() == s_editor) {
        BuildEditor();
    }
}

void SettingsKeysRefresh() {
    if (!s_gesture_toggle) {
        return;
    }
    if (!s_saving) {
        lv_obj_set_state(s_gesture_toggle, LV_STATE_CHECKED, KeyBindingsGesturesEnabled());
    }
    lv_obj_set_state(s_gesture_toggle, LV_STATE_DISABLED, s_saving);
}

static void SaveResult(BindingSaveResult result) {
    if (result == BindingSaveResult::IoError) {
        ScreenShowToast(LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD);
    } else if (result == BindingSaveResult::Volatile) {
        ScreenShowToast(
            LangString_SETTINGS_KEYS_SD_UNAVAILABLE_CHANGES_APPLY_TO_THIS_SESSION_ONLY);
    } else if (result == BindingSaveResult::Invalid) {
        ScreenShowToast(LangString_SETTINGS_KEYS_ASSIGNMENTS_CHANGED_PLEASE_CHOOSE_AGAIN);
    }
    BindingDispatchCancelAll();
    SettingsKeysRefresh();
    if (s_editor && lv_screen_active() == s_editor) {
        ScreenLvAsync(RebuildAsync);
    }
}

static void SubmitSave(std::function<BindingSaveResult()> save) try {
    if (s_saving) {
        return;
    }
    s_save_completion.epoch = VkKey_InputEpoch();
    s_save_completion.apply = [](ScreenUiCompletion *completion) {
        auto *saved = static_cast<SettingsKeysSaveCompletion *>(completion);
        s_saving = false;
        if (saved->epoch == VkKey_InputEpoch()) {
            SaveResult(saved->result);
        } else {
            BindingDispatchCancelAll();
            SettingsKeysRefresh();
        }
    };
    const unsigned generation = SdAccessMountGeneration();
    s_saving = true;
    SettingsKeysRefresh();
    if (!TaskExecutor::Schedule([save = std::move(save), generation] {
            s_save_completion.result = BindingSaveResult::IoError;
            try {
                SdAccessTransaction transaction;
                if (!transaction && transaction.Error().code != StorageErrorCode::NotReady) {
                    LogStorageError("SettingsKeys", transaction.Error());
                } else if (generation != SdAccessMountGeneration()) {
                    ESP_LOGW("SettingsKeys", "operation=save result=media_changed");
                } else {
                    s_save_completion.result = save();
                }
            } catch (const std::bad_alloc &) {
                ESP_LOGE("SettingsKeys", "operation=save result=no_memory");
            }
            ScreenCompleteWork(&s_save_completion);
        }, TaskDomain::Storage)) {
        s_saving = false;
        SaveResult(BindingSaveResult::IoError);
    }
} catch (const std::bad_alloc &) {
    s_saving = false;
    ESP_LOGE("SettingsKeys", "operation=save result=no_memory");
    SaveResult(BindingSaveResult::IoError);
}

static void Choose(lv_event_t *event) {
    if (s_saving) {
        return;
    }
    const auto action = static_cast<BindingAction>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    const BindingMask candidate = KeyBindingsCandidate(KeyBindingsGet(s_key, s_long), action);
    if (candidate == KeyBindingsGet(s_key, s_long)) {
        return;
    }
    if (!KeyBindingsCanSet(s_key, s_long, candidate)) {
        if (KeyBindingsCanBind(s_key, s_long, candidate)) {
            const bool removes_wake = (KeyBindingsGet(s_key, s_long) & BindingBit(BindingAction::Wake)) &&
                                      !(candidate & BindingBit(BindingAction::Wake));
            ScreenShowToast(removes_wake
                                ? LangString_SETTINGS_KEYS_ASSIGN_EXIT_STANDBY_TO_ANOTHER_PHYSICAL_KEY_FIRST
                                : LangString_SETTINGS_KEYS_ASSIGN_POWER_OFF_TO_ANOTHER_KEY_FIRST);
        }
        return;
    }
    const auto key = s_key;
    const bool long_press = s_long;
    bool duplicate = false;
    if ((KeyBindingsGet(key, long_press) & BindingBit(action)) == 0) {
        for (auto other : kKeyOrder) {
            for (bool gesture : {false, true}) {
                if (other == key && gesture == long_press) {
                    continue;
                }
                duplicate |= (KeyBindingsGet(other, gesture) & BindingBit(action)) != 0;
            }
        }
    }
    if (!duplicate) {
        SubmitSave([key, long_press, candidate] { return KeyBindingsSet(key, long_press, candidate); });
        return;
    }
    ScreenDialogAction choices[] = {{LangString_COMMON_CANCEL, {}},
                                    {LangString_SETTINGS_KEYS_ASSIGN_ANYWAY, [key, long_press, candidate] {
                                         SubmitSave([key, long_press, candidate] {
                                             return KeyBindingsSet(key, long_press, candidate);
                                         });
                                     }}};
    ScreenShowChoiceDialog(
        s_editor, LangString_SETTINGS_KEYS_THIS_FUNCTION_IS_ALREADY_ASSIGNED_SHARE_IT,
        choices, 2);
}

static void Gesture(lv_event_t *event) {
    s_long = reinterpret_cast<intptr_t>(lv_event_get_user_data(event)) != 0;
    ScreenLvAsync(RebuildAsync);
}

static void StyleSection(lv_obj_t *section) {
    lv_obj_set_style_border_width(section, UiSx(1), 0);
    lv_obj_set_style_border_color(section, UiColorForeground(), 0);
    lv_obj_set_style_border_opa(section, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(section, UiSx(8), 0);
    lv_obj_set_style_pad_all(section, UiSx(8), 0);
    lv_obj_set_style_shadow_width(section, UiSx(2), 0);
    lv_obj_set_style_shadow_ofs_y(section, UiSy(1), 0);
    lv_obj_set_style_shadow_color(section, UiColorForeground(), 0);
    lv_obj_set_style_shadow_opa(section, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(section, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(section, LV_OPA_COVER, 0);
}

static void BuildEditor() {
    lv_obj_clean(s_body);
    auto *gestures = ScreenCreateOptionGrid(s_body, 2);
    StyleSection(gestures);
    for (bool long_press : {false, true}) {
        const char *title = long_press ? LangString_SETTINGS_KEYS_LONG_PRESS : LangString_SETTINGS_KEYS_SHORT_PRESS;
        auto *button = ScreenCreateSelectableOption(gestures, title, Gesture, long_press);
        lv_obj_set_style_pad_all(button, UiSx(4), 0);
        lv_obj_set_style_min_height(button, 0, 0);
        lv_obj_set_height(button, std::max<int>(UiSy(44), ScreenTextHeight(UiFont(UiFontRole::Caption)) + UiSy(12)));
        ScreenStyleSelectable(button, lv_obj_get_child(button, 0), s_long == long_press);
        lv_obj_set_style_border_width(button, UiSx(1), 0);
    }
    for (bool local : {false, true}) {
        auto *group = Container(s_body);
        StyleSection(group);
        Text(group,
             local ? LangString_SETTINGS_KEYS_PAGE_FUNCTIONS : LangString_SETTINGS_KEYS_GLOBAL_FUNCTIONS,
             true);
        auto *grid = ScreenCreateOptionGrid(group, 2);
        lv_obj_set_style_pad_row(grid, UiSy(5), 0);
        for (const auto &action : kActions) {
            const bool action_local = (BindingBit(action.action) & kBindingLocalActions) != 0;
            if (action_local != local || !KeyBindingsActionSupported(action.action)) {
                continue;
            }
            auto *button =
                ScreenCreateSelectableOption(grid, *action.name, Choose, static_cast<intptr_t>(action.action));
            lv_obj_set_style_pad_hor(button, UiSx(4), 0);
            lv_obj_set_style_pad_ver(button, UiSy(2), 0);
            lv_obj_set_style_min_height(button, 0, 0);
            lv_obj_set_height(button, std::max<int>(UiSy(35), ScreenTextHeight(UiFont(UiFontRole::Caption)) +
                                                                  2 * (UiSy(2) + kScreenBorderW)));
            auto *label = lv_obj_get_child(button, 0);
            lv_obj_set_style_text_font(label, UiFont(UiFontRole::Caption), 0);
            const bool selected = action.action == BindingAction::None
                                      ? KeyBindingsGet(s_key, s_long) == 0
                                      : (KeyBindingsGet(s_key, s_long) & BindingBit(action.action)) != 0;
            ScreenStyleSelectable(button, label, selected);
            lv_obj_set_style_border_width(button, UiSx(1), 0);
            if (!KeyBindingsCanBind(s_key, s_long, KeyBindingsCandidate(KeyBindingsGet(s_key, s_long), action.action))) {
                lv_obj_add_state(button, LV_STATE_DISABLED);
                lv_obj_set_style_border_width(button, 0, 0);
                lv_obj_set_style_text_opa(label, LV_OPA_50, 0);
                lv_obj_add_event_cb(button, ScreenDrawDisabledBorder, LV_EVENT_DRAW_MAIN_END, nullptr);
            }
        }
    }
}

static void CloseHelp(void *) {
    if (s_help) {
        lv_obj_delete(lv_obj_get_parent(s_help));
    }
}

static void ChangeHelpPage(int direction) {
    ScreenScrollbarShow(s_help_pages.body);
    s_help_pages.page = std::clamp(s_help_pages.page + direction, 0, s_help_pages.count - 1);
    lv_obj_scroll_to_y(s_help_pages.body, s_help_pages.page * s_help_pages.stride, LV_ANIM_OFF);
    lv_obj_invalidate(s_help_pages.body);
}

static void HelpPageGesture(lv_event_t *event) {
    ScreenHandlePagedGesture(event, [](void*, int direction) {
        ChangeHelpPage(direction);
        return true;
    }, nullptr);
}

static void DrawHelpScrollbar(lv_event_t *event) {
    ScreenScrollbarDrawRange(event, s_help_pages.page, s_help_pages.count - 1, 1, {UiSx(5), 1, UiSy(12)});
}

static void FillHelpPage(lv_obj_t *content, uint32_t first, uint32_t end, int used) {
    if (end - first <= 1) {
        return;
    }
    const int space = s_help_pages.stride - used;
    for (uint32_t index = first + 1; index < end; ++index) {
        auto *item = lv_obj_get_child(content, index);
        lv_obj_set_y(item, lv_obj_get_style_y(item, LV_PART_MAIN) + space * (index - first) / (end - first - 1));
    }
}

static void PaginateHelp(lv_obj_t *content) {
    lv_obj_update_layout(s_help);
    s_help_pages.stride = std::max<int>(1, lv_obj_get_content_height(s_help_pages.body));
    lv_obj_set_layout(content, LV_LAYOUT_NONE);
    int y = 0;
    int page_top = 0;
    uint32_t first = 0;
    for (uint32_t index = 0; index < lv_obj_get_child_count(content); ++index) {
        auto *item = lv_obj_get_child(content, index);
        const int height = lv_obj_get_height(item);
        int required = height;
        if ((index == 0 || lv_obj_get_style_text_font(item, LV_PART_MAIN) == UiFont(UiFontRole::Emphasis)) &&
            index + 1 < lv_obj_get_child_count(content)) {
            required += UiSy(8) + lv_obj_get_height(lv_obj_get_child(content, index + 1));
        }
        if (index > first && y - page_top + required > s_help_pages.stride) {
            FillHelpPage(content, first, index, y - page_top - UiSy(8));
            page_top += s_help_pages.stride;
            first = index;
            y = page_top;
        }
        lv_obj_set_pos(item, 0, y);
        y += height + UiSy(8);
    }
    s_help_pages.count = std::max<int>(1, (y - UiSy(8) + s_help_pages.stride - 1) / s_help_pages.stride);
    lv_obj_set_height(content, s_help_pages.count * s_help_pages.stride);
    lv_obj_update_layout(s_help);
    ChangeHelpPage(0);
}

static void Help(lv_event_t *event) {
    if (s_help) {
        return;
    }
    auto *owner = lv_obj_get_screen(lv_event_get_target_obj(event));
    auto *mask = lv_obj_create(owner);
    lv_obj_remove_style_all(mask);
    lv_obj_set_size(mask, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(mask, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(mask, LV_OPA_COVER, 0);
    lv_obj_clear_flag(mask, LV_OBJ_FLAG_SCROLLABLE);
    s_help = lv_obj_create(mask);
    lv_obj_remove_style_all(s_help);
    lv_obj_set_size(s_help, LV_PCT(94), LV_PCT(92));
    lv_obj_center(s_help);
    lv_obj_set_flex_flow(s_help, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_border_width(s_help, UiSx(1), 0);
    lv_obj_set_style_border_color(s_help, UiColorForeground(), 0);
    lv_obj_set_style_border_opa(s_help, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_help, UiSx(8), 0);
    lv_obj_set_style_pad_all(s_help, UiSx(16), 0);
    lv_obj_set_style_pad_row(s_help, UiSy(12), 0);
    lv_obj_set_style_bg_color(s_help, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(s_help, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_help, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_help, [](lv_event_t *) {
        s_help = nullptr;
        s_help_pages = {};
    }, LV_EVENT_DELETE, nullptr);
    s_help_modal.Bind(mask, CloseHelp, nullptr);
    auto *head = Container(s_help);
    lv_obj_set_height(head, UiSy(44));
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    auto *heading = Text(head, LangString_SETTINGS_KEYS_FUNCTION_HELP);
    lv_obj_set_width(heading, 0);
    lv_obj_set_flex_grow(heading, 1);
    lv_obj_set_style_text_font(heading, UiFont(UiFontRole::Emphasis), 0);
    auto *close = ScreenCreateSelectableOption(
        head, "×", [](lv_event_t *) { CloseHelp(nullptr); }, 0);
    lv_obj_set_style_min_height(close, 0, 0);
    lv_obj_set_size(close, kSettingsRoundButtonSize, kSettingsRoundButtonSize);
    lv_obj_set_style_pad_all(close, 0, 0);
    lv_obj_set_style_radius(close, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_ext_click_area(close, UiSx(6));
    auto *body = Container(s_help);
    lv_obj_set_height(body, 0);
    lv_obj_set_flex_grow(body, 1);
    ScreenConfigurePagedViewport(body, true);
    lv_obj_set_style_pad_right(body, UiSx(12), 0);
    lv_obj_add_event_cb(body, HelpPageGesture, LV_EVENT_GESTURE, nullptr);
    lv_obj_add_event_cb(body, DrawHelpScrollbar, LV_EVENT_DRAW_POST_END, nullptr);
    ScreenScrollbarAttach(body);
    s_help_pages.body = body;
    auto *content = Container(body);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_CLICKABLE);
    Text(content, LangString_SETTINGS_KEYS_NOTE);
    auto *note = Text(content, LangString_SETTINGS_KEYS_EXIT_STANDBY_REQUIRES_A_PHYSICAL_KEY_S_SHORT_PRESS_BOTTOM_KEYS_AN);
    lv_obj_set_style_text_font(note, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_line_space(note, UiSy(4), 0);
    for (bool local : {false, true}) {
        auto *section_title = Text(content,
             local ? LangString_SETTINGS_KEYS_PAGE_FUNCTIONS : LangString_SETTINGS_KEYS_GLOBAL_FUNCTIONS);
        lv_obj_set_style_text_font(section_title, UiFont(UiFontRole::Emphasis), 0);
        lv_obj_set_style_pad_top(section_title, UiSy(12), 0);
        unsigned index = 0;
        for (const auto &action : kActions) {
            const bool action_local = (BindingBit(action.action) & kBindingLocalActions) != 0;
            if (action_local != local || !KeyBindingsActionSupported(action.action)) {
                continue;
            }
            char title[64];
            std::snprintf(title, sizeof(title), "%u. %s", ++index, *action.name);
            auto *item = Container(content);
            lv_obj_set_style_pad_ver(item, UiSy(10), 0);
            lv_obj_set_style_border_width(item, UiSx(1), 0);
            lv_obj_set_style_border_side(item, LV_BORDER_SIDE_BOTTOM, 0);
            lv_obj_set_style_border_color(item, UiColorForeground(), 0);
            lv_obj_set_style_border_opa(item, LV_OPA_COVER, 0);
            auto *name = Text(item, title);
            lv_obj_set_style_text_font(name, UiFont(UiFontRole::CaptionEmphasis), 0);
            auto *description = Text(item, *action.description);
            lv_obj_set_style_text_font(description, UiFont(UiFontRole::Caption), 0);
        }
    }
    PaginateHelp(content);
}

static void Reset(lv_event_t *event) {
    if (s_saving) {
        return;
    }
    ScreenDialogAction choices[] = {
        {LangString_COMMON_CANCEL, {}},
        {LangString_SETTINGS_SCREEN_MARGIN_RESET, [] { SubmitSave([] { return KeyBindingsReset(); }); }}};
    ScreenShowChoiceDialog(lv_obj_get_screen(lv_event_get_target_obj(event)),
                           LangString_SETTINGS_KEYS_RESTORE_DEFAULT_SETTINGS, choices, 2);
}

void SettingsKeysBuild(lv_obj_t *page) {
    auto *gestures = SettingsCreateSection(page, LangString_SETTINGS_KEYS_GESTURE_SWITCH);
    auto *gesture_group = SettingsCreateListGroup(gestures);
    s_gesture_toggle = SettingsCreateToggle(
        gesture_group, LangString_SETTINGS_KEYS_GESTURE_RECOGNITION, [](lv_event_t *event) {
            if (s_saving) {
                return;
            }
            const bool enabled = lv_obj_has_state(lv_event_get_current_target_obj(event), LV_STATE_CHECKED);
            if (enabled != KeyBindingsGesturesEnabled()) {
                SubmitSave([enabled] { return KeyBindingsSetGesturesEnabled(enabled); });
            }
        });
    lv_obj_add_event_cb(s_gesture_toggle, [](lv_event_t *event) {
        if (s_gesture_toggle == lv_event_get_target_obj(event)) {
            s_gesture_toggle = nullptr;
        }
    }, LV_EVENT_DELETE, nullptr);
    SettingsKeysRefresh();

    auto *help = SettingsCreateSection(page, LangString_SETTINGS_KEYS_CUSTOMIZATION_GUIDE);
    auto *guide = SettingsCreateListGroup(help);
    SettingsCreateListRow(guide, LangString_SETTINGS_KEYS_FUNCTION_HELP, "", Help);
    SettingsCreateSectionHint(help, LangString_SETTINGS_KEYS_NOTES_ON_CUSTOMIZING_KEY_FUNCTIONS);

    auto *custom = SettingsCreateSection(page, LangString_SETTINGS_KEYS_CUSTOM_FUNCTIONS);
    auto *list = SettingsCreateListGroup(custom);
    for (auto key : kKeyOrder) {
        SettingsCreateListRow(list, KeyName(key), "", [](lv_event_t *event) {
            s_key = static_cast<BindingKey>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
            s_long = false;
            ScreenNavigateTo(SettingsKeysCreate, SettingsScreen::CreateKeys);
        }, static_cast<intptr_t>(key));
    }

    auto *defaults = SettingsCreateSection(page, LangString_SETTINGS_KEYS_RESTORE_DEFAULTS);
    auto *reset = SettingsCreateListGroup(defaults);
    SettingsCreateListRow(reset, LangString_SETTINGS_KEYS_RESET_KEY_FUNCTIONS, "", Reset);
}

lv_obj_t *SettingsKeysCreate() {
    BindingDispatchCancelAll();
    s_editor = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(s_editor, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(s_editor, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_editor, LV_OBJ_FLAG_SCROLLABLE);
    const auto bar = ScreenCreateStatusBar(s_editor);
    auto *back = lv_obj_create(s_editor);
    lv_obj_remove_style_all(back);
    lv_obj_set_pos(back, UiSx(16), bar.height + UiSy(8));
    lv_obj_set_size(back, LV_HOR_RES - UiSx(32), UiSy(48));
    lv_obj_clear_flag(back, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(back);
    lv_obj_add_event_cb(back, [](lv_event_t *) { ScreenNavigateBack(); }, LV_EVENT_CLICKED, nullptr);
    auto *title = lv_label_create(back);
    lv_label_set_text(title, KeyName(s_key));
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::Emphasis), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, UiSx(40), 0);
    Arrow(back, true);
    s_body = Container(s_editor);
    const int top = bar.height + UiSy(68);
    lv_obj_set_pos(s_body, UiSx(16), top);
    lv_obj_set_size(s_body, LV_HOR_RES - UiSx(32), LV_VER_RES - top - UiSy(12));
    lv_obj_add_event_cb(
        s_editor,
        [](lv_event_t *event) {
            if (lv_event_get_target_obj(event) == s_editor) {
                s_editor = nullptr;
                s_body = nullptr;
            }
        },
        LV_EVENT_DELETE, nullptr);
    VkKey_AttachScreen(s_editor, "key_settings", VkKeyScreenDesc{SettingsKeysCreate});
    ScreenSetIsHome(false);
    BuildEditor();
    lv_obj_add_event_cb(s_editor, [](lv_event_t *) { BuildEditor(); }, LV_EVENT_REFRESH, nullptr);
    return s_editor;
}
