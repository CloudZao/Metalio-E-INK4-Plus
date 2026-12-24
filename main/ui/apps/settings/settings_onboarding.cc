#include <cstring>
#include <new>
#include <string>
#include <esp_log.h>
#include <wifi_station.h>
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/board/board.h"
#include "infra/storage/settings.h"
#include "sysmgmt/storage/user_config.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_device_binding.h"
#include "ui/apps/settings/settings_network_tab.h"
#include "ui/apps/settings/settings_onboarding.h"
#include "ui/apps/settings/settings_screen.h"
#include "ui/apps/settings/settings_tabs.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_options.h"

#define TAG "Onboarding"

static constexpr const char* kScreenId = "onboarding";
static constexpr lv_coord_t kButtonH = UiSy(48);

enum class OnboardingStep : int {
    kLanguage = 0,
    kNetwork = 1,
    kBind = 2,
    kDone = 3,
};

struct OnboardingSave : ScreenUiCompletion {
    uint32_t generation = 0; // 发起保存的完成页
    bool success = false; // 存储任务提交结果
};

static lv_obj_t* s_network_value = nullptr; // 当前引导页的网络状态行
static lv_obj_t* s_network_hint = nullptr;
static lv_obj_t* s_network_footer = nullptr;
static UiPageLifecycle s_page;
static OnboardingStep s_step = OnboardingStep::kLanguage;
static bool s_from_boot = false;
static bool s_done = false;
static bool s_skipped = false; // 只在当前启动有效，不参与共享配置同步
static bool s_saving = false;
static OnboardingSave s_save;

void OnboardingLoadFromNvs() {
    Settings settings(kBoardUiNvsNamespace, false);
    s_skipped = false;
    s_done = settings.GetInt("setup_done", -1) == 0;
}

bool OnboardingIsDone() {
    return s_done;
}

bool OnboardingRequired() {
    return !s_done && !s_skipped;
}

static void RefreshNetworkValue() {
    if (!s_network_value) {
        return;
    }
    const bool connected = Board::GetInstance().IsNetworkReady();
    std::string value;
    if (connected && !SettingsNetworkTab_IsCellular()) {
        value = WifiStation::GetInstance().GetSsid();
        if (!value.empty()) {
            value += ' ';
        }
    }
    value += connected ? LangString_QUICK_CONNECTED : LangString_SETTINGS_NOT_CONNECTED;
    if (value != lv_label_get_text(s_network_value)) {
        lv_label_set_text(s_network_value, value.c_str());
    }
    if (s_network_footer && lv_obj_has_flag(s_network_hint, LV_OBJ_FLAG_HIDDEN) != connected) {
        lv_obj_set_flag(s_network_hint, LV_OBJ_FLAG_HIDDEN, connected);
        lv_obj_set_flag(lv_obj_get_child(s_network_footer, 0), LV_OBJ_FLAG_HIDDEN, connected);
        auto* action = lv_obj_get_child(s_network_footer, 1);
        lv_label_set_text(lv_obj_get_child(action, 0),
                          connected ? LangString_ONBOARDING_NEXT : LangString_ONBOARDING_NETWORK_SELECT);
    }
}

static void CreateNetworkRow(lv_obj_t* group) {
    const char* title = SettingsNetworkTab_IsCellular() ? LangString_COMMON_CELLULAR_4G : LangString_SETTINGS_TAB_NETWORK;
    auto* row = SettingsCreateListRow(group, title, "", nullptr, 0, false);
    s_network_value = lv_obj_get_child(row, 1);
}

static void CreateButton(lv_obj_t* parent, const char* text, bool filled, lv_event_cb_t callback) {
    auto* button = ScreenCreateOutlineButton(parent, text, 0, kButtonH, callback);
    lv_obj_set_flex_grow(button, 1);
    if (filled) {
        lv_obj_set_style_bg_color(button, UiColorForeground(), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(button, 0), UiColorBackground(), 0);
    }
}

static void GoToStep(int delta) {
    s_step = static_cast<OnboardingStep>(static_cast<int>(s_step) + delta);
    ScreenNavigateReplace(OnboardingScreen::CreateCurrent);
}

static void LeaveGuide() {
    if (s_from_boot) {
        ScreenGoHome();
        return;
    }
    ScreenNavigateBack();
}

static void OnBackClicked(lv_event_t*) {
    if (s_saving) {
        return;
    }
    if (s_step != OnboardingStep::kLanguage) {
        GoToStep(-1);
        return;
    }
    if (!s_from_boot) {
        LeaveGuide();
    }
}

