#include <esp_log.h>
#include <lvgl.h>
#include "ui/apps/settings/settings_test/settings_test_tab.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/storage/sd_access.h"
#include "ui/apps/settings/settings_test/settings_test_battery_screen.h"
#include "ui/apps/settings/settings_test/settings_test_display_screen.h"
#include "ui/apps/settings/settings_test/settings_test_margin_screen.h"
#include "ui/apps/settings/settings_test/settings_test_screens.h"
#include "ui/apps/settings/settings_test/settings_test_touch_screen.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/system_control.h"
#include "sysmgmt/storage/user_config.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/storage_error_text.h"

static constexpr const char* TAG = "SettingsTestTab";
static bool s_resetting = false;
static ScreenUiCompletion s_reset_completion;

static void RestoreDefaults(unsigned generation) {
    if (s_resetting) {
        return;
    }
    s_resetting = true;
    s_reset_completion.apply = [](ScreenUiCompletion*) {
        s_resetting = false;
        ScreenShowToast(LangString_SETTINGS_FACTORY_RESET_FAILED);
    };
    ScreenShowToast(LangString_SETTINGS_FACTORY_RESETTING);
    if (!TaskExecutor::Schedule([generation] {
            if (UserConfigRestoreDefaults(generation)) {
                return;
            }
            ScreenCompleteWork(&s_reset_completion);
        }, TaskDomain::Storage)) {
        ESP_LOGE(TAG, "operation=reset stage=submit result=rejected");
        s_resetting = false;
        ScreenShowToast(LangString_SETTINGS_FACTORY_RESET_FAILED);
    }
}

static void OnFactoryResetClicked(lv_event_t* event) {
    if (s_resetting) {
        return;
    }
    const auto generation = SdAccessMountGeneration();
    const auto status = SdAccessStatus();
    if (status.code == StorageErrorCode::Busy || status.code == StorageErrorCode::UsbOwned) {
        ScreenShowToast(StorageErrorText(status));
        return;
    }
    const char* question = status ? LangString_SETTINGS_FACTORY_RESET_NO_CARD
                                  : LangString_SETTINGS_FACTORY_RESET_QUESTION;
    ScreenDialogAction actions[] = {
        {LangString_COMMON_CONFIRM, [generation] { RestoreDefaults(generation); }},
        {LangString_COMMON_CANCEL, {}}
    };
    if (!ScreenShowChoiceDialog(lv_obj_get_screen(lv_event_get_target_obj(event)), question, actions, 2)) {
        ESP_LOGE(TAG, "operation=reset stage=dialog result=unavailable");
    }
}

static void OnAutoTestClicked(lv_event_t* /*e*/) {
    ESP_LOGI(TAG, "open auto test screen");
    ScreenNavigateTo(SettingsTestAutoScreen::Create);
}

static void OnTouchTestClicked(lv_event_t* /*e*/) {
    ESP_LOGI(TAG, "open touch test screen");
    ScreenNavigateTo(SettingsTestTouchScreen::Create);
}

static void OnBatteryTestClicked(lv_event_t* /*e*/) {
    ESP_LOGI(TAG, "open battery test screen");
    ScreenNavigateTo(SettingsTestBatteryScreen::Create);
}

static void OnAgingTestClicked(lv_event_t* /*e*/) {
    ESP_LOGI(TAG, "open aging test screen");
    ScreenNavigateTo(SettingsTestAgingScreen::Create);
}

void SettingsTestTab_Build(lv_obj_t* page) {
    auto* tests = SettingsCreateSection(page, LangString_SETTINGS_TEST_MODES);
    auto* group = SettingsCreateListGroup(tests);
    SettingsCreateListRow(group, LangString_SETTINGS_TEST_AUTO, "", OnAutoTestClicked);
    SettingsCreateListRow(group, LangString_SETTINGS_TEST_TOUCH, "", OnTouchTestClicked);
    SettingsCreateListRow(group, LangString_SETTINGS_TEST_BATTERY, "", OnBatteryTestClicked);
    SettingsCreateListRow(group, LangString_SETTINGS_TEST_AGING, "", OnAgingTestClicked);
    SettingsCreateListRow(group, LangString_SETTINGS_TEST_DISPLAY, "",
                          [](lv_event_t*) { ScreenNavigateTo(SettingsTestDisplayScreen::Create); });
    SettingsCreateListRow(group, LangString_SETTINGS_TEST_MARGIN, "",
                          [](lv_event_t*) { ScreenNavigateTo(SettingsTestMarginScreen::Create); });
    auto* operations = SettingsCreateSection(page, LangString_SETTINGS_SYSTEM_ACTIONS);
    auto* actions = SettingsCreateListGroup(operations);
    SettingsCreateListRow(actions, LangString_SETTINGS_TEST_POWER_OFF, "",
                          [](lv_event_t*) { PowerPolicy::GetInstance().RequestPowerOff(); });
    SettingsCreateListRow(actions, LangString_COMMON_RESTART, "", [](lv_event_t*) {
        if (!SystemRequestReboot()) {
            ESP_LOGE(TAG, "test page reboot request failed");
        }
    });
    SettingsCreateListRow(actions, LangString_SETTINGS_FACTORY_RESET, "", OnFactoryResetClicked);
}
