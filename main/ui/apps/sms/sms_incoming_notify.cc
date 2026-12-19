#include <memory>
#include <new>
#include <string>
#include <esp_log.h>
#include <lvgl.h>
#include "boards/common/haptics/vibration.h"
#include "business/haptics/haptic_preferences.h"
#include "business/sms/sms_codec.h"
#include "business/sms/sms_preferences.h"
#include "business/sms/sms_store.h"
#include "business/telephony/phone_call.h"
#include "sysmgmt/power/standby_presentation.h"
#include "sysmgmt/update/update_presentation.h"
#include "ui/apps/sms/sms_incoming_notify.h"
#include "ui/apps/telephony/phone_screen.h"
#include "ui/apps/telephony/phone_views.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"

static constexpr const char* kTag = "SmsIncomingUi";

struct SmsNotice {
    std::string number; // 会话号码，仅在 UI 线程显示
    std::string text; // 完整 UTF-8 预览
};

static lv_obj_t* s_banner = nullptr;
static lv_timer_t* s_timer = nullptr;
static std::string s_number;

static void CloseBanner() {
    if (s_banner) {
        lv_obj_delete(s_banner);
    }
}

static void OnBannerClicked(lv_event_t*) try {
    const std::string number = s_number;
    CloseBanner();
    PhoneScreen::OpenSmsThread(number);
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=open_thread result=no_memory");
}

static void ShowNotice(void* data) try {
    std::unique_ptr<SmsNotice> message(static_cast<SmsNotice*>(data));
    if (OtaConfirmDialog::IsActive() || OtaUpgradeScreen::IsActive()) {
        return;
    }
    // 来电期间由电话模块独占提醒，短信仍入库，避免覆盖来电振动与操作区。
    if (PhoneCallGetSnapshot().phase != PhoneCallPhase::Idle) {
        return;
    }
    if (StandbyPresentation::IsActive()) {
        StandbyPresentation::RequestWake();
    }
    if (SmsVibrationIsEnabled()) {
        Vibration_PulseFeedback(static_cast<uint8_t>(HapticGetIntensity()));
    }
    if (PhoneScreen::IsViewingSmsThread(message->number)) {
        return;
    }
    const std::string name = SmsResolveDisplayName(message->number);
    const std::string text = (name.empty() ? PhoneFormatNumber(message->number) : name) + "\n" + message->text;
    s_number = std::move(message->number);
    if (!s_banner) {
        s_banner = ScreenCreateToast(lv_layer_top(), text.c_str());
        lv_obj_add_flag(s_banner, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_banner, OnBannerClicked, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(s_banner, [](lv_event_t*) {
            if (s_timer) {
                lv_timer_delete(s_timer);
                s_timer = nullptr;
            }
            s_banner = nullptr;
            s_number.clear();
        }, LV_EVENT_DELETE, nullptr);
    } else {
        ScreenSetToastText(s_banner, text.c_str());
    }
    if (!s_timer) {
        s_timer = lv_timer_create([](lv_timer_t*) { CloseBanner(); }, 3000, nullptr);
    } else {
        lv_timer_reset(s_timer);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=show result=no_memory");
    CloseBanner();
}

void SmsIncomingNotifyShow(const char* number, const char* text) try {
    if (!number || !*number || !text || !*text) {
        return;
    }
    auto message = std::make_unique<SmsNotice>();
    message->number = number;
    message->text = SmsMakePreview(text, 80);
    if (ScreenLvAsync(ShowNotice, message.get())) {
        message.release();
    } else {
        ESP_LOGW(kTag, "operation=show stage=dispatch result=unavailable");
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=queue_notice result=no_memory");
}
