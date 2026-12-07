#include <new>
#include <string>
#include <esp_log.h>
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "business/telephony/phone_call.h"
#include "business/telephony/phone_contacts.h"
#include "ui/apps/telephony/phone_views.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/widgets/screen_common.h"

static constexpr lv_coord_t kPad = UiSx(14);
static constexpr lv_coord_t kFieldH = UiSy(40);
static constexpr lv_coord_t kSaveH = UiSy(46);
static constexpr lv_coord_t kRadius = UiSx(10);
static constexpr lv_coord_t kBorder = 2;
static constexpr lv_coord_t kActiveBorder = 4;

struct PhoneContactFormUi {
    lv_obj_t* name_box = nullptr;        // 姓名输入边框
    lv_obj_t* name_input = nullptr;      // 姓名输入框
    lv_obj_t* number_box = nullptr;      // 号码输入边框
    lv_obj_t* number_input = nullptr;    // 号码输入框
    lv_obj_t* keyboard_panel = nullptr;  // 屏幕上的键盘浮层，切页时主动关闭
    lv_obj_t* active_input = nullptr;    // 当前编辑的输入框
    bool editing = false;                // 是否编辑已有联系人
    std::string original_number;         // 修改模式下用于定位原联系人
};

static PhoneContactFormUi s_ui;

// 激活字段加粗边框、隐藏占位提示并显示光标，便于分辨当前输入的是姓名还是号码
static void SetFieldActive(lv_obj_t* input, bool active) {
    lv_obj_set_style_border_width(lv_obj_get_parent(input), active ? kActiveBorder : kBorder, 0);
    lv_obj_set_style_opa(input, active ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_CURSOR);
    if (active) {
        lv_textarea_set_placeholder_text(input, "");
        lv_obj_add_state(input, LV_STATE_FOCUSED);
    } else {
        lv_textarea_set_placeholder_text(
            input, input == s_ui.name_input ? LangString_PHONE_NAME_HINT : LangString_PHONE_NUMBER_HINT);
        lv_obj_remove_state(input, LV_STATE_FOCUSED);
    }
}

static void OpenKeyboard(lv_obj_t* input, lv_obj_t* box) {
    if (s_ui.keyboard_panel != nullptr) {
        if (s_ui.active_input == input) {
            return;
        }
        AddContactViewCloseOverlay();
    }
    s_ui.keyboard_panel =
        PhoneCreateKeyboardOverlay(input, box, [](lv_event_t*) { AddContactViewCloseOverlay(); }, AddContactViewCloseOverlay);
    if (s_ui.keyboard_panel == nullptr) {
        return;
    }
    s_ui.active_input = input;
    SetFieldActive(input, true);
}

static std::string Trim(const char* text) {
    std::string s = text != nullptr ? text : "";
    const size_t begin = s.find_first_not_of(' ');
    if (begin == std::string::npos) {
        return {};
    }
    return s.substr(begin, s.find_last_not_of(' ') - begin + 1);
}

