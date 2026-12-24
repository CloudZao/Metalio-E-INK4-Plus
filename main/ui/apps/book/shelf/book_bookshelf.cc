#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include <esp_timer.h>
#include <lvgl.h>
#include "src/misc/cache/instance/lv_image_cache.h"
#include "ui/common/widgets/storage_error_text.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "assets/lang_reading.h"
#include "assets/lang_screen.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "business/reader/book_library.h"
#include "business/reader/reader.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/display_orient.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/rendering/home_icon_source.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_geom.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/book_vk.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "ui/apps/book/cover/book_cover_workers.h"
#include "ui/apps/book/reader/book_layout_debounce.h"
#include "business/reader/book_reader_prefs.h"
#include "ui/apps/book/reader/book_toc_footer.h"
#include "ui/apps/book/settings/book_font_multi.h"
#include "ui/apps/book/settings/book_settings_sheet.h"
#include "ui/apps/book/settings/book_ttf_panel.h"
#include "ui/apps/book/shelf/book_home.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_breadcrumb.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_search_field.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/reading_assets.h"
#include "ui/home/reading/reading_nav.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

static constexpr lv_coord_t kShelfBaseDepth = UiSx(12);
static constexpr lv_coord_t kShelfBaseTop = UiSy(18);

static ScreenSearchField s_search;
static ScreenBreadcrumb s_breadcrumb;

static void NavigateShelfPath(const std::string& path) {
    auto& st = Book_State();
    if (st.reader.opening.load() || st.shelf.directory_loading || st.shelf.shelf_multi ||
        !st.shelf.shelf_query.empty() || st.shelf.shelf_dir == path) {
        return;
    }
    st.shelf.shelf_dir = path;
    st.shelf.list_page = 0;
    BookLvAsync(ShelfReloadAndRenderAsync);
}

void UpdateShelfTitleLabel() {
    const auto& shelf = Book_State().shelf;
    const bool show_path = !ShelfDirIsRoot() && shelf.shelf_query.empty();
    if (shelf.shelf_back_btn) {
        lv_obj_set_flag(shelf.shelf_back_btn, LV_OBJ_FLAG_HIDDEN, !show_path || shelf.shelf_multi);
    }
    if (shelf.reading_layout && shelf.shelf_multi) {
        char selected[32];
        std::snprintf(selected, sizeof(selected), LangString_BOOK_SELECTED_FMT, ShelfSelectedCount());
        s_breadcrumb.Update(kDefaultBooksDir, selected, kDefaultBooksDir);
    } else if (!show_path) {
        const char* title = shelf.reading_layout ? LangString_READING_SHELF : LangString_BOOK_SHELF_TITLE;
        s_breadcrumb.Update(kDefaultBooksDir, title, kDefaultBooksDir);
    } else {
        s_breadcrumb.Update(kDefaultBooksDir, "~", shelf.shelf_dir);
    }
}

static void ApplyShelfSearch(const char* query) {
    auto& st = Book_State();
    if (st.shelf.shelf_query == query) {
        return;
    }
    if (st.shelf.shelf_multi) {
        ExitShelfMultiMode();
    }
    st.shelf.shelf_selected.clear();
    if (st.shelf.reading_layout && st.shelf.shelf_query.empty()) {
        st.shelf.page_before_search = st.shelf.list_page;
    }
    st.shelf.shelf_query = query;
    st.shelf.list_page = st.shelf.reading_layout && st.shelf.shelf_query.empty() ? st.shelf.page_before_search : 0;
    CancelShelfDirectory();
    ReloadShelfDirListing();
    RequestRenderBookLibrary();
}

static bool CanEditShelfSearch(bool opening) {
    if (ShelfDeleteBusy()) {
        return false;
    }
    if (opening && Book_State().shelf.shelf_multi) {
        ExitShelfMultiMode();
    }
    return true;
}

void NavigateBackFromShelf() {
    auto& shelf = Book_State().shelf;
    if (shelf.reading_layout && !shelf.shelf_query.empty()) {
        s_search.SetQuery("");
        ApplyShelfSearch("");
    } else if (!ShelfDirIsRoot()) {
        shelf.shelf_dir = ShelfParentDir(shelf.shelf_dir);
        shelf.list_page = 0;
        BookLvAsync(ShelfReloadAndRenderAsync);
    } else {
        BookLvAsync(BackToReadingHomeAsync);
    }
}

