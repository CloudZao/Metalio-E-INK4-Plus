#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <esp_log.h>
#include <lvgl.h>
#include "ui/apps/book/book_screen.h"
#include "ui/apps/settings/settings_screen.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/input_dispatch.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/screen_keyboard.h"
#include "ui/home/home_screen.h"
#include "ui/common/widgets/reading_assets.h"
#include "ui/home/reading/reading_nav.h"

static constexpr const char* TAG = "ReadingNav";
enum ReadingPageAction { kPageFirst, kPagePrevious, kPageNext, kPageLast, kPageActionCount };

struct ReadingTabEntry {
    const lv_image_dsc_t* icon;
    ScreenFactory factory; // 首页使用公共回首页操作
};

static constexpr ReadingTabEntry kTabs[] = {
    {&kReadingNavHome, nullptr},
    {&kReadingNavShelf, BookScreen::Create},
    {&kReadingNavApps, HomeScreen::CreateApps},
    {&kReadingNavSettings, SettingsScreen::Create},
};

static std::string s_pending_book; // 延迟建屏期间仅保留所选书的路径

static void OnTabClicked(lv_event_t* event) {
    if (UiInputNavigationBlocked() || ScreenKeyboardDismiss() || UiModal::HandleInput(UiModalInput::Home)) {
        return;
    }
    auto* button = lv_event_get_current_target_obj(event);
    if (lv_obj_has_state(button, LV_STATE_CHECKED)) {
        ScreenCommon_CancelPendingNavigation();
        return;
    }
    const auto index = reinterpret_cast<intptr_t>(lv_event_get_user_data(event));
    if (auto factory = kTabs[index].factory) {
        ScreenNavigateTab(factory);
    } else {
        ScreenRequestHome();
    }
}

static lv_obj_t* CreateSelectedBook() {
    std::string path;
    path.swap(s_pending_book);
    return BookScreen::CreateRecent(path);
}

void ReadingCreateNavigation(lv_obj_t* screen, ReadingTab selected) {
    ScreenSetActiveTab(kTabs[static_cast<int>(selected)].factory);
    constexpr int count = sizeof(kTabs) / sizeof(kTabs[0]);
    constexpr int slot_width = kScreenListContentWidth / count;
    constexpr int inset = ReadingX(6);
    auto* bar = lv_obj_create(screen);
    lv_obj_remove_style_all(bar);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_FLOATING);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(bar, kScreenListContentWidth, ReadingY(79));
    lv_obj_align(bar, LV_ALIGN_BOTTOM_LEFT, kScreenListSideInset, -ReadingY(26));
    ReadingSetSurface(bar);
    lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
    EpdSetContentRole(bar, EpdContentRole::UiAntialias);

    for (int i = 0; i < count; ++i) {
        const bool active = static_cast<ReadingTab>(i) == selected;
        auto* button = lv_obj_create(bar);
        lv_obj_remove_style_all(button);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(button, slot_width - 2 * inset, ReadingY(66));
        lv_obj_align(button, LV_ALIGN_LEFT_MID, i * slot_width + inset, 0);
        lv_obj_set_ext_click_area(button, inset);
        if (active) {
            lv_obj_add_state(button, LV_STATE_CHECKED);
            lv_obj_set_style_bg_color(button, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
        }
        auto* icon = ReadingImage(button, *kTabs[i].icon);
        lv_obj_set_style_image_recolor(icon, active ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_center(icon);
        HapticAttachClick(button);
        lv_obj_add_event_cb(button, OnTabClicked, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
    }
}

void ReadingSetupPager(lv_obj_t* label, lv_obj_t* actions, lv_event_cb_t on_page) {
    auto* footer = lv_obj_get_parent(label);
    EpdSetContentRole(footer, EpdContentRole::UiMonochrome);
    // 管理栏独占上行，显隐时保持页码、箭头和封面的位置不变。
    lv_obj_align(actions, LV_ALIGN_TOP_MID, 0, 0);
    constexpr int pager_y = kReadingListFooterHeight / 2 - kReadingPagerHeight / 2;
    lv_obj_align(label, LV_ALIGN_CENTER, 0, pager_y);

    constexpr int width = UiSx(32);
    constexpr int step = UiSx(34);
    constexpr int right = kScreenListContentWidth - width;
    constexpr int offsets[] = {0, step, right - step, right};
    const lv_image_dsc_t* arrows[] = {&kReadingFirst, &kReadingPrev, &kReadingNext, &kReadingLast};
    // 前四个子控件的索引与翻页动作对应。
    for (int i = 0; i < kPageActionCount; ++i) {
        auto* button = lv_obj_create(footer);
        lv_obj_remove_style_all(button);
        lv_obj_move_to_index(button, i);
        lv_obj_set_size(button, width, kReadingPagerHeight);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(button, LV_ALIGN_LEFT_MID, offsets[i], pager_y);
        HapticAttachClick(button);
        lv_obj_add_event_cb(button, on_page, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_center(ReadingImage(button, *arrows[i]));
    }
    ReadingUpdatePager(label, 0, 1, true);
}

void ReadingUpdatePager(lv_obj_t* label, int index, int pages, bool counted) {
    char text[32];
    if (counted) {
        std::snprintf(text, sizeof(text), "%02d/%02d", index + 1, pages);
    } else {
        std::snprintf(text, sizeof(text), "%02d/…", index + 1);
    }
    if (std::strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
    auto* footer = lv_obj_get_parent(label);
    lv_obj_set_state(lv_obj_get_child(footer, kPageFirst), LV_STATE_DISABLED, index == 0);
    lv_obj_set_state(lv_obj_get_child(footer, kPagePrevious), LV_STATE_DISABLED, index == 0);
    lv_obj_set_state(lv_obj_get_child(footer, kPageNext), LV_STATE_DISABLED, index + 1 >= pages);
    lv_obj_set_state(lv_obj_get_child(footer, kPageLast), LV_STATE_DISABLED, !counted || index + 1 >= pages);
}

int ReadingPageDelta(lv_event_t* event, int index, int pages) {
    switch (reinterpret_cast<intptr_t>(lv_event_get_user_data(event))) {
        case kPageFirst:
            return -index;
        case kPagePrevious:
            return -1;
        case kPageNext:
            return 1;
        case kPageLast:
            return pages - 1 - index;
        default:
            return 0;
    }
}

void ReadingOpenRecent(const std::string& path) try {
    s_pending_book = path;
    ScreenNavigateTo(CreateSelectedBook);
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=open_recent stage=copy_path result=no_memory");
}

void ReadingOpenShelf() {
    ScreenNavigateTab(BookScreen::Create);
}