static void OnSaveClicked(lv_event_t*) try {
    const std::string name = Trim(lv_textarea_get_text(s_ui.name_input));
    const std::string number = Trim(lv_textarea_get_text(s_ui.number_input));
    AddContactViewCloseOverlay();
    const char* message = nullptr;
    const PhoneContactAddResult result =
        PhoneContactsSave(name, number, s_ui.editing ? &s_ui.original_number : nullptr);
    switch (result) {
        case PhoneContactAddResult::Ok:
            ScreenShowToast(LangString_NETWORK_TAB_SAVED);
            PhoneShellShowContacts();
            return;
        case PhoneContactAddResult::InvalidName:
            message = LangString_PHONE_NAME_HINT;
            break;
        case PhoneContactAddResult::InvalidNumber:
            message = LangString_PHONE_NUMBER_INVALID;
            break;
        case PhoneContactAddResult::Exists:
            message = LangString_PHONE_CONTACT_EXISTS;
            break;
        case PhoneContactAddResult::Full:
            message = LangString_PHONE_CONTACT_FULL;
            break;
        case PhoneContactAddResult::Failed:
        case PhoneContactAddResult::NotLoaded:
            message = LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD;
            break;
        case PhoneContactAddResult::NotFound:
            message = LangString_PHONE_CONTACT_NOT_FOUND;
            break;
    }
    ScreenShowToast(message);
} catch (const std::bad_alloc&) {
    ESP_LOGE("PhoneContactUi", "operation=update_ui result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

static void OnFieldClicked(lv_event_t* e) {
    lv_obj_t* box = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
    OpenKeyboard(box == s_ui.name_box ? s_ui.name_input : s_ui.number_input, box);
}

static lv_coord_t CreateField(lv_obj_t* root, lv_coord_t y, const char* label_text, const char* hint,
                              lv_obj_t** box_out, lv_obj_t** input_out, lv_coord_t width) {
    lv_obj_t* label = lv_label_create(root);
    lv_label_set_text(label, label_text);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::Emphasis), 0);
    lv_obj_set_pos(label, kPad, y);
    y += UiFont(UiFontRole::Emphasis)->line_height + UiSy(8);

    lv_obj_t* box = lv_obj_create(root);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, width - 2 * kPad, kFieldH);
    lv_obj_set_pos(box, kPad, y);
    lv_obj_set_style_border_color(box, UiColorForeground(), 0);
    lv_obj_set_style_border_width(box, kBorder, 0);
    lv_obj_set_style_radius(box, kRadius, 0);
    lv_obj_set_style_pad_hor(box, UiSx(10), 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(box);
    lv_obj_add_event_cb(box, OnFieldClicked, LV_EVENT_CLICKED, box);

    lv_obj_t* input = PhoneCreateSingleLineInput(box, hint, lv_pct(100), kFieldH - UiSy(8), 3);
    lv_obj_align(input, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_event_cb(input, OnFieldClicked, LV_EVENT_CLICKED, box);
    *box_out = box;
    *input_out = input;
    return y + kFieldH;
}

void AddContactViewCreate(const PhoneViewArea& area, lv_coord_t footer_height, const PhoneContact* editing) {
    s_ui = {};
    s_ui.editing = editing != nullptr;
    PhoneContactsRequestLoad();

    lv_coord_t y = UiSy(14);
    y = CreateField(area.root, y, LangString_PHONE_NAME, LangString_PHONE_NAME_HINT, &s_ui.name_box, &s_ui.name_input,
                    area.width);
    y += UiSy(18);
    CreateField(area.root, y, LangString_PHONE_NUMBER, LangString_PHONE_NUMBER_HINT, &s_ui.number_box,
                &s_ui.number_input, area.width);
    // 先预填再设置输入长度上限，避免截断已有联系人信息。
    if (editing != nullptr) {
        s_ui.original_number = editing->number;
        lv_textarea_set_text(s_ui.name_input, editing->name.c_str());
        lv_textarea_set_text(s_ui.number_input, editing->number.c_str());
    }
    lv_textarea_set_max_length(s_ui.name_input, 16);
    // 保存时统一校验号码，避免字符过滤被公共输入法误报为内存不足。
    lv_textarea_set_max_length(s_ui.number_input, kPhoneNumberMaxChars);

    const lv_coord_t footer_top = area.height - footer_height;
    PhoneCreateFooterRule(area.root, area.width, footer_top);

    lv_obj_t* save = lv_obj_create(area.root);
    lv_obj_remove_style_all(save);
    lv_obj_set_size(save, area.width - 2 * kPad, kSaveH);
    lv_obj_set_pos(save, kPad, footer_top + (footer_height - kSaveH) / 2);
    lv_obj_set_style_bg_color(save, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(save, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(save, kRadius * 2, 0);
    lv_obj_clear_flag(save, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(save, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(save);
    lv_obj_add_event_cb(save, OnSaveClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* text = lv_label_create(save);
    lv_label_set_text(text, LangString_SETTINGS_PAGER_SAVE);
    lv_obj_set_style_text_font(text, UiFont(UiFontRole::LargeEmphasis), 0);
    lv_obj_set_style_text_color(text, UiColorBackground(), 0);
    lv_obj_center(text);
    lv_obj_clear_flag(text, LV_OBJ_FLAG_CLICKABLE);
}

void AddContactViewCloseOverlay() {
    if (s_ui.keyboard_panel == nullptr) {
        return;
    }
    if (s_ui.active_input != nullptr) {
        SetFieldActive(s_ui.active_input, false);
    }
    lv_obj_delete(s_ui.keyboard_panel);
    s_ui.keyboard_panel = nullptr;
    s_ui.active_input = nullptr;
}

void AddContactViewDestroy() {
    s_ui = {};
}