static lv_coord_t ShelfSideInset() {
    if (Book_State().shelf.reading_layout) {
        return 0;
    }
    return std::max<lv_coord_t>(kShelfBaseDepth, kShelfCoverCheckSize / 2);
}

static lv_coord_t ShelfColumnGap() {
    if (Book_State().shelf.reading_layout) {
        return ReadingX(54);
    }
    return std::max<lv_coord_t>(kShelfColGap, kShelfCoverCheckSize / 2 + UiSx(4));
}

static lv_coord_t ShelfRowGap() {
    return Book_State().shelf.reading_layout ? ReadingY(42) : kShelfRowGap;
}

static lv_coord_t ShelfBookWidth() {
    return (ShelfContentWidth() - 2 * ShelfSideInset() - ShelfColumnGap() * (kShelfCols - 1)) / kShelfCols;
}

static lv_coord_t ShelfBaseFrontHeight() {
    return Book_ItemFont()->line_height + UiSy(14);
}

// Native AL88 image: transparent corners preserve the parent background.
static std::vector<uint8_t> shelf_base_pixels;
static lv_image_dsc_t shelf_base_image{};

static void PrepareShelfBase(int width) {
    lv_image_cache_drop(&shelf_base_image);
    const int front = ShelfBaseFrontHeight(), height = kShelfBaseTop + front;
    shelf_base_pixels.assign(size_t(width) * height * 2, 0);
    for (int y = 0; y < height; ++y) {
        const int shift =
            y < kShelfBaseTop ? kShelfBaseDepth * (kShelfBaseTop - 1 - y) / std::max<int>(1, kShelfBaseTop - 1) : 0;
        const int bottom = height - kShelfBaseTop;
        const int end_shift = y >= bottom ? kShelfBaseDepth * (y - bottom) / std::max<int>(1, kShelfBaseTop - 1) : 0;
        const int left = y < kShelfBaseTop ? shift : 0;
        const int face_right = width - kShelfBaseDepth - 1 + shift;
        for (int x = left; x < width - end_shift; ++x) {
            auto* pixel = &shelf_base_pixels[(size_t(y) * width + x) * 2];
            const bool side = x > face_right;
            const bool edge = x == left || x == width - end_shift - 1 || y == 0 || y == kShelfBaseTop ||
                              y == height - 1 || (y >= kShelfBaseTop && x == face_right);
            if constexpr (BOARD_DISPLAY_GRAY_LEVELS <= 2) {
                const int density = side ? 12 : (y < kShelfBaseTop ? kShelfTopDensity : 2);
                pixel[0] = edge || ShelfDitherInk(x, y, density) ? 0 : 255;
            } else {
                const bool ink = ((x ^ y) & 1) != 0;
                pixel[0] = side || y == kShelfBaseTop || ink ? 0 : 255;
            }
            pixel[1] = 255;
        }
    }
    shelf_base_image = {};
    shelf_base_image.header.magic = LV_IMAGE_HEADER_MAGIC;
    shelf_base_image.header.cf = LV_COLOR_FORMAT_AL88;
    shelf_base_image.header.w = width;
    shelf_base_image.header.h = height;
    shelf_base_image.header.stride = width * 2;
    shelf_base_image.data_size = shelf_base_pixels.size();
    shelf_base_image.data = shelf_base_pixels.data();
}

static void CreateShelfBase(lv_obj_t* row, int cover_h) {
    auto* base = lv_image_create(row);
    lv_image_set_src(base, &shelf_base_image);
    EpdSetContentRole(base, EpdContentRole::UiMonochrome);
    lv_obj_set_pos(base, 0, cover_h + UiSy(6) - kShelfBaseTop);
    lv_obj_clear_flag(base, LV_OBJ_FLAG_CLICKABLE);
}

static void OnShelfPage(lv_event_t* event) {
    const auto& shelf = Book_State().shelf;
    if (!shelf.directory_loading && !shelf.directory_failed) {
        BookPageRepeatStep(ReadingPageDelta(event, shelf.list_page, ShelfDirectoryPages()));
    }
}

