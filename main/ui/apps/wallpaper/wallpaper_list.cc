#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <esp_log.h>
#include <esp_timer.h>
#include <lvgl.h>
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "assets/lang_reading.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "boards/common/storage/sd_access.h"
#include "boards/common/storage/sd_directory_page.h"
#include "infra/storage/sd_paths.h"
#include "infra/diagnostics/firmware_memory.h"
#include "business/cloud/wallpaper_cloud_library.h"
#include "business/reader/book_reader_prefs.h"
#include "business/reader/list_thumbnail_cache.h"
#include "business/reader/reader.h"
#include "business/wallpaper/wallpaper_active.h"
#include "ui/apps/wallpaper/wallpaper_list.h"
#include "ui/apps/wallpaper/wallpaper_multi.h"
#include "ui/apps/wallpaper/wallpaper_screen_priv.h"
#include "ui/apps/wallpaper/wallpaper_ui_helpers.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/storage_error_text.h"
#include "ui/common/widgets/reading_assets.h"
#include "ui/home/reading/reading_nav.h"

static SdDirectoryPage s_wallpaper_directory;
static lv_timer_t* s_wallpaper_directory_timer = nullptr;
static std::string s_requested_dir;
static int s_requested_page = -1;
static std::atomic<int> s_thumb_width{0}, s_thumb_height{0};

static bool RefreshWallpaperPageNumber() {
    const auto& state = Wallpaper_State();
    const auto& ui = state.ui;
    const auto& list = state.list;
    if (!ui.page_lbl) {
        return false;
    }
    const bool available = state.sd_ready && !list.failed;
    const int page = available ? list.list_page + 1 : 1;
    const bool counted = !available || s_wallpaper_directory.Counted();
    const int count = available ? Wallpaper_ListPageCount() : 1;
    if (ui.manage_button) {
        ReadingUpdatePager(ui.page_lbl, page - 1, count, counted);
        return counted;
    }
    char label[32];
    if (counted) {
        std::snprintf(label, sizeof(label), "%d/%d", page, count);
    } else {
        std::snprintf(label, sizeof(label), "%d/…", page);
    }
    if (std::strcmp(lv_label_get_text(ui.page_lbl), label) != 0) {
        lv_label_set_text(ui.page_lbl, label);
    }
    return counted;
}

static bool WallpaperDirectoryFilter(const char* name, bool directory) {
    const char* relative = name + std::strlen(SD_PATH_WALLPAPER) + 1;
    return !directory && SdIsValidFileName(relative) && IsListableFile(relative);
}

static void WallpaperDirectoryMetadata(SdDirectoryPage::Entry& entry) {
    std::string name, original = entry.path.substr(entry.path.find_last_of('/') + 1);
    ReadWallpaperMeta(entry.path.c_str(), name, original);
    entry.title = FormatWallpaperItemTitle(name, original);
    const int width = s_thumb_width.load(), height = s_thumb_height.load();
    if (!entry.prefetch || width <= 0 || height <= 0 || s_wallpaper_directory.Cancelled()) {
        return;
    }
    FirmwarePrefetchScope prefetch(size_t(width) * height * 2 + 256 * 1024);
    if (!prefetch.Valid()) {
        return;
    }
    RasterImage image;
    if (GetListThumbnail(entry.path.c_str(), width, height, entry.bytes, entry.mtime, image)) {
        return;
    }
    auto cancelled = [](void*) { return s_wallpaper_directory.Cancelled(); };
    if (DecodeImageFileToL8(entry.path.c_str(), width, height, image, cancelled, nullptr) && !cancelled(nullptr) &&
        prefetch.Valid()) {
        CacheListThumbnail(entry.path.c_str(), width, height, entry.bytes, entry.mtime, image);
    }
}