static void OnNextClicked(lv_event_t*) {
    if (s_step != OnboardingStep::kDone) {
        GoToStep(1);
    }
}

static void OnSelectNetwork(lv_event_t*) {
    ScreenNavigateTo(SettingsScreen::CreateGuideNetwork, OnboardingScreen::CreateCurrent);
}

static void OnNetworkAction(lv_event_t*) {
    if (Board::GetInstance().IsNetworkReady()) {
        OnNextClicked(nullptr);
    } else {
        OnSelectNetwork(nullptr);
    }
}

static void FinishSetupSave(ScreenUiCompletion*) {
    s_saving = false;
    s_done = s_save.success;
    if (!s_page.IsCurrent(s_save.generation)) {
        return;
    }
    if (!s_done) {
        ScreenShowToast(LangString_COMMON_SAVE_FAILED);
        return;
    }
    LeaveGuide();
}

static void SaveSetupDone() {
    s_save.success = false;
    try {
        Settings settings(kBoardUiNvsNamespace, true);
        s_save.success = settings.SetInt("setup_done", 0) && settings.Commit();
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=save_setup_done result=no_memory");
    }
    ScreenCompleteWork(&s_save);
}

static void OnStartClicked(lv_event_t*) {
    if (s_saving) {
        return;
    }
    if (s_done) {
        LeaveGuide();
        return;
    }
    s_save.generation = s_page.Generation();
    s_save.apply = FinishSetupSave;
    s_saving = true;
    if (!TaskExecutor::Schedule(SaveSetupDone, TaskDomain::Storage)) {
        s_saving = false;
        ESP_LOGE(TAG, "operation=save_setup_done stage=schedule result=failed");
        ScreenShowToast(LangString_COMMON_SAVE_FAILED);
    }
}

