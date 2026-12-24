#include <cstring>
#include "ui/apps/settings/settings_tabs.h"
#include "assets/lang_config.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_screen.h"
#include "ui/common/runtime/screen_common_nav.h"

struct SettingsLangOption {
    const char* code;        // 语言码
    const char* const* title;  // 选项标题
};

static constexpr SettingsLangOption kLangOptions[] = {
    {"zh-CN", &LangString_SETTINGS_LANG_ZH_CN},
    {"en-US", &LangString_SETTINGS_LANG_EN_US},
};

const char* SettingsLanguageName() {
    for (const auto& option : kLangOptions) {
        if (std::strcmp(LangCode, option.code) == 0) {
            return *option.title;
        }
    }
    return LangCode;
}

void SettingsCreateLanguageList(lv_obj_t* parent, lv_event_cb_t select) {
    auto* group = SettingsCreateListGroup(parent);
    for (const auto& option : kLangOptions) {
        const bool current = std::strcmp(LangCode, option.code) == 0;
        auto* row = SettingsCreateListRow(group, *option.title, "", current ? nullptr : select,
                                          reinterpret_cast<intptr_t>(option.code), false);
        SettingsSetListRowCurrent(row, current);
    }
}

void SettingsLanguageTab_Build(lv_obj_t* page) {
    auto* section = SettingsCreateSection(page, LangString_SETTINGS_LANG_TITLE);
    SettingsCreateLanguageList(section, [](lv_event_t* event) {
        LangSetLanguage(static_cast<const char*>(lv_event_get_user_data(event)), true);
        ScreenNavigateReplace(SettingsScreen::CreateCurrent);
    });
}
