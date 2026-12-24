#include <memory>
#include <new>
#include <string>
#include <vector>
#include <esp_log.h>
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "business/app_store/app_audio_player.h"
#include "business/app_store/app_store.h"
#include "business/telephony/ringtone_preferences.h"
#include "business/sms/sms_preferences.h"
#include "infra/storage/key_bindings.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_incoming_tab.h"
#include "ui/apps/settings/settings_screen.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"

static constexpr const char* kTag = "SettingsIncoming";

struct SettingsIncomingUi {
    lv_obj_t* page = nullptr;
    std::vector<std::string> files;
    std::vector<lv_obj_t*> rows;
    bool ringtone_list = false;
};

static SettingsIncomingUi s_ui;
static std::shared_ptr<AppAudioPlayer> s_preview;
static bool s_reject_saving = false;

struct SettingsIncomingRejectSave : ScreenUiCompletion {
    bool enabled = true; // 保存任务接纳的开关快照
    BindingSaveResult result = BindingSaveResult::IoError; // 保存结果
};
static SettingsIncomingRejectSave s_reject_save;

static void BuildMainPage();
static void BuildRingtonePage();

static void OnRejectKeyChanged(lv_event_t* event) {
    if (s_reject_saving) {
        return;
    }
    auto* toggle = lv_event_get_target_obj(event);
    s_reject_save.enabled = lv_obj_has_state(toggle, LV_STATE_CHECKED);
    lv_obj_add_state(toggle, LV_STATE_DISABLED);
    s_reject_save.apply = [](ScreenUiCompletion*) {
        s_reject_saving = false;
        if (s_reject_save.result == BindingSaveResult::IoError) {
            ScreenShowToast(LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD);
        } else if (s_reject_save.result == BindingSaveResult::Volatile) {
            ScreenShowToast(LangString_SETTINGS_KEYS_SD_UNAVAILABLE_CHANGES_APPLY_TO_THIS_SESSION_ONLY);
        }
        if (s_ui.page && !s_ui.ringtone_list) {
            BuildMainPage();
        }
    };
    s_reject_saving = true;
    if (!TaskExecutor::Schedule([] {
            s_reject_save.result = BindingSaveResult::IoError;
            try {
                s_reject_save.result = KeyBindingsSetRejectKeepsAwake(s_reject_save.enabled);
            } catch (const std::bad_alloc&) {
                ESP_LOGE(kTag, "operation=reject_key stage=save result=no_memory");
            }
            ScreenCompleteWork(&s_reject_save);
        }, TaskDomain::Storage)) {
        s_reject_saving = false;
        ESP_LOGE(kTag, "operation=reject_key stage=schedule result=unavailable");
        ScreenShowToast(LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD);
        lv_obj_set_state(toggle, LV_STATE_CHECKED, KeyBindingsRejectKeepsAwake());
        lv_obj_remove_state(toggle, LV_STATE_DISABLED);
    }
}

static void StopPreview() {
    if (s_preview) {
        AppAudioStop(s_preview);
        s_preview.reset();
    }
}

static void StartPreview(const std::string& basename) {
    StopPreview();
    const std::string relative = RingtoneRelativePath(basename);
    if (relative.empty()) {
        return;
    }
    AppStoreItem item {};
    s_preview = AppAudioCreate(item);
    if (!s_preview) {
        ESP_LOGE(kTag, "operation=preview stage=create result=no_memory");
        return;
    }
    AppAudioSetForeground(s_preview, true);
    xz_app_audio_config_t config {};
    config.struct_size = sizeof(config);
    config.source = XZ_APP_AUDIO_SD;
    config.format = XZ_APP_AUDIO_MP3;
    config.loop = 0;
    config.path = relative.c_str();
    config.offset = 0;
    config.length = 0;
    config.flags = XZ_APP_AUDIO_SKIP_IDLE_CHECK;
    const int result = AppAudioPlay(s_preview, &config);
    if (result != XZ_APP_OK) {
        ESP_LOGW(kTag, "operation=preview stage=play code=%d", result);
        StopPreview();
    }
}

static void RefreshRingtoneSelection() {
    const std::string current = RingtoneEffectiveSelected();
    for (size_t i = 0; i < s_ui.rows.size(); ++i) {
        SettingsSetListRowCurrent(s_ui.rows[i], i < s_ui.files.size() && s_ui.files[i] == current);
    }
}

static void OnRingtoneClicked(lv_event_t* event) {
    const intptr_t index = reinterpret_cast<intptr_t>(lv_event_get_user_data(event));
    if (index < 0 || static_cast<size_t>(index) >= s_ui.files.size()) {
        return;
    }
    const std::string& file = s_ui.files[static_cast<size_t>(index)];
    if (!RingtoneSetSelected(file)) {
        ESP_LOGW(kTag, "operation=select stage=save result=failed");
        return;
    }
    RefreshRingtoneSelection();
    if (file.empty()) {
        StopPreview();
        return;
    }
    StartPreview(file);
}