static void BuildProgress(lv_obj_t* header) {
    auto* row = lv_obj_create(header);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), UiSy(8));
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, UiSx(6), 0);
    lv_obj_clear_flag(row, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    for (int i = 0; i <= static_cast<int>(OnboardingStep::kDone); ++i) {
        auto* bar = lv_obj_create(row);
        lv_obj_remove_style_all(bar);
        lv_obj_set_height(bar, UiSy(4));
        lv_obj_set_flex_grow(bar, 1);
        lv_obj_set_style_radius(bar, UiSy(2), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(bar, i <= static_cast<int>(s_step) ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_border_width(bar, 1, 0);
        lv_obj_set_style_border_color(bar, UiColorForeground(), 0);
        lv_obj_clear_flag(bar, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    }
}

static void CreateStepText(lv_obj_t* body, const char* title, const char* hint = nullptr) {
    SettingsCreateText(body, title, UiFont(UiFontRole::Large));
    if (hint) {
        SettingsCreateText(body, hint, UiFont(UiFontRole::Caption));
    }
}

static void BuildLanguage(lv_obj_t* body) {
    CreateStepText(body, LangString_SETTINGS_LANG_TITLE, LangString_ONBOARDING_LANG_HINT);
    SettingsCreateLanguageList(body, [](lv_event_t* event) {
        LangSetLanguage(static_cast<const char*>(lv_event_get_user_data(event)), true);
        ScreenNavigateReplace(OnboardingScreen::CreateCurrent);
    });
}

static void BuildNetwork(lv_obj_t* body) {
    CreateStepText(body, LangString_SETTINGS_TAB_NETWORK);
    s_network_hint = SettingsCreateText(body, LangString_ONBOARDING_NETWORK_HINT, UiFont(UiFontRole::Caption));
    auto* group = SettingsCreateListGroup(body);
    SettingsNetworkTab_KeepConnected(group);
    CreateNetworkRow(group);
}

static void BuildDone(lv_obj_t* body) {
    CreateStepText(body, LangString_ONBOARDING_DONE_TITLE, LangString_ONBOARDING_DONE_HINT);
    auto* group = SettingsCreateListGroup(body);
    SettingsCreateListRow(group, LangString_SETTINGS_TAB_LANGUAGE, SettingsLanguageName(), nullptr, 0, false);
    CreateNetworkRow(group);
    DeviceBindingCreateRow(group, LangString_DEVICE_BIND_TITLE, nullptr);
}

static void BuildFooter(lv_obj_t* screen, lv_coord_t bottom) {
    auto* footer = lv_obj_create(screen);
    lv_obj_remove_style_all(footer);
    lv_obj_set_size(footer, LV_HOR_RES - 2 * UiSx(16), LV_SIZE_CONTENT);
    lv_obj_align(footer, LV_ALIGN_BOTTOM_MID, 0, -bottom);
    lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(footer, UiSx(10), 0);
    lv_obj_clear_flag(footer, LV_OBJ_FLAG_SCROLLABLE);
    if (s_step == OnboardingStep::kNetwork) {
        CreateButton(footer, LangString_ONBOARDING_SKIP, false, OnNextClicked);
        CreateButton(footer, LangString_ONBOARDING_NETWORK_SELECT, true, OnNetworkAction);
        s_network_footer = footer;
    } else if (s_step == OnboardingStep::kDone) {
        CreateButton(footer, LangString_ONBOARDING_START, true, OnStartClicked);
    } else {
        CreateButton(footer, LangString_ONBOARDING_NEXT, true, OnNextClicked);
    }
}

static bool OnBootLongPress(const char* key) {
    if (std::strcmp(key, "vk_volume_both") != 0 || s_done) {
        return false;
    }
    if (!s_saving) {
        // 出厂测试只跳过本次启动，不写入共享配置。
        s_skipped = true;
        ESP_LOGI(TAG, "Factory skip requested for this boot");
        LeaveGuide();
    }
    return true;
}

static bool OnKey(const char* key) {
    if (key == nullptr) {
        return false;
    }
    if (std::strcmp(key, "vk_home") == 0 || std::strcmp(key, "vk_prev") == 0) {
        OnBackClicked(nullptr);
        return true;
    }
    if (std::strcmp(key, "vk_next") == 0) {
        if (s_step == OnboardingStep::kDone) {
            OnStartClicked(nullptr);
        } else if (s_step == OnboardingStep::kNetwork) {
            OnNetworkAction(nullptr);
        } else {
            OnNextClicked(nullptr);
        }
        return true;
    }
    return false;
}

lv_obj_t* OnboardingScreen::CreateCurrent() {
    s_network_value = nullptr;
    s_network_hint = nullptr;
    s_network_footer = nullptr;
    lv_obj_t* scr = lv_obj_create(nullptr);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UiFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);

    EpdStatusBar status = ScreenCreateStatusBar(scr);
    auto* header = ScreenCreatePageHeader(scr, status.height);
    const int back_inset = ScreenPageInset(UiSx(6));
    ScreenCreatePageTitle(header, LangString_SETTINGS_ONBOARDING, back_inset + kScreenBackButtonWidth);
    if (s_step != OnboardingStep::kLanguage || !s_from_boot) {
        auto* back = ScreenCreateBackButton(header, OnBackClicked);
        lv_obj_align(back, LV_ALIGN_LEFT_MID, back_inset, 0);
    }

    const int navigation = s_from_boot ? 0 : SettingsCreateNavigation(scr);
    const int footer_h = kButtonH + UiSy(16);
    auto* body = lv_obj_create(scr);
    lv_obj_remove_style_all(body);
    const int top = status.height + kScreenListHeaderH + UiSy(8);
    lv_obj_set_pos(body, UiSx(16), top);
    lv_obj_set_size(body, LV_HOR_RES - 2 * UiSx(16), LV_VER_RES - top - footer_h - navigation);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(body, UiSy(12), 0);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    BuildProgress(body);

    switch (s_step) {
        case OnboardingStep::kLanguage:
            BuildLanguage(body);
            break;
        case OnboardingStep::kNetwork:
            BuildNetwork(body);
            break;
        case OnboardingStep::kBind:
            CreateStepText(body, LangString_BINDING_TITLE);
            DeviceBindingBuild(body, OnSelectNetwork);
            break;
        case OnboardingStep::kDone:
            BuildDone(body);
            break;
    }
    BuildFooter(scr, UiSy(12) + navigation);
    RefreshNetworkValue();

    ScreenSetIsHome(false);
    VkKeyScreenDesc keys{OnboardingScreen::CreateCurrent};
    keys.on_key = OnKey;
    keys.on_key_long_press = s_from_boot ? OnBootLongPress : nullptr;
    VkKey_AttachScreen(scr, kScreenId, keys);
    s_page.Bind(scr, {RefreshNetworkValue, nullptr, nullptr, s_network_value ? 400u : 0u});
    return scr;
}

lv_obj_t* OnboardingScreen::CreateFromBoot() {
    s_from_boot = true;
    s_step = OnboardingStep::kLanguage;
    return CreateCurrent();
}

lv_obj_t* OnboardingScreen::Create() {
    s_from_boot = false;
    s_step = OnboardingStep::kLanguage;
    return CreateCurrent();
}
