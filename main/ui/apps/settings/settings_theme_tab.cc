#include "assets/lang_config.h"
#include "assets/lang_pixel.h"
#include "ui/apps/settings/settings_tabs.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/home/home_screen.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/screen_frontlight.h"
#include "ui/common/widgets/screen_common.h"

struct SettingsThemeOption {
    int style;                      // 卡片样式枚举
    const char* const* title;         // 语言资源槽，切换语言后按需读取
};

static constexpr SettingsThemeOption kThemeOptions[] = {
    {HomeScreen::kCardStyleWhite, &LangString_SETTINGS_THEME_WHITE},
    {HomeScreen::kCardStyleGray, &LangString_SETTINGS_THEME_GRAY},
    {HomeScreen::kCardStyleBorder, &LangString_SETTINGS_THEME_BORDER},
    {HomeScreen::kCardStyleSlash, &LangString_SETTINGS_THEME_SLASH},
    {HomeScreen::kCardStylePixel, &LangString_SETTINGS_THEME_PIXEL},
};
static constexpr int kThemeOptionCount = sizeof(kThemeOptions) / sizeof(kThemeOptions[0]);

struct SettingsThemeUi {
    lv_obj_t* rows[kThemeOptionCount] = {};  // 样式选项行
    lv_obj_t* modes[2] = {};  // 白天与黑夜模式选项
};

static SettingsThemeUi s_ui;

static void RefreshThemeOptions() {
    for (int i = 0; i < 2; ++i) {
        if (s_ui.modes[i]) {
            SettingsSetListRowCurrent(s_ui.modes[i], UiThemeIsDark() == (i != 0));
        }
    }
    const int style = HomeScreen::LoadCardStyle();
    for (int i = 0; i < kThemeOptionCount; ++i) {
        if (s_ui.rows[i] != nullptr) {
            SettingsSetListRowCurrent(s_ui.rows[i], kThemeOptions[i].style == style);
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
    if (HomeScreen::LoadCardStyle() == style) {
        return;
    }
    HomeScreen::SaveCardStyle(style);
    RefreshThemeOptions();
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
    for (int i = 0; i < kThemeOptionCount; ++i) {
        s_ui.rows[i] = SettingsCreateListRow(group, *kThemeOptions[i].title, "", OnThemeOptionClicked,
                                              static_cast<intptr_t>(kThemeOptions[i].style), false);
    }

    RefreshThemeOptions();
}

void SettingsThemeTab_Reset() {
    ScreenFrontlightSetChangedCallback(nullptr);
    s_ui = {};
}