static void OnVibeChanged(lv_event_t* event) {
    const bool enable = lv_obj_has_state(lv_event_get_current_target_obj(event), LV_STATE_CHECKED);
    if (RingtoneVibrationIsEnabled() == enable) {
        return;
    }
    RingtoneVibrationSetEnabled(enable);
}

static void OnSmsVibrationChanged(lv_event_t* event) {
    auto* toggle = lv_event_get_current_target_obj(event);
    const bool enable = lv_obj_has_state(toggle, LV_STATE_CHECKED);
    if (SmsVibrationIsEnabled() == enable) {
        return;
    }
    if (!SmsVibrationSetEnabled(enable)) {
        ScreenShowToast(LangString_SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD);
    }
    lv_obj_set_state(toggle, LV_STATE_CHECKED, SmsVibrationIsEnabled());
}

static void OnOpenRingtoneList(lv_event_t*) {
    BuildRingtonePage();
}

static void BuildMainPage() {
    if (!s_ui.page) {
        return;
    }
    StopPreview();
    lv_obj_clean(s_ui.page);
    s_ui.ringtone_list = false;
    s_ui.files.clear();
    s_ui.rows.clear();
    SettingsScreen::SetTitle(LangString_SETTINGS_TAB_INCOMING);

    auto* section = SettingsCreateSection(s_ui.page, LangString_SETTINGS_INCOMING_ALERT);
    auto* group = SettingsCreateListGroup(section);

    auto* reject_toggle = SettingsCreateToggle(group, LangString_SETTINGS_INCOMING_KEY_REJECT, OnRejectKeyChanged);
    lv_obj_set_state(reject_toggle, LV_STATE_CHECKED, KeyBindingsRejectKeepsAwake());
    lv_obj_set_state(reject_toggle, LV_STATE_DISABLED, s_reject_saving);

    lv_obj_t* vibe_toggle = SettingsCreateToggle(group, LangString_SETTINGS_INCOMING_VIBRATION, OnVibeChanged);
    lv_obj_set_state(vibe_toggle, LV_STATE_CHECKED, RingtoneVibrationIsEnabled());

    const std::string selected = RingtoneEffectiveSelected();
    const std::string summary =
        selected.empty() ? LangString_SETTINGS_INCOMING_NONE : RingtoneDisplayName(selected);
    SettingsCreateListRow(group, LangString_SETTINGS_INCOMING_RINGTONE, summary.c_str(), OnOpenRingtoneList);
    lv_obj_set_style_border_width(lv_obj_get_child(group, -1), 0, 0);

    section = SettingsCreateSection(s_ui.page, LangString_HOME_APP_SMS);
    group = SettingsCreateListGroup(section);
    auto* sms_toggle = SettingsCreateToggle(group, LangString_SETTINGS_SMS_VIBRATION, OnSmsVibrationChanged);
    lv_obj_set_state(sms_toggle, LV_STATE_CHECKED, SmsVibrationIsEnabled());
    lv_obj_set_style_border_width(lv_obj_get_child(group, -1), 0, 0);

}

static void BuildRingtonePage() {
    if (!s_ui.page) {
        return;
    }
    StopPreview();
    lv_obj_clean(s_ui.page);
    s_ui.ringtone_list = true;
    s_ui.files = RingtoneListMp3();
    s_ui.files.insert(s_ui.files.begin(), "");
    s_ui.rows.clear();
    SettingsScreen::SetTitle(LangString_SETTINGS_INCOMING_RINGTONE);

    auto* section = SettingsCreateSection(s_ui.page, LangString_SETTINGS_INCOMING_AVAILABLE);
    auto* group = SettingsCreateListGroup(section);
    for (size_t i = 0; i < s_ui.files.size(); ++i) {
        const std::string title = s_ui.files[i].empty() ? LangString_SETTINGS_INCOMING_NONE
                                                        : RingtoneDisplayName(s_ui.files[i]);
        auto* row = SettingsCreateListRow(group, title.c_str(), "", OnRingtoneClicked,
                                          static_cast<intptr_t>(i), false);
        s_ui.rows.push_back(row);
    }
    lv_obj_set_style_border_width(lv_obj_get_child(group, -1), 0, 0);
    RefreshRingtoneSelection();
}

void SettingsIncomingTab_Build(lv_obj_t* page) {
    SettingsIncomingTab_Reset();
    s_ui.page = page;
    BuildMainPage();
}

void SettingsIncomingTab_Reset() {
    StopPreview();
    s_ui = {};
}

bool SettingsIncomingTab_Back() {
    if (!s_ui.page || !s_ui.ringtone_list) {
        return false;
    }
    BuildMainPage();
    return true;
}