static void OnManageShelf(lv_event_t*) {
    const auto& shelf = Book_State().shelf;
    if (shelf.shelf_multi) {
        OnShelfMultiCancel(nullptr);
    } else if (!shelf.directory_loading && !shelf.directory_failed && !shelf.shelf_entries.empty()) {
        EnterShelfMultiModeSelect(-1);
    }
}

static void CreateShelfSyncButton(lv_obj_t* parent) {
    auto* button = lv_obj_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, kScreenListHeaderH, kScreenListHeaderH);
    Book_DisableScroll(button);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, OnReadingSyncClicked, LV_EVENT_CLICKED, nullptr);
    auto* icon = lv_image_create(button);
    lv_image_set_src(icon, HomeIconSource("A:ic_app_home_cloud.spng"));
    lv_obj_set_size(icon, ReadingX(39), ReadingX(39));
    lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_set_style_image_recolor(icon, UiColorForeground(), 0);
    lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(icon, LV_ALIGN_RIGHT_MID, 0, 0);
}

lv_obj_t* CreateBookshelfScreen() {
    auto& st = Book_State();
    PrepareBookEntry(BookUiState::NavRoot::kShelf);

    lv_obj_t* scr = lv_obj_create(nullptr);
    Book_DisableScroll(scr);
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, Book_ListFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);
    st.shelf.list_scr = scr;
    lv_obj_add_event_cb(
        scr,
        [](lv_event_t* e) {
            auto& s = Book_State();
            const auto* tgt = static_cast<lv_obj_t*>(lv_event_get_target(e));
            if (s.shelf.list_scr == tgt) {
                CancelShelfDirectory();
                CancelListCoverFill();
                s.shelf.list_scr = nullptr;
                s.shelf.list_body = nullptr;
                s.shelf.list_footer = nullptr;
                s.shelf.multi_bar = nullptr;
                s.shelf.shelf_view_cover_btn = nullptr;
                s.shelf.shelf_view_list_btn = nullptr;
                s.shelf.shelf_back_btn = nullptr;
                s.shelf.shelf_manage_btn = nullptr;
                s.shelf.reading_layout = false;
                s.shelf.shelf_multi = false;
                s.shelf.shelf_selected.clear();
                ScreenPaintCoalesceReset(&s_shelf_check_paint);
                s.shelf.recent_covers.clear();
                s.shelf.shelf_covers.clear();
                s.shelf.shelf_entries.clear();
            }
        },
        LV_EVENT_DELETE, nullptr);

    EpdStatusBar status = ScreenCreateStatusBar(scr);
    st.reader.status_label = status.status_label;
    if (!st.shelf.reading_layout && status.status_label) {
        lv_label_set_text(status.status_label, "");
    }

    BookReaderPrefsEnsureLoaded();
    st.shelf.shelf_view = BookReaderPrefsShelfView();
    if (st.shelf.shelf_dir.empty() || st.shelf.shelf_dir.rfind(kDefaultBooksDir, 0) != 0) {
        st.shelf.shelf_dir = kDefaultBooksDir;
    }
    st.shelf.shelf_entries.clear();
    st.shelf.shelf_view_cover_btn = nullptr;
    st.shelf.shelf_view_list_btn = nullptr;

    const bool reading = st.shelf.reading_layout;
    const lv_coord_t content_width = ShelfContentWidth();
    const lv_coord_t navigation_h = reading ? kReadingNavigationHeight : 0;
    const lv_coord_t footer_h = reading ? kReadingListFooterHeight : kFooterH;
    const lv_coord_t body_h = LV_VER_RES - status.height - footer_h - navigation_h;
    const lv_coord_t bottom_pad = reading ? ReadingY(10) : kListPad;
    if (st.shelf.list_page < 0) {
        st.shelf.list_page = 0;
    }

    lv_obj_t* body = lv_obj_create(scr);
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, LV_HOR_RES, body_h);
    lv_obj_align(body, LV_ALIGN_TOP_MID, 0, status.height);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(body, (LV_HOR_RES - content_width) / 2, 0);
    lv_obj_set_style_pad_bottom(body, bottom_pad, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(body, kScreenListGap, 0);
    Book_DisableScroll(body);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_CLICKABLE);

    auto* header = ScreenCreateListHeader(body, content_width, LV_FLEX_ALIGN_SPACE_BETWEEN);
    if (reading) {
        st.shelf.shelf_back_btn = ScreenCreateBackButton(header, [](lv_event_t*) {
            NavigateShelfPath(ShelfParentDir(Book_State().shelf.shelf_dir));
        });
    } else {
        ScreenCreateBackButton(header, [](lv_event_t*) { BookScreen::OnVkKey("vk_home"); });
    }
    s_breadcrumb.Create(header, NavigateShelfPath);

    lv_obj_t* toggle = lv_obj_create(header);
    lv_obj_remove_style_all(toggle);
    lv_obj_set_height(toggle, kShelfViewToggleH);
    lv_obj_set_width(toggle, LV_SIZE_CONTENT);
    lv_obj_set_style_border_width(toggle, reading ? 0 : 2, 0);
    lv_obj_set_style_pad_column(toggle, reading ? ReadingX(12) : 0, 0);
    lv_obj_set_style_border_color(toggle, UiColorForeground(), 0);
    lv_obj_set_style_radius(toggle, 4, 0);
    lv_obj_set_flex_flow(toggle, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(toggle, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    Book_DisableScroll(toggle);
    lv_obj_clear_flag(toggle, LV_OBJ_FLAG_CLICKABLE);

    auto make_view_btn = [&](const char* text, lv_event_cb_t cb) {
        lv_obj_t* btn = lv_obj_create(toggle);
        lv_obj_remove_style_all(btn);
        const lv_coord_t width = reading ? ReadingX(102) : kShelfViewBtnW;
        lv_obj_set_size(btn, width, kShelfViewBtnH);
        if (reading) {
            lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
            EpdSetContentRole(btn, EpdContentRole::UiAntialias);
            ReadingLine(btn, text, UiFontRole::Caption, 0, 0, width, kShelfViewBtnH, LV_TEXT_ALIGN_CENTER);
        } else {
            auto* label = lv_label_create(btn);
            lv_label_set_text(label, text);
            lv_obj_set_style_text_font(label, Book_ItemFont(), 0);
            lv_obj_set_style_text_color(label, UiColorForeground(), 0);
            lv_obj_center(label);
            lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
        }
        lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        Book_DisableScroll(btn);
        HapticAttachClick(btn);
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
        return btn;
    };
    st.shelf.shelf_view_cover_btn = make_view_btn(LangString_BOOK_VIEW_COVER, OnShelfViewCoverClicked);
    st.shelf.shelf_view_list_btn = make_view_btn(LangString_BOOK_VIEW_LIST, OnShelfViewListClicked);
    if (reading) {
        st.shelf.shelf_manage_btn = make_view_btn(LangString_READING_MANAGE, OnManageShelf);
        CreateShelfSyncButton(header);
    } else {
        auto* sep = lv_obj_create(toggle);
        lv_obj_remove_style_all(sep);
        lv_obj_set_size(sep, 1, 20);
        lv_obj_set_style_bg_color(sep, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
        lv_obj_clear_flag(sep, LV_OBJ_FLAG_CLICKABLE);
        Book_DisableScroll(sep);
        lv_obj_move_to_index(sep, 1);
    }

    auto* search = s_search.Create(body, content_width, reading ? UiFont(UiFontRole::Caption) : Book_ItemFont(),
                                   LangString_BOOK_SEARCH_HINT, st.shelf.shelf_query.c_str(), ApplyShelfSearch,
                                   CanEditShelfSearch, 80, reading ? &kReadingSearch : nullptr);
    if (reading) {
        lv_obj_set_height(search, ScreenSearchField::kHeight - UiSy(8));
        // 标题文字在标题行内居中，搜索框下方补齐同样的留白。
        const int title_inset = std::max<int>(0, (kScreenListHeaderH - ScreenTextHeight(ScreenListTitleFont()) + 1) / 2);
        lv_obj_set_style_margin_bottom(search, title_inset, 0);
        ReadingSetSurface(search);
        lv_obj_set_style_border_width(search, 0, 0);
        lv_obj_set_style_radius(search, LV_RADIUS_CIRCLE, 0);
        EpdSetContentRole(search, EpdContentRole::UiAntialias);
    }

    lv_obj_t* list_body = lv_obj_create(body);
    lv_obj_remove_style_all(list_body);
    lv_obj_set_width(list_body, content_width);
    lv_obj_set_flex_grow(list_body, 1);
    lv_obj_set_flex_flow(list_body, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(list_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(list_body, ShelfRowGap(), 0);
    lv_obj_set_style_pad_column(list_body, kShelfColGap, 0);
    Book_DisableScroll(list_body);
    st.shelf.list_body = list_body;

    lv_obj_t* foot = lv_obj_create(scr);
    lv_obj_remove_style_all(foot);
    lv_obj_set_size(foot, reading ? content_width : LV_HOR_RES, footer_h);
    lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, -navigation_h);
    lv_obj_set_style_bg_opa(foot, LV_OPA_TRANSP, 0);
    Book_DisableScroll(foot);
    lv_obj_clear_flag(foot, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* page_lbl = lv_label_create(foot);
    lv_obj_set_width(page_lbl, reading ? LV_SIZE_CONTENT : LV_HOR_RES - 16);
    lv_obj_set_style_text_align(page_lbl, LV_TEXT_ALIGN_CENTER, 0);
    const auto* footer_font = reading ? UiFont(UiFontRole::Caption) : Book_ItemFont();
    lv_obj_set_style_text_font(page_lbl, footer_font, 0);
    lv_obj_set_style_text_color(page_lbl, UiColorForeground(), 0);
    lv_label_set_text(page_lbl, "1/1");
    lv_obj_align(page_lbl, LV_ALIGN_CENTER, 0, 0);
    Book_DisableScroll(page_lbl);
    st.shelf.list_footer = page_lbl;

    st.shelf.multi_bar = ScreenCreateMultiSelectBar(foot, footer_font, OnShelfMultiCancel,
                                                   OnShelfMultiSelectAll, OnShelfMultiRemove);
    if (reading) {
        ReadingSetupPager(page_lbl, st.shelf.multi_bar, OnShelfPage);
        ReadingCreateNavigation(scr, ReadingTab::Shelf);
    }

    // 搜索框以下可用高度：封面 3×3 / 列表行数共用
    st.shelf.shelf_content_h = std::max<lv_coord_t>(72, ScreenContentSize(list_body).height);

    if (st.shelf.shelf_view == kBookReaderShelfViewList) {
        ApplyShelfListPageSize();
    } else {
        st.shelf.list_page_size = kShelfCols * kShelfRows;
    }
    RefreshShelfViewToggleUi();
    UpdateShelfTitleLabel();

    const lv_coord_t cell_w = ShelfBookWidth();
    const lv_coord_t title_h = reading ? ReadingCoverCaptionHeight()
                                       : ShelfBaseFrontHeight() + UiSy(6) + kShelfCoverCheckSize / 2;
    const lv_coord_t usable = st.shelf.shelf_content_h;
    const lv_coord_t cell_budget = (usable - ShelfRowGap() * (kShelfRows - 1)) / kShelfRows;
    lv_coord_t cover_h = cell_budget - title_h;
    const lv_coord_t cover_max = cell_w * 7 / 5;
    if (cover_h > cover_max) {
        cover_h = cover_max;
    }
    if (cover_h < 72) {
        cover_h = 72;
    }
    st.shelf.shelf_cover_h = cover_h;

    if (!SdCardManager::GetInstance().IsMounted()) {
        Book_ShowMessage(list_body, LangString_BOOK_NO_SD, Book_ListFont());
        BookBindPageLifecycle(scr);
        VkKey_AttachScreen(scr, kScreenBookshelf, BookAiLongPressDesc(CreateBookshelfScreen));
        return scr;
    }

    // 当前目录按页加载，不依赖递归书库快照。
    ReloadShelfDirListing();
    BookBindPageLifecycle(scr);
    RebuildBookLibrary();
    VkKey_AttachScreen(scr, kScreenBookshelf, BookAiLongPressDesc(CreateBookshelfScreen));
    return scr;
}

bool RenderBookshelfPage() {
    auto& st = Book_State();
    if (!st.shelf.list_body) {
        return false;
    }
    if (!EnsureShelfDirectoryPage() && st.shelf.directory_loading && !st.shelf.shelf_entries.empty() &&
        esp_timer_get_time() - st.shelf.directory_requested_us < 180000) {
        return false;
    }
    if (st.shelf.directory_loading || st.shelf.directory_failed || st.shelf.loaded_page != st.shelf.list_page) {
        lv_obj_clean(st.shelf.list_body);
        st.shelf.shelf_covers.clear();
        Book_ShowMessage(st.shelf.list_body,
                         st.shelf.directory_failed ? StorageErrorText(st.shelf.directory_error) : LangString_BOOK_LOADING,
                         Book_ListFont());
        return true;
    }
    if (st.shelf.shelf_view == kBookReaderShelfViewList) {
        RenderBookshelfListPage();
        return true;
    }

    lv_obj_set_style_layout(st.shelf.list_body, LV_LAYOUT_FLEX, 0);
    lv_obj_set_flex_flow(st.shelf.list_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(st.shelf.list_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(st.shelf.list_body, ShelfRowGap(), 0);
    lv_obj_set_style_pad_column(st.shelf.list_body, kShelfColGap, 0);

    Book_ClampListPage();
    lv_obj_clean(st.shelf.list_body);
    st.shelf.shelf_covers.clear();
    Book_DisableScroll(st.shelf.list_body);

    if (st.shelf.books.empty()) {
        lv_obj_set_flex_flow(st.shelf.list_body, LV_FLEX_FLOW_COLUMN);
        Book_ShowMessage(st.shelf.list_body,
                         st.shelf.shelf_query.empty() ? LangString_BOOK_FOLDER_EMPTY : LangString_BOOK_SEARCH_EMPTY,
                         Book_ListFont());
        RefreshShelfFooterMode();
        return true;
    }

    const lv_coord_t content_w = ShelfContentWidth();
    const lv_coord_t cell_w = ShelfBookWidth();
    const lv_coord_t cover_h = st.shelf.shelf_cover_h > 0 ? st.shelf.shelf_cover_h : (cell_w * 4 / 3);

    const int start = 0;
    const int end = std::min(start + st.shelf.list_page_size, static_cast<int>(st.shelf.books.size()));
    const bool reading = st.shelf.reading_layout;
    const lv_coord_t front_h = ShelfBaseFrontHeight();
    const lv_coord_t row_h = cover_h + (reading ? ReadingCoverCaptionHeight()
                                              : front_h + UiSy(6) + kShelfCoverCheckSize / 2);
    if (!reading) {
        PrepareShelfBase(content_w);
    }
    for (int row_start = start; row_start < end; row_start += kShelfCols) {
        auto* row = lv_obj_create(st.shelf.list_body);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, content_w, row_h);
        Book_DisableScroll(row);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        if (!reading) {
            CreateShelfBase(row, cover_h + kShelfCoverCheckSize / 2);
        }
        for (int col = 0; col < kShelfCols && row_start + col < end; ++col) {
            const int i = row_start + col;
            auto* cell = CreateBookCoverCell(row, st.shelf.books[static_cast<size_t>(i)], i, cell_w, cover_h,
                                             st.shelf.shelf_covers, true, 0, true,
                                             st.shelf.shelf_entries[i].kind == BookDirEntry::Kind::kFolder);
            // 阅读主题的列宽取整后，余量分配到列间，首末列贴齐内容区两侧。
            const lv_coord_t x = reading ? col * (content_w - cell_w) / (kShelfCols - 1)
                                         : ShelfSideInset() + col * (cell_w + ShelfColumnGap());
            lv_obj_set_pos(cell, x, 0);
            if (reading) {
                continue;
            }
            lv_obj_set_style_layout(cell, LV_LAYOUT_NONE, 0);
            // 保证封面右上角的多选圆圈位于单元格的裁剪和触摸范围内。
            const lv_coord_t circle_inset = kShelfCoverCheckSize / 2;
            lv_obj_set_size(cell, cell_w + circle_inset, row_h);
            auto* cover = lv_obj_get_child(cell, 0);
            lv_obj_set_pos(cover, 0, circle_inset);
            auto* title = lv_obj_get_child(cell, 1);
            lv_obj_set_height(title, Book_ItemFont()->line_height);
            lv_obj_set_pos(title, 0, circle_inset + cover_h + UiSy(6) + (front_h - Book_ItemFont()->line_height) / 2);
        }
    }

    RefreshShelfFooterMode();
    return true;
}

lv_coord_t ShelfContentWidth() {
    return Book_State().shelf.reading_layout ? kScreenListContentWidth : Book_ContentWidth();
}
