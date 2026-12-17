#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <esp_log.h>
#include <lvgl.h>
#include "ui/apps/wallpaper/wallpaper_multi.h"
#include "assets/lang_config.h"
#include "ui/apps/wallpaper/preview/wallpaper_preview.h"
#include "ui/apps/wallpaper/wallpaper_list.h"
#include "ui/apps/wallpaper/wallpaper_screen_priv.h"
#include "ui/apps/wallpaper/wallpaper_ui_helpers.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"

bool WpItemSelected(int idx) {
    const auto& list = Wallpaper_State().list;
    if (idx < 0 || idx >= static_cast<int>(list.files.size())) {
        return false;
    }
    return std::find(list.selected.begin(), list.selected.end(), list.files[idx].name) != list.selected.end();
}

static void ToggleWpItemSelected(int idx) try {
    auto& list = Wallpaper_State().list;
    if (list.loading || idx < 0 || idx >= static_cast<int>(list.files.size())) {
        return;
    }
    const auto found = std::find(list.selected.begin(), list.selected.end(), list.files[idx].name);
    if (found == list.selected.end()) {
        list.selected.emplace_back(list.files[idx].name);
    } else {
        list.selected.erase(found);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "wallpaper selection allocation failed; selection unchanged");
}

static void RefreshWallpaperTitle() {
    const auto& state = Wallpaper_State();
    if (!state.ui.status_label) {
        return;
    }
    char selected[32];
    const char* text = LangString_HOME_APP_WALLPAPER;
    if (state.list.multi) {
        std::snprintf(selected, sizeof(selected), LangString_WALLPAPER_SELECTED_FMT,
                      static_cast<int>(state.list.selected.size()));
        text = selected;
    }
    if (std::strcmp(lv_label_get_text(state.ui.status_label), text) != 0) {
        lv_label_set_text(state.ui.status_label, text);
    }
}

