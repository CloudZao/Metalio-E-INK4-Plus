#include <algorithm>
#include <new>
#include <string>
#include <vector>
#include <esp_log.h>
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "business/sms/sms_store.h"
#include "business/telephony/phone_call.h"
#include "business/telephony/phone_contacts.h"
#include "ui/apps/telephony/phone_views.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/widgets/paged_chat_view.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/screen_keyboard.h"
#include "ui/common/widgets/ime/zh_CN/screen_pinyin_input.h"

static constexpr const char* kTag = "SmsEditor";
static constexpr lv_coord_t kGap = UiSy(8);

struct SmsEditorUi {
    lv_obj_t* root = nullptr;
    lv_obj_t* input = nullptr;
    lv_obj_t* composer = nullptr;
    lv_obj_t* recipient_input = nullptr;
    lv_obj_t* active_input = nullptr;
    lv_obj_t* keyboard_panel = nullptr;
    lv_obj_t* contact_mask = nullptr;
    std::string number;
    std::string send_number; // 已接纳请求的目标，完成前不改变
    bool sending = false;
    uint32_t send_sequence = 0; // 对应本次请求的完成版本，忽略其他任务结果
    PagedChatView chat;
};

static SmsEditorUi s_ui;
static UiModal s_picker_modal;
static uint32_t s_seen_version = 0;

static void CloseKeyboard() {
    if (s_ui.keyboard_panel) {
        lv_obj_delete(s_ui.keyboard_panel);
    }
    s_ui.keyboard_panel = nullptr;
    s_ui.active_input = nullptr;
}

static void OpenKeyboard(lv_event_t* event) {
    auto* input = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
    if (s_ui.sending || s_ui.active_input == input) {
        return;
    }
    CloseKeyboard();
    auto* keyboard = ScreenPinyinInputCreate(lv_obj_get_screen(input), input, CloseKeyboard);
    if (keyboard) {
        s_ui.active_input = input;
        s_ui.keyboard_panel = keyboard;
        ScreenKeyboardBindInput(keyboard, input, CloseKeyboard, s_ui.composer, s_ui.root);
    }
}

static void CloseContactPicker() {
    if (s_ui.contact_mask) {
        CellularListViewCloseOverlay();
        s_picker_modal.Unbind();
        CellularListViewDestroy();
        lv_obj_delete(s_ui.contact_mask);
        s_ui.contact_mask = nullptr;
    }
}