static void WallpaperDirectoryTick(lv_timer_t*) {
    auto& st = Wallpaper_State();
    if (!st.screen_alive || SdAccessIsQuiescing()) {
        CancelWallpaperDirectory();
        return;
    }
    SdDirectoryPage::Result result;
    const bool received = s_wallpaper_directory.Poll(result);
    if (!received && st.list.loading && !st.list.loading_shown &&
        esp_timer_get_time() - st.list.requested_us >= 180000) {
        st.list.loading_shown = true;
        RebuildListPage();
    }
    if (received) {
        if (result.page != st.list.list_page) {
            return;
        }
        CancelThumbFill();
        DetachRasterUsers();
        st.list.files.clear();
        st.list.thumbs.clear();
        for (const auto& item : result.entries) {
            if (item.path.size() >= sizeof(FileEntry::path)) {
                continue;
            }
            FileEntry entry;
            const std::string relative = item.path.substr(std::strlen(SD_PATH_WALLPAPER) + 1);
            if (relative.size() >= sizeof(entry.name)) {
                continue;
            }
            std::snprintf(entry.name, sizeof(entry.name), "%s", relative.c_str());
            std::snprintf(entry.path, sizeof(entry.path), "%s", item.path.c_str());
            const std::string& title = item.title;
            const size_t length = SdUtf8PrefixLength(title.c_str(), sizeof(entry.title) - 1);
            std::memcpy(entry.title, title.c_str(), length);
            entry.title[length] = '\0';
            entry.size_bytes = item.bytes;
            entry.mtime = item.mtime;
            st.list.files.push_back(entry);
        }
        st.list.thumbs.resize(st.list.files.size());
        st.list.loading = false;
        st.list.failed = !result.ok;
        st.list.error = result.error;
        st.list.loaded_page = result.page;
        RebuildListPage();
        if (!result.ok) {
            CancelWallpaperDirectory();
            return;
        }
    }
    // 停止轮询与页码显示采用同一次计数快照，避免计数刚好完成时仍显示省略号。
    if (!st.list.loading && st.mode == UiMode::kList && RefreshWallpaperPageNumber()) {
        lv_timer_del(s_wallpaper_directory_timer);
        s_wallpaper_directory_timer = nullptr;
    }
}

static void RequestWallpaperDirectory(bool refresh) {
    auto& st = Wallpaper_State();
    s_requested_dir = SD_PATH_WALLPAPER;
    s_requested_page = st.list.list_page;
    st.list.loading_shown = false;
    st.list.requested_us = esp_timer_get_time();
    s_thumb_width.store(FrameInner(st.list.grid_cell_w, kGridFrameBorder));
    s_thumb_height.store(FrameInner(st.list.grid_cover_h, kGridFrameBorder));
    st.list.loading = true;
    st.list.failed = false;
    st.list.loaded_page = -1;
    if (st.mode == UiMode::kList) {
        st.lifecycle.CancelDetails();
    }
    CancelThumbFill();
    s_wallpaper_directory.Request({s_requested_dir}, WallpaperDirectoryFilter, s_requested_page, st.list.list_per_page,
                                  refresh, WallpaperDirectoryMetadata);
    if (!s_wallpaper_directory_timer) {
        s_wallpaper_directory_timer = lv_timer_create(WallpaperDirectoryTick, 100, nullptr);
    }
    if (!s_wallpaper_directory_timer) {
        st.list.loading = false;
        st.list.failed = true;
        ESP_LOGE(TAG, "wallpaper directory timer creation failed");
    }
}

static lv_obj_t* FindCell(int index) {
    const auto& ui = Wallpaper_State().ui;
    if (!ui.list_host || ui.list_empty || index < 0 || !lv_obj_is_valid(ui.list_host)) {
        return nullptr;
    }
    // 每页网格严格按当前目录页的文件顺序创建，提示文字不属于网格。
    return lv_obj_get_child(ui.list_host, index);
}

static void StripCellThumb(lv_obj_t* cell) {
    uint32_t i = 0;
    while (i < lv_obj_get_child_count(cell)) {
        lv_obj_t* child = lv_obj_get_child(cell, i);
        if (child != nullptr &&
            (lv_obj_check_type(child, &lv_image_class) || lv_obj_check_type(child, &lv_label_class))) {
            lv_obj_delete(child);
            continue;
        }
        ++i;
    }
}

