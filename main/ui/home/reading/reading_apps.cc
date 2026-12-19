#include <algorithm>
#include <lvgl.h>
#include "assets/lang_reading.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/home/home_screen_ui.h"
#include "ui/home/reading/reading_apps.h"
#include "ui/home/reading/reading_nav.h"
#include "ui/common/widgets/reading_assets.h"

static constexpr int kAppColumns = 3;
static constexpr int kAppRows = kReadingAppsPerPage / kAppColumns;

static const lv_image_dsc_t* ReadingAppIcon(UiAppId id) {
    switch (id) {
        case UiAppId::Wallpaper:
            return &kReadingAppWallpaper;
        case UiAppId::Assistant:
            return &kReadingAppAi;
        case UiAppId::Cloud:
            return &kReadingAppTransfer;
        case UiAppId::Checklist:
            return &kReadingAppNote;
        case UiAppId::WorkBuddy:
            return &kReadingAppBuddy;
        case UiAppId::Files:
            return &kReadingAppFiles;
        case UiAppId::Store:
            return &kReadingAppStore;
        default:
            return nullptr;
    }
}

void HomeReadingBuildApps(lv_obj_t* screen, int status_height) {
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    auto* header = ScreenCreatePageHeader(screen, status_height);
    ScreenCreatePageTitle(header, LangString_READING_APPS);

    Home_apps = lv_obj_create(screen);
    lv_obj_remove_style_all(Home_apps);
    lv_obj_clear_flag(Home_apps, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(Home_apps, LV_OBJ_FLAG_CLICKABLE);
    const int apps_top = status_height + kScreenListContentTop;
    // 为分页点和底栏预留空间，与 Home_CreatePageIndicator 对齐
    const int bottom_reserved = UiSy(8) + kReadingNavigationHeight + UiSy(30);
    const int row_height = std::max<int>(ReadingY(150), (LV_VER_RES - apps_top - bottom_reserved) / kAppRows);
    lv_obj_set_pos(Home_apps, kScreenListSideInset, apps_top);
    lv_obj_set_size(Home_apps, kScreenListContentWidth, row_height * kAppRows);
    HomeReadingFillApps();
}

void HomeReadingFillApps() {
    const int row_height = lv_obj_get_style_height(Home_apps, LV_PART_MAIN) / kAppRows;
    lv_obj_clean(Home_apps);
    const int first = Home_page * kReadingAppsPerPage;
    const int end = std::min(first + kReadingAppsPerPage, kTotalApps);
    constexpr int width = kScreenListContentWidth / kAppColumns;
    for (int i = first; i < end; ++i) {
        auto& app = kApps[i];
        const int slot = i - first;
        auto* cell = lv_obj_create(Home_apps);
        lv_obj_remove_style_all(cell);
        lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
        const int x = (slot % kAppColumns) * (kScreenListContentWidth - width) / (kAppColumns - 1);
        lv_obj_set_size(cell, width, row_height);
        lv_obj_set_pos(cell, x, slot / kAppColumns * row_height);
        lv_obj_set_user_data(cell, &app);
        lv_obj_add_event_cb(cell, Home_OnAppClicked, LV_EVENT_CLICKED, &app);
        HapticAttachClick(cell);

        auto* frame = ReadingImage(cell, kReadingAppFrame);
        lv_obj_set_size(frame, kReadingAppFrame.header.w, kReadingAppFrame.header.h);
        lv_obj_align(frame, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_t* icon;
        if (const auto* source = ReadingAppIcon(app.builtin_id)) {
            icon = ReadingImage(frame, *source);
        } else {
            icon = lv_image_create(frame);
            lv_obj_clear_flag(icon, LV_OBJ_FLAG_SCROLLABLE);
            Home_SetAppIcon(icon, app, ReadingX(48));
            lv_obj_set_style_image_recolor(icon, UiColorForeground(), 0);
            lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
        }
        lv_obj_center(icon);
        auto* label = lv_label_create(cell);
        lv_label_set_text(label, Home_AppLabel(app));
        ScreenFitLabel(label, width - 2 * UiSx(3), ReadingY(66), UiFont(UiFontRole::Caption));
        lv_obj_align(label, LV_ALIGN_TOP_MID, 0, ReadingY(99));
    }
}