static void PickContact(const PhoneContact& contact) try {
    const std::string number = contact.number;
    CloseContactPicker();
    lv_textarea_set_text(s_ui.recipient_input, number.c_str());
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=pick_contact result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

static void ShowContactPicker() try {
    CloseKeyboard();
    if (s_ui.sending || s_ui.contact_mask || !s_ui.root) {
        return;
    }
    PhoneContactsRequestLoad();
    lv_obj_t* screen = lv_obj_get_screen(s_ui.root);
    s_ui.contact_mask = lv_obj_create(screen);
    lv_obj_remove_style_all(s_ui.contact_mask);
    // 保留电话页面的状态栏绑定，关闭选择器后时钟和电量继续更新。
    const lv_coord_t status_h = ScreenStatusBarHeight();
    lv_obj_set_size(s_ui.contact_mask, LV_HOR_RES, LV_VER_RES - status_h);
    lv_obj_set_y(s_ui.contact_mask, status_h);
    lv_obj_set_style_bg_color(s_ui.contact_mask, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(s_ui.contact_mask, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_ui.contact_mask, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ui.contact_mask, LV_OBJ_FLAG_CLICKABLE);

    auto* header = ScreenCreatePageHeader(s_ui.contact_mask, 0);
    auto* close = ScreenCreateBackButton(header, [](lv_event_t*) { CloseContactPicker(); });
    lv_obj_align(close, LV_ALIGN_LEFT_MID, ScreenPageInset(kPhoneListPad), 0);
    auto* title = lv_label_create(header);
    lv_label_set_text(title, LangString_PHONE_TAB_CONTACTS);
    lv_obj_set_style_text_font(title, ScreenListTitleFont(), 0);
    lv_obj_align_to(title, close, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    const lv_coord_t content_h = LV_VER_RES - status_h - kScreenListContentTop;
    lv_obj_t* content = lv_obj_create(s_ui.contact_mask);
    lv_obj_remove_style_all(content);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(content, LV_HOR_RES, content_h);
    lv_obj_set_y(content, kScreenListContentTop);
    CellularListViewCreate({content, LV_HOR_RES, content_h},
                           CellularListMode::ChooseContact, PickContact);
    s_picker_modal.Bind(s_ui.contact_mask, [](void*) {
        if (!CellularListViewHandleBack()) {
            CloseContactPicker();
        }
    }, nullptr, UiModalPolicy::Dismissible, [](void*) { CloseContactPicker(); },
    [](void*, int delta) { return CellularListViewPage(delta); });
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=contact_picker result=no_memory");
    CloseContactPicker();
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

static void SetSending(bool sending) {
    s_ui.sending = sending;
    for (auto* object : {s_ui.input, s_ui.recipient_input, lv_obj_get_child(s_ui.composer, 1)}) {
        if (object) {
            lv_obj_set_state(object, LV_STATE_DISABLED, sending);
        }
    }
}

static void OnSendClicked(lv_event_t*) try {
    if (s_ui.sending) {
        return;
    }
    std::string number = s_ui.number;
    if (number.empty()) {
        number = lv_textarea_get_text(s_ui.recipient_input);
        if (!PhoneNumberValid(number.c_str())) {
            const auto contacts = PhoneContactsGet();
            if (contacts) {
                for (const auto& contact : *contacts) {
                    if (contact.name == number) {
                        number = contact.number;
                        break;
                    }
                }
            }
        }
    }
    if (!SmsUiSubmitSend(number, lv_textarea_get_text(s_ui.input), s_ui.send_sequence)) {
        return;
    }
    s_ui.send_number = std::move(number);
    CloseKeyboard();
    SetSending(true);
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=send result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

static void PaintMessages(bool follow) {
    if (s_ui.number.empty()) {
        return;
    }
    SmsStoreMarkThreadRead(s_ui.number);
    const uint32_t version = SmsStoreVersion();
    const auto messages = SmsStoreGetThreadMessages(s_ui.number);
    if (!messages) {
        return;
    }
    std::vector<PagedChatMessage> view;
    view.reserve(messages->size());
    for (const auto& message : *messages) {
        view.push_back({message.direction == SmsDirection::Outgoing, message.text, message.time_epoch});
    }
    if (!s_ui.chat.ReplaceMessages(view, follow)) {
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    }
    s_seen_version = version;
}

void SmsThreadViewCreate(const PhoneViewArea& area, const std::string& number) {
    s_ui = {};
    const auto inset = ScreenPageInset(kPhoneListPad);
    s_ui.number = number;
    const lv_coord_t editor_top = number.empty() ? kPhoneListBarH + kPhoneListBarGap : 0;
    const lv_coord_t height = area.height - editor_top;
    if (number.empty()) {
        auto* title = lv_label_create(area.root);
        lv_label_set_text(title, LangString_SMS_RECIPIENT);
        lv_obj_set_style_text_font(title, UiFont(), 0);
        lv_obj_set_pos(title, inset, (kPhoneListBarH - UiFont()->line_height) / 2);
        const lv_coord_t input_x = inset + ScreenMeasureTextWidth(UiFont(), LangString_SMS_RECIPIENT) + UiSx(8);
        const lv_coord_t recipient_width = area.width - input_x - inset - UiSx(40) - UiSx(8);
        auto* recipient_box = PhoneCreateOutlinedButton(area.root, recipient_width,
                                                       kPhoneListBarH, UiSx(10));
        lv_obj_set_x(recipient_box, input_x);
        s_ui.recipient_input = PhoneCreateSingleLineInput(recipient_box, LangString_SMS_RECIPIENT_HINT,
            recipient_width - UiSx(20), kPhoneListBarH - UiSy(8));
        lv_obj_align(s_ui.recipient_input, LV_ALIGN_LEFT_MID, UiSx(10), 0);
        lv_obj_add_event_cb(s_ui.recipient_input, OpenKeyboard, LV_EVENT_CLICKED, s_ui.recipient_input);
        lv_obj_add_event_cb(recipient_box, OpenKeyboard, LV_EVENT_CLICKED, s_ui.recipient_input);
        auto* pick = PhoneCreateOutlinedButton(area.root, UiSx(40), kPhoneListBarH, UiSx(10));
        lv_obj_set_x(pick, area.width - inset - UiSx(40));
        auto* label = lv_label_create(pick);
        lv_label_set_text(label, "+");
        lv_obj_set_style_text_font(label, UiFont(), 0);
        lv_obj_center(label);
        lv_obj_add_event_cb(pick, [](lv_event_t*) { ShowContactPicker(); }, LV_EVENT_CLICKED, nullptr);
    }
    s_ui.root = lv_obj_create(area.root);
    lv_obj_remove_style_all(s_ui.root);
    lv_obj_clear_flag(s_ui.root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_ui.root, area.width, height);
    lv_obj_set_y(s_ui.root, editor_top);
    lv_obj_set_flex_flow(s_ui.root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(s_ui.root, inset, 0);
    lv_obj_set_style_pad_bottom(s_ui.root, kGap, 0);
    lv_obj_set_style_pad_row(s_ui.root, kGap, 0);
    auto* list = lv_obj_create(s_ui.root);
    lv_obj_remove_style_all(list);
    lv_obj_clear_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(list, lv_pct(100), 0);
    lv_obj_set_flex_grow(list, 1);
    s_ui.input = PhoneCreateSingleLineInput(s_ui.root, LangString_SMS_INPUT_HINT, 0, kPhoneListBarH - UiSy(8));
    s_ui.composer = ScreenKeyboardCreateInputBar(s_ui.root, s_ui.input, kPhoneListBarH, OnSendClicked);
    lv_obj_add_event_cb(s_ui.input, OpenKeyboard, LV_EVENT_CLICKED, s_ui.input);
    if (!number.empty()) {
        s_ui.chat.Create(list, {LangString_SMS_ME, s_ui.number.c_str(), LangString_SMS_EMPTY,
                                    LangString_COMMON_MEMORY_RETRY});
        lv_obj_add_event_cb(list, [](lv_event_t*) { s_ui.chat.Resize(); }, LV_EVENT_SIZE_CHANGED, nullptr);
        lv_obj_add_event_cb(list, [](lv_event_t*) {
            if (auto* input = lv_indev_active()) {
                lv_point_t point{};
                lv_indev_get_point(input, &point);
                s_ui.chat.TurnPage(point.x < LV_HOR_RES / 2 ? -1 : 1);
            }
        }, LV_EVENT_CLICKED, nullptr);
    }
    PaintMessages(true);
}

void SmsThreadViewSendFinished(uint32_t sequence, bool sent) {
    if (!s_ui.sending || sequence != s_ui.send_sequence) {
        return;
    }
    SetSending(false);
    if (sent) {
        lv_textarea_set_text(s_ui.input, "");
        if (s_ui.number.empty()) {
            SmsShellShowThread(s_ui.send_number);
        } else {
            PaintMessages(true);
        }
    }
}

void SmsThreadViewPoll() {
    if (s_ui.contact_mask) {
        CellularListViewPoll();
    }
    if (!s_ui.number.empty() && SmsStoreVersion() != s_seen_version) {
        PaintMessages(false);
    }
}

bool SmsThreadViewPage(int delta) {
    return !s_ui.number.empty() && s_ui.chat.TurnPage(delta);
}

void SmsThreadViewCloseOverlay() {
    CloseKeyboard();
    CloseContactPicker();
}

void SmsThreadViewDestroy() {
    s_picker_modal.Unbind();
    if (s_ui.contact_mask) {
        CellularListViewDestroy();
    }
    s_ui = {};
}