static void ShowCellStatus(lv_obj_t* cell, const char* text) {
    lv_obj_t* lbl = lv_label_create(cell);
    lv_label_set_text(lbl, text);
    // 布局前单元格尺寸尚未确定，使用网格宽度计算可用区域，避免负宽裁切。
    lv_obj_set_width(lbl, FrameInner(Wallpaper_State().list.grid_cell_w, kGridFrameBorder));
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(lbl, Wallpaper_UiFont(), 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(lbl);
    lv_obj_move_to_index(lbl, 0);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
}

static void PaintWallpaperList() {
    RebuildListPage();
    Wallpaper_RequestPageRefresh();
}

static lv_obj_t* CreateWallpaperTips(lv_obj_t* cell, int index) {
    const auto& state = Wallpaper_State();
    const char* name = state.list.files[index].name;
    const bool shutdown = state.shutdown_name == name;
    const bool standby = state.standby_name == name;
    const bool reading = state.reading_name == name;
    if (!shutdown && !standby && !reading) {
        return nullptr;
    }
    auto* tips = lv_obj_create(cell);
    lv_obj_remove_style_all(tips);
    lv_obj_set_size(tips, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(tips, LV_ALIGN_TOP_RIGHT, -4, 4);
    lv_obj_set_flex_flow(tips, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tips, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(tips, 4, 0);
    lv_obj_clear_flag(tips, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(tips);
    if (shutdown) {
        DrawPowerTipIcon(tips);
    }
    if (standby) {
        DrawMoonTipIcon(tips);
    }
    if (reading) {
        DrawBookTipIcon(tips);
    }
    return tips;
}

static void UpdateWallpaperCell(lv_obj_t* cell, int index, bool refresh_tips) {
    const auto& state = Wallpaper_State();
    const bool multi = state.list.multi;
    auto* check = static_cast<lv_obj_t*>(lv_obj_get_user_data(cell));
    if (!refresh_tips && multi == (check != nullptr)) {
        if (check) {
            ScreenSetSelectionCheckMark(check, Wallpaper_UiFont(), WpItemSelected(index));
        }
        return;
    }

    // 缩略图和加载提示会异步替换，仅查找与勾选框同级的角标容器。
    auto* tips = lv_obj_get_child_by_type(cell, 0, &lv_obj_class);
    if (check && tips == check) {
        tips = lv_obj_get_child_by_type(cell, 1, &lv_obj_class);
    }
    if (refresh_tips) {
        if (tips) {
            lv_obj_delete(tips);
        }
        tips = CreateWallpaperTips(cell, index);
    }
    if (tips) {
        lv_obj_set_flag(tips, LV_OBJ_FLAG_HIDDEN, multi);
    }
    if (multi && !check) {
        check = ScreenCreateSelectionCheckbox(cell, kWpCheckSize, Wallpaper_UiFont(), WpItemSelected(index));
        lv_obj_set_style_border_width(check, kGridFrameBorder, 0);
        if (state.ui.manage_button) {
            lv_obj_set_style_radius(check, LV_RADIUS_CIRCLE, 0);
        }
        lv_obj_align(check, LV_ALIGN_TOP_RIGHT, -4, 4);
        lv_obj_set_user_data(cell, check);
    } else if (!multi && check) {
        lv_obj_set_user_data(cell, nullptr);
        lv_obj_delete(check);
    }
}

void RefreshWallpaperOverlays(bool refresh_tips) {
    const auto& state = Wallpaper_State();
    if (!state.screen_alive || state.mode != UiMode::kList) {
        return;
    }
    for (int i = 0; i < static_cast<int>(state.list.files.size()); ++i) {
        auto* cell = FindCell(i);
        if (!cell) {
            break;
        }
        UpdateWallpaperCell(cell, i, refresh_tips);
    }
}

void RefreshActiveName() {
    auto& state = Wallpaper_State();
    auto shutdown = Wallpaper_GetActiveFilename();
    auto standby = Wallpaper_GetStandbyFilename();
    std::string reading;
    try {
        // 切回纯色阅读背景时仍会保留上次选择的壁纸文件名。
        if (BookReaderPrefsBackground() == 3) {
            reading = Wallpaper_GetReadingFilename();
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGW(TAG, "reading wallpaper selection lookup failed: no memory");
    }
    if (state.shutdown_name != shutdown || state.standby_name != standby || state.reading_name != reading) {
        state.shutdown_name = std::move(shutdown);
        state.standby_name = std::move(standby);
        state.reading_name = std::move(reading);
        RefreshWallpaperOverlays(true);
    }
}

void OnActiveHydrated(void* /*user*/) {
    const auto& state = Wallpaper_State();
    if (!state.screen_alive) {
        return;
    }
    RefreshActiveName();
    if (state.mode == UiMode::kPreview) {
        UpdateEnableButtonUi();
    }
}

void CollectWallpapers() {
    ClearListThumbnailCache();
    Wallpaper_State().list.list_page = 0;
    RequestWallpaperDirectory(true);
}

void CancelWallpaperDirectory() {
    s_wallpaper_directory.Cancel();
    ClearListThumbnailCache();
    if (s_wallpaper_directory_timer) {
        lv_timer_del(s_wallpaper_directory_timer);
    }
    s_wallpaper_directory_timer = nullptr;
    s_requested_page = -1;
}

int Wallpaper_ListPageCount() {
    return s_wallpaper_directory.Pages();
}

void Wallpaper_ClampListPage() {
    const int pages = Wallpaper_ListPageCount();
    if (Wallpaper_State().list.list_page < 0) {
        Wallpaper_State().list.list_page = 0;
    }
    if (Wallpaper_State().list.list_page >= pages) {
        Wallpaper_State().list.list_page = pages - 1;
    }
}

// 先移除还在引用 RasterImage 的 lv_image，再释放像素缓冲。
void DetachRasterUsers() {
    if (Wallpaper_State().ui.preview_img != nullptr) {
        lv_image_set_src(Wallpaper_State().ui.preview_img, nullptr);
        lv_obj_add_flag(Wallpaper_State().ui.preview_img, LV_OBJ_FLAG_HIDDEN);
    }
    if (Wallpaper_State().ui.list_host != nullptr) {
        lv_obj_clean(Wallpaper_State().ui.list_host);
        Wallpaper_State().ui.list_empty = nullptr;
    }
}

static void CreateGridCell(lv_obj_t* parent, int index, lv_coord_t cell_w, lv_coord_t cover_h) {
    lv_obj_t* cell = lv_obj_create(parent);
    lv_obj_remove_style_all(cell);
    lv_obj_set_size(cell, cell_w, cover_h);
    lv_obj_set_style_radius(cell, Wallpaper_State().ui.manage_button ? ReadingX(10) : kCoverRadius, 0);
    lv_obj_set_style_border_width(cell, kGridFrameBorder, 0);
    lv_obj_set_style_border_color(cell, UiColorForeground(), 0);
    lv_obj_set_style_pad_all(cell, kGridFrameBorder, 0);
    lv_obj_set_style_bg_color(cell, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
    lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_DisableScroll(cell);
    HapticAttachClick(cell);
    lv_obj_add_event_cb(cell, Wallpaper_OnRowClicked, LV_EVENT_SHORT_CLICKED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    lv_obj_add_event_cb(cell, Wallpaper_OnRowLongPressed, LV_EVENT_LONG_PRESSED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(index)));

    PaintCellThumb(index);
    UpdateWallpaperCell(cell, index, true);
}

void PaintCellThumb(int index, bool details) {
    lv_obj_t* cell = FindCell(index);
    if (!cell) {
        return;
    }
    StripCellThumb(cell);
    if (index >= static_cast<int>(Wallpaper_State().list.thumbs.size())) {
        ShowCellStatus(cell, LangString_WALLPAPER_LOADING);
        return;
    }
    RasterImage* img = Wallpaper_State().list.thumbs[static_cast<size_t>(index)].get();
    if (img == nullptr) {
        const auto error = Wallpaper_State().list.files[static_cast<size_t>(index)].thumb_error;
        if (error == ImageDecodeError::kNone) {
            ShowCellStatus(cell, LangString_WALLPAPER_LOADING);
        } else {
            char message[80] = {};
            Wallpaper_FormatDecodeFailure(message, sizeof(message), error,
                                          Wallpaper_State().list.files[static_cast<size_t>(index)].thumb_storage_error);
            ShowCellStatus(cell, message);
        }
        return;
    }
    if (img->empty()) {
        char message[80] = {};
        Wallpaper_FormatDecodeFailure(message, sizeof(message),
                                      Wallpaper_State().list.files[static_cast<size_t>(index)].thumb_error,
                                      Wallpaper_State().list.files[static_cast<size_t>(index)].thumb_storage_error);
        ShowCellStatus(cell, message);
        return;
    }
    img->BindDsc();
    lv_obj_t* thumb = lv_image_create(cell);
    lv_image_set_src(thumb, &img->dsc);
    EpdSetContentRole(thumb, EpdContentRole::WallpaperThumbnail);
    lv_obj_set_size(thumb, img->width, img->height);
    lv_obj_center(thumb);
    lv_obj_move_to_index(thumb, 0);
    lv_obj_clear_flag(thumb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_clip_corner(cell, true, 0);
    if (details) {
        UiPageLifecycle::MarkDetails(thumb);
    }
}

void RebuildListPage() {
    auto& state = Wallpaper_State();
    if (state.sd_ready && (s_requested_dir != SD_PATH_WALLPAPER || s_requested_page != state.list.list_page)) {
        RequestWallpaperDirectory(false);
    }
    if (!Wallpaper_State().screen_alive || Wallpaper_State().ui.list_host == nullptr) {
        return;
    }
    if (state.list.loading && !state.list.files.empty() && esp_timer_get_time() - state.list.requested_us < 180000) {
        return;
    }
    lv_obj_clean(Wallpaper_State().ui.list_host);
    Wallpaper_State().ui.list_empty = nullptr;
    Wallpaper_DisableScroll(Wallpaper_State().ui.list_host);
    RefreshWallpaperPageNumber();

    if (!Wallpaper_State().sd_ready) {
        Wallpaper_ShowMessage(Wallpaper_State().ui.list_host, StorageErrorText(Wallpaper_State().storage_error));
        CancelThumbFill();
        return;
    }
    if (Wallpaper_State().list.loading || Wallpaper_State().list.failed) {
        Wallpaper_ShowMessage(Wallpaper_State().ui.list_host, Wallpaper_State().list.loading
                                                                  ? LangString_BOOK_LOADING
                                                                  : StorageErrorText(Wallpaper_State().list.error));
        return;
    }
    if (Wallpaper_State().list.files.empty()) {
        char tip[96];
        std::snprintf(tip, sizeof(tip), LangString_WALLPAPER_EMPTY_FMT, SdUserPath(SD_PATH_WALLPAPER));
        Wallpaper_ShowMessage(Wallpaper_State().ui.list_host, tip);
        CancelThumbFill();
        return;
    }

    lv_obj_set_style_layout(Wallpaper_State().ui.list_host, LV_LAYOUT_FLEX, 0);
    Wallpaper_ClampListPage();

    // 仅保留当前页及相邻页缩略图，缓存占用不随壁纸数量增长。
    const lv_coord_t cell_w = Wallpaper_State().list.grid_cell_w;
    const lv_coord_t cover_h = Wallpaper_State().list.grid_cover_h;
    const int start = 0;
    const int end =
        std::min(start + Wallpaper_State().list.list_per_page, static_cast<int>(Wallpaper_State().list.files.size()));
    const int cache_start = std::max(0, start - Wallpaper_State().list.list_per_page);
    const int cache_end = end + Wallpaper_State().list.list_per_page;
    for (size_t i = 0; i < Wallpaper_State().list.thumbs.size(); ++i) {
        if (static_cast<int>(i) < cache_start || static_cast<int>(i) >= cache_end) {
            Wallpaper_State().list.thumbs[i].reset();
        }
    }
    for (int i = start; i < end; ++i) {
        CreateGridCell(Wallpaper_State().ui.list_host, i, cell_w, cover_h);
    }
    if (state.mode == UiMode::kList && std::any_of(state.list.thumbs.begin(), state.list.thumbs.end(),
                                                 [](const auto& thumb) { return !thumb; })) {
        state.lifecycle.DeferDetails(ScheduleThumbFill);
    }
}

void RequestWallpaperListRebuild() {
    if (Wallpaper_State().wallpaper_paint.paint == nullptr) {
        Wallpaper_State().wallpaper_paint.paint = PaintWallpaperList;
    }
    ScreenPaintCoalesceRequest(&Wallpaper_State().wallpaper_paint);
}

void Wallpaper_RequestPageRefresh() {
    EpdCancelPageTurn();
    EpdRequestScreenChange();
    if (Wallpaper_State().ui.screen != nullptr) {
        if (Wallpaper_State().ui.screen == lv_screen_active()) {
            EpdRequestContentChange();
        }
        lv_obj_invalidate(Wallpaper_State().ui.screen);
    }
}

static void OnWallpaperBack(lv_event_t* event) {
    if (Wallpaper_State().list.multi) {
        OnWpMultiCancel(event);
    } else if (!Wallpaper_ReturnToReading(true)) {
        ScreenNavigateBack();
    }
}

static void OnWallpaperManage(lv_event_t* event) {
    if (Wallpaper_State().list.multi) {
        OnWpMultiCancel(event);
    } else {
        Wallpaper_OnBlankLongPressed(event);
    }
}

static void BuildWallpaperHeader(lv_obj_t* parent) {
    auto& ui = Wallpaper_State().ui;
    const auto* font = UiFont(UiFontRole::Caption);
    auto* header = ScreenCreatePageHeader(parent, 0);
    auto* back = ScreenCreateBackButton(header, OnWallpaperBack);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, kScreenListSideInset, 0);

    const int action_text = ScreenMeasureTextWidth(font, LangString_READING_MANAGE);
    const int manage_width = std::max<int>(ReadingX(85), ReadingX(24) + action_text);
    auto* manage = lv_button_create(header);
    lv_obj_remove_style_all(manage);
    lv_obj_set_size(manage, manage_width, UiSy(32));
    lv_obj_align(manage, LV_ALIGN_RIGHT_MID, -kScreenListSideInset, 0);
    Wallpaper_DisableScroll(manage);
    HapticAttachClick(manage);
    lv_obj_add_event_cb(manage, OnWallpaperManage, LV_EVENT_CLICKED, nullptr);
    lv_obj_set_style_radius(manage, LV_RADIUS_CIRCLE, 0);
    ReadingSetSurface(manage);
    lv_obj_set_style_bg_image_src(manage, nullptr, LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(manage, UiColorForeground(), LV_STATE_CHECKED);
    lv_obj_set_style_text_color(manage, UiColorBackground(), LV_STATE_CHECKED);
    EpdSetContentRole(manage, EpdContentRole::UiAntialias);
    ui.manage_button = manage;
    auto* manage_label = lv_label_create(manage);
    Wallpaper_DisableScroll(manage_label);
    lv_label_set_text(manage_label, LangString_READING_MANAGE);
    lv_obj_set_style_text_font(manage_label, font, 0);
    lv_obj_center(manage_label);

    ui.status_label = ScreenCreatePageTitle(header, LangString_HOME_APP_WALLPAPER,
                                             kScreenListSideInset + manage_width + UiSx(4));
}

static void OnWallpaperPage(lv_event_t* event) {
    const auto& list = Wallpaper_State().list;
    if (!list.loading && !list.failed && !Wallpaper_OperationPending(WallpaperOperation::Delete)) {
        WallpaperPageRepeatStep(ReadingPageDelta(event, list.list_page, Wallpaper_ListPageCount()));
    }
}

static void BuildWallpaperFooter(lv_obj_t* scr, bool reading) {
    auto& ui = Wallpaper_State().ui;
    auto* foot = lv_obj_create(scr);
    lv_obj_remove_style_all(foot);
    lv_obj_set_size(foot, reading ? kScreenListContentWidth : LV_HOR_RES, reading ? kReadingListFooterHeight : kFooterH);
    lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, 0);
    Wallpaper_DisableScroll(foot);
    lv_obj_clear_flag(foot, LV_OBJ_FLAG_CLICKABLE);
    ui.footer = foot;

    const auto* font = reading ? UiFont(UiFontRole::Caption) : Wallpaper_UiFont();
    ui.page_lbl = lv_label_create(foot);
    Wallpaper_DisableScroll(ui.page_lbl);
    lv_obj_set_style_text_align(ui.page_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(ui.page_lbl, font, 0);
    lv_obj_set_style_text_color(ui.page_lbl, UiColorForeground(), 0);
    lv_label_set_text(ui.page_lbl, "");
    lv_obj_center(ui.page_lbl);
    ui.multi_bar = ScreenCreateMultiSelectBar(foot, font, OnWpMultiCancel, OnWpMultiSelectAll, OnWpMultiRemove);
    if (reading) {
        ReadingSetupPager(ui.page_lbl, ui.multi_bar, OnWallpaperPage);
    }
}

void BuildListBody(lv_obj_t* scr, lv_coord_t status_h) {
    auto& list = Wallpaper_State().list;
    const bool reading = UiThemeIsReading();
    list.body_h = LV_VER_RES - status_h - (reading ? 0 : kFooterH);
    const int body_h = list.body_h - (reading ? kReadingListFooterHeight : 0);
    const int top = reading ? kScreenListContentTop : kPad;
    const int width = reading ? kScreenListContentWidth : Wallpaper_ContentWidth();
    const int height = body_h - top - (reading ? 0 : kPad);
    const int min_gap = reading ? ReadingX(39) : kGridColGap;
    list.grid_cell_w = (width - min_gap * (kGridCols - 1)) / kGridCols;
    const int gap = reading ? (width - kGridCols * list.grid_cell_w) / (kGridCols - 1) : kGridColGap;
    list.grid_cover_h = std::max<int>(72, (height - kGridRowGap * (kGridRows - 1)) / kGridRows);

    lv_obj_t* list_body = lv_obj_create(scr);
    lv_obj_remove_style_all(list_body);
    lv_obj_set_size(list_body, LV_HOR_RES, body_h);
    lv_obj_align(list_body, LV_ALIGN_TOP_MID, 0, status_h);
    Wallpaper_DisableScroll(list_body);
    lv_obj_add_flag(list_body, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(list_body, Wallpaper_OnBlankLongPressed, LV_EVENT_LONG_PRESSED, nullptr);
    Wallpaper_State().ui.list_body = list_body;
    if (reading) {
        BuildWallpaperHeader(list_body);
    }

    lv_obj_t* list_host = lv_obj_create(list_body);
    lv_obj_remove_style_all(list_host);
    lv_obj_set_size(list_host, width, height);
    lv_obj_align(list_host, LV_ALIGN_TOP_MID, 0, top);
    lv_obj_set_flex_flow(list_host, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(list_host, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(list_host, kGridRowGap, 0);
    lv_obj_set_style_pad_column(list_host, gap, 0);
    Wallpaper_DisableScroll(list_host);
    lv_obj_clear_flag(list_host, LV_OBJ_FLAG_CLICKABLE);
    Wallpaper_State().ui.list_host = list_host;
    BuildWallpaperFooter(scr, reading);
}