void RefreshWpFooterMode() {
    const auto& state = Wallpaper_State();
    const auto& ui = state.ui;
    if (!ui.footer) {
        return;
    }
    lv_obj_set_flag(ui.footer, LV_OBJ_FLAG_HIDDEN, state.mode != UiMode::kList);
    if (state.mode != UiMode::kList) {
        return;
    }
    const bool multi = state.list.multi;
    RefreshWallpaperTitle();
    lv_obj_set_flag(ui.multi_bar, LV_OBJ_FLAG_HIDDEN, !multi);
    if (ui.manage_button) {
        lv_obj_set_state(ui.manage_button, LV_STATE_CHECKED, multi);
        return;
    }
    lv_obj_align(ui.multi_bar, LV_ALIGN_CENTER, 0, multi ? -3 : 0);
    lv_obj_set_width(ui.page_lbl, multi ? LV_SIZE_CONTENT : LV_HOR_RES - 16);
    lv_obj_set_style_text_align(ui.page_lbl, multi ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(ui.page_lbl, multi ? LV_ALIGN_RIGHT_MID : LV_ALIGN_CENTER, multi ? -10 : 0, 0);
    if (multi) {
        lv_obj_move_foreground(ui.page_lbl);
    }
}

static void ExitWpMultiMode() {
    auto& state = Wallpaper_State();
    ScreenPaintCoalesceReset(&state.wp_check_paint);
    state.list.multi = false;
    state.list.selected.clear();
    RefreshWpFooterMode();
    RefreshWallpaperOverlays();
}

static void EnterWpMultiModeSelect(int idx) {
    auto& list = Wallpaper_State().list;
    list.multi = true;
    list.selected.clear();
    ToggleWpItemSelected(idx);
    RefreshWpFooterMode();
    RefreshWallpaperOverlays();
}

static void PatchWpVisibleCheckMarks() {
    if (!Wallpaper_State().list.multi) {
        return;
    }
    RefreshWallpaperOverlays();
    RefreshWallpaperTitle();
}

static void RequestWpCheckMarksPaint() {
    auto& paint = Wallpaper_State().wp_check_paint;
    if (!paint.paint) {
        paint.paint = PatchWpVisibleCheckMarks;
    }
    ScreenPaintCoalesceRequestDebounced(&paint, kWpCheckPaintDebounceUs);
}

void OnWpMultiCancel(lv_event_t* /*e*/) {
    Wallpaper_CancelRequest();
    ExitWpMultiMode();
}

void OnWpMultiSelectAll(lv_event_t* /*e*/) {
    if (!Wallpaper_State().list.multi || Wallpaper_State().list.files.empty() ||
        Wallpaper_OperationPending(WallpaperOperation::Delete)) {
        return;
    }

    if (Wallpaper_State().list.loading) {
        return;
    }
    const int n = static_cast<int>(Wallpaper_State().list.files.size());
    bool clear = n > 0;
    for (int i = 0; i < n; ++i) {
        clear = clear && WpItemSelected(i);
    }
    for (int i = 0; i < n; ++i) {
        if (WpItemSelected(i) == clear) {
            ToggleWpItemSelected(i);
        }
    }
    RequestWpCheckMarksPaint();
}

static void ApplyBatchDeleteResult(const WallpaperResult& result) {
    if (!Wallpaper_RequestCurrent()) {
        return;
    }
    if (result.failed) {
        ScreenShowToast(LangString_WALLPAPER_DELETE_FAIL);
    }
    DetachRasterUsers();
    RefreshActiveName();
    CollectWallpapers();
    Wallpaper_ClampListPage();
    ExitWpMultiMode();
    RebuildListPage();
}

static void DeleteSelectedWallpapers() {
    auto& state = Wallpaper_State();
    if (!state.list.multi || state.list.selected.empty() || state.workers.load_busy.load() ||
        WallpaperIsBusy() || state.request) {
        return;
    }
    bool accepted = false;
    try {
        accepted = Wallpaper_TrackRequest(WallpaperDelete(state.list.selected, true), ApplyBatchDeleteResult);
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=delete_batch stage=allocate result=no_memory");
    }
    if (!accepted) {
        ScreenShowToast(LangString_WALLPAPER_DELETE_START_FAIL);
    }
}

void OnWpMultiRemove(lv_event_t* /*e*/) {
    auto& state = Wallpaper_State();
    if (state.list.multi && !state.list.selected.empty() && !WallpaperIsBusy() && !state.request) {
        ScreenConfirmDelete(state.ui.screen, DeleteSelectedWallpapers);
    }
}

void Wallpaper_OnBlankLongPressed(lv_event_t* /*e*/) {
    if (Wallpaper_State().list.loading || Wallpaper_State().list.failed || Wallpaper_State().list.files.empty()) {
        return;
    }
    if (Wallpaper_State().mode != UiMode::kList || Wallpaper_OperationPending(WallpaperOperation::Delete)) {
        return;
    }
    if (Wallpaper_State().list.multi) {
        return;
    }
    EnterWpMultiModeSelect(-1);
}

void Wallpaper_OnRowLongPressed(lv_event_t* e) {
    if (Wallpaper_State().list.loading) {
        return;
    }
    if (Wallpaper_State().mode != UiMode::kList || Wallpaper_OperationPending(WallpaperOperation::Delete)) {
        return;
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (index < 0 || index >= static_cast<int>(Wallpaper_State().list.files.size())) {
        return;
    }
    if (!Wallpaper_State().list.multi) {
        EnterWpMultiModeSelect(index);
        return;
    }
    ToggleWpItemSelected(index);
    RequestWpCheckMarksPaint();
}

void Wallpaper_OnRowClicked(lv_event_t* e) {
    if (Wallpaper_State().list.loading || Wallpaper_OperationPending(WallpaperOperation::Delete)) {
        return;
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (Wallpaper_State().list.multi) {
        ToggleWpItemSelected(index);
        RequestWpCheckMarksPaint();
        return;
    }
    OpenPreview(index);
}
