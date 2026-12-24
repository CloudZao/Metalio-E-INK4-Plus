#include <cstdint>
#include <iterator>
#include "assets/lang_config.h"
#include "assets/lang_pixel.h"
#include "assets/lang_reading.h"
#include "sysmgmt/storage/user_config.h"
#include "ui/apps/settings/settings_tabs.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_screen.h"
#include "ui/home/home_screen.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/screen_frontlight.h"
#include "ui/common/widgets/screen_common.h"

static constexpr const char* const* kThemeTitles[] = {
    &LangString_SETTINGS_THEME_WHITE,
    &LangString_SETTINGS_THEME_GRAY,
    &LangString_SETTINGS_THEME_BORDER,
    &LangString_SETTINGS_THEME_SLASH,
    &LangString_SETTINGS_THEME_PIXEL,
    &LangString_SETTINGS_THEME_READING,
};
static_assert(std::size(kThemeTitles) == kHomeStyleCount);

struct SettingsThemeUi {
    lv_obj_t* rows[kHomeStyleCount] = {};  // 样式选项行
    lv_obj_t* modes[2] = {};  // 白天与黑夜模式选项
};

static SettingsThemeUi s_ui;
static int s_pending_style = kHomeStyleWhite; // 等待屏幕可绘制时应用的最新主题

static void RefreshThemeOptions() {
    for (int i = 0; i < 2; ++i) {
        if (s_ui.modes[i]) {
            SettingsSetListRowCurrent(s_ui.modes[i], UiThemeIsDark() == (i != 0));
        }
    }
    const int style = HomeScreen::LoadCardStyle();
    for (int i = 0; i < kHomeStyleCount; ++i) {
        if (s_ui.rows[i] != nullptr) {
            SettingsSetListRowCurrent(s_ui.rows[i], i == style);
        }
    }
}

static void OnModeClicked(lv_event_t* event) {
    const bool dark = reinterpret_cast<intptr_t>(lv_event_get_user_data(event)) != 0;
    if (UiThemeIsDark() != dark && UiThemeSetDark(dark)) {
        RefreshThemeOptions();
        if (dark) {
            ScreenShowToast(LangString_SETTINGS_THEME_NIGHT_HINT);
        }
    }
}

static void OnThemeOptionClicked(lv_event_t* e) {
    const int style = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (UiThemeIsReading() != (style == kHomeStyleReading)) {
        // 新布局与主题状态同帧切换，取消或覆盖待处理导航时不改变当前界面。
        s_pending_style = style;
        ScreenNavigateReplace([] {
            const bool was_reading = UiThemeIsReading();
            HomeScreen::SaveCardStyle(s_pending_style);
            if (was_reading && !UiThemeIsReading()) {
                ScreenCommon_ClearBackStack();
            }
            return SettingsScreen::CreateCurrent();
        });
        return;
    }
    ScreenCommon_CancelPendingNavigation();
    if (HomeScreen::LoadCardStyle() != style) {
        HomeScreen::SaveCardStyle(style);
        RefreshThemeOptions();
    }
}

const char* SettingsThemeTab_CurrentName() {
    return *kThemeTitles[HomeScreen::LoadCardStyle()];
}

void SettingsThemeTab_Build(lv_obj_t* page) {
    s_ui = {};
    ScreenFrontlightSetChangedCallback(RefreshThemeOptions);

    auto* modes = SettingsCreateSection(page, LangString_SETTINGS_THEME_MODE);
    auto* mode_group = SettingsCreateListGroup(modes);
    s_ui.modes[0] = SettingsCreateListRow(mode_group, LangString_SETTINGS_THEME_DAY, "", OnModeClicked, 0, false);
    s_ui.modes[1] = SettingsCreateListRow(mode_group, LangString_SETTINGS_THEME_NIGHT, "", OnModeClicked, 1, false);

    auto* section = SettingsCreateSection(page, LangString_SETTINGS_THEME_TITLE);

    auto* group = SettingsCreateListGroup(section);
    for (int i = 0; i < kHomeStyleCount; ++i) {
        if (!HomeStyleSupported(i)) {
            continue;
        }
        s_ui.rows[i] = SettingsCreateListRow(group, *kThemeTitles[i], "", OnThemeOptionClicked, i, false);
    }

    RefreshThemeOptions();
}

void SettingsThemeTab_Reset() {
    ScreenFrontlightSetChangedCallback(nullptr);
    s_ui = {};
}
