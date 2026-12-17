#include <algorithm>
#include <cstdint>
#include <new>
#include <string>
#include <utility>
#include <esp_log.h>
#include <lvgl.h>
#include "assets/lang_screen.h"
#include "assets/lang_config.h"
#include "business/reader/reader.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/apps/book/reader/book_open_worker.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"

int ShelfSelectedCount() {
    return static_cast<int>(Book_State().shelf.shelf_selected.size());
}

bool ShelfItemSelected(int idx) {
    const auto& shelf = Book_State().shelf;
    if (idx < 0 || idx >= static_cast<int>(shelf.books.size())) {
        return false;
    }
    const auto& path = shelf.books[idx].path;
    return std::any_of(shelf.shelf_selected.begin(), shelf.shelf_selected.end(),
                       [&](const BookDirEntry& entry) { return entry.path == path; });
}

void ToggleShelfItemSelected(int idx) try {
    auto& shelf = Book_State().shelf;
    if (ShelfDeleteBusy() || shelf.directory_loading || idx < 0 || idx >= static_cast<int>(shelf.books.size())) {
        return;
    }
    const auto& book = shelf.books[idx];
    const auto found = std::find_if(shelf.shelf_selected.begin(), shelf.shelf_selected.end(),
                                    [&](const BookDirEntry& entry) { return entry.path == book.path; });
    if (found != shelf.shelf_selected.end()) {
        shelf.shelf_selected.erase(found);
    } else if (idx < static_cast<int>(shelf.shelf_entries.size())) {
        shelf.shelf_selected.push_back(shelf.shelf_entries[idx]);
    } else {
        BookDirEntry entry;
        entry.path = book.path;
        entry.book = book;
        shelf.shelf_selected.push_back(std::move(entry));
    }
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "book selection allocation failed; selection unchanged");
}

static void UpdateShelfSelectionTitle() {
    const auto& st = Book_State();
    if (st.shelf.reading_layout) {
        UpdateShelfTitleLabel();
    } else if (st.reader.status_label && lv_obj_is_valid(st.reader.status_label)) {
        if (st.shelf.shelf_multi) {
            lv_label_set_text_fmt(st.reader.status_label, LangString_BOOK_SELECTED_FMT, ShelfSelectedCount());
        } else {
            lv_label_set_text(st.reader.status_label, "");
        }
    }
}

static void PatchShelfCellSelection(lv_obj_t* cell, bool list) {
    // 封面格和列表行都将浮动勾选框放在最后，跳过书架底座与空状态提示。
    if (!lv_obj_has_flag(cell, LV_OBJ_FLAG_CLICKABLE) || !lv_obj_get_child_count(cell)) {
        return;
    }
    auto* check = lv_obj_get_child(cell, -1);
    if (!lv_obj_has_flag(check, LV_OBJ_FLAG_FLOATING)) {
        return;
    }
    const bool multi = Book_State().shelf.shelf_multi;
    const bool visible = !lv_obj_has_flag(check, LV_OBJ_FLAG_HIDDEN);
    if (visible != multi) {
        lv_obj_set_flag(check, LV_OBJ_FLAG_HIDDEN, !multi);
        if (list) {
            // 保留图标的布局宽度，勾选时不挪动书名与进度。
            lv_obj_set_style_opa(lv_obj_get_child(cell, 0), multi ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
        }
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(cell)));
    const bool selected = multi && ShelfItemSelected(index);
    const bool was_selected = lv_obj_get_child_count(check) != 0;
    if (list && was_selected != selected) {
        lv_obj_set_style_bg_opa(cell, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
    ScreenSetSelectionCheckMark(check, Book_ItemFont(), selected);
}

static void PatchShelfVisibleCheckMarks() {
    const auto& shelf = Book_State().shelf;
    if (!shelf.list_body || !lv_obj_is_valid(shelf.list_body)) {
        return;
    }
    UpdateShelfSelectionTitle();
    if (shelf.shelf_multi && (shelf.directory_loading || shelf.loaded_page != shelf.list_page)) {
        return;
    }
    const bool list = shelf.shelf_view == kBookReaderShelfViewList;
    const uint32_t rows = lv_obj_get_child_count(shelf.list_body);
    for (uint32_t i = 0; i < rows; ++i) {
        auto* row = lv_obj_get_child(shelf.list_body, i);
        if (list) {
            PatchShelfCellSelection(row, true);
            continue;
        }
        const uint32_t count = lv_obj_get_child_count(row);
        for (uint32_t j = 0; j < count; ++j) {
            PatchShelfCellSelection(lv_obj_get_child(row, j), false);
        }
    }
}

void RequestShelfCheckMarksPaint() {
    if (s_shelf_check_paint.paint == nullptr) {
        s_shelf_check_paint.paint = PatchShelfVisibleCheckMarks;
    }
    ScreenPaintCoalesceRequestDebounced(&s_shelf_check_paint, kShelfCheckPaintDebounceUs);
}

void RefreshShelfFooterMode() {
    auto& st = Book_State();
    const bool multi = st.shelf.shelf_multi;
    if (st.shelf.multi_bar) {
        lv_obj_set_flag(st.shelf.multi_bar, LV_OBJ_FLAG_HIDDEN, !multi);
    }
    if (st.shelf.reading_layout) {
        RefreshShelfViewToggleUi();
    } else if (st.shelf.list_footer) {
        lv_obj_set_width(st.shelf.list_footer, multi ? LV_SIZE_CONTENT : LV_HOR_RES - 16);
        lv_obj_set_style_text_align(st.shelf.list_footer, multi ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(st.shelf.list_footer, multi ? LV_ALIGN_RIGHT_MID : LV_ALIGN_CENTER, multi ? -10 : 0, 0);
        if (multi && st.shelf.multi_bar) {
            lv_obj_align(st.shelf.multi_bar, LV_ALIGN_CENTER, 0, -3);
            lv_obj_move_foreground(st.shelf.list_footer);
        }
    }
    PatchShelfVisibleCheckMarks();
}

void ExitShelfMultiMode() {
    CancelShelfDelete();
    ScreenPaintCoalesceReset(&s_shelf_check_paint);
    auto& st = Book_State();
    st.shelf.shelf_multi = false;
    st.shelf.shelf_selected.clear();
    RefreshShelfFooterMode();
}

void EnterShelfMultiModeSelect(int idx) {
    auto& st = Book_State();
    st.shelf.shelf_multi = true;
    st.shelf.shelf_selected.clear();
    if (idx >= 0) {
        ToggleShelfItemSelected(idx);
    }
    RefreshShelfFooterMode();
}

void OnShelfMultiCancel(lv_event_t* /*e*/) {
    if (ShelfDeleteBusy()) {
        CancelShelfDelete();
        Book_State().shelf.delete_stopping = true;
        RefreshShelfFooterMode();
        return;
    }
    ExitShelfMultiMode();
}

void OnShelfMultiSelectAll(lv_event_t* /*e*/) {
    auto& st = Book_State();
    if (!st.shelf.shelf_multi || ShelfDeleteBusy()) {
        return;
    }

    if (st.shelf.directory_loading) {
        return;
    }
    const int n = static_cast<int>(st.shelf.books.size());
    const bool clear = n > 0 && std::all_of(st.shelf.books.begin(), st.shelf.books.end(), [&](const BookInfo& book) {
                           return ShelfItemSelected(static_cast<int>(&book - st.shelf.books.data()));
                       });
    for (int i = 0; i < n; ++i) {
        if (ShelfItemSelected(i) == clear) {
            ToggleShelfItemSelected(i);
        }
    }
    RequestShelfCheckMarksPaint();
}

void OnShelfMultiRemove(lv_event_t* /*e*/) {
    auto& st = Book_State();
    if (!st.shelf.shelf_multi || st.reader.opening.load()) {
        return;
    }

    if (!st.shelf.shelf_selected.empty()) {
        ScreenConfirmDelete(st.shelf.list_scr, [] { StartShelfDelete(); });
    }
}

void OnBookRowLongPressed(lv_event_t* e) {
    if (ShelfDeleteBusy() || Book_State().shelf.directory_loading) {
        return;
    }
    auto& st = Book_State();
    if (st.reader.opening.load()) {
        return;
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (index < 0 || index >= static_cast<int>(st.shelf.books.size())) {
        return;
    }
    if (!st.shelf.shelf_multi) {
        EnterShelfMultiModeSelect(index);
        return;
    }
    ToggleShelfItemSelected(index);
    RequestShelfCheckMarksPaint();
}

void OnBookRowClicked(lv_event_t* e) {
    if (Book_State().shelf.directory_loading) {
        return;
    }
    auto& st = Book_State();
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (st.shelf.shelf_multi) {
        ToggleShelfItemSelected(index);
        RequestShelfCheckMarksPaint();
        return;
    }
    if (lv_async_call(OpenShelfBookAsync, reinterpret_cast<void*>(static_cast<intptr_t>(index))) != LV_RESULT_OK) {
        ESP_LOGW(TAG, "operation=navigate stage=enqueue result=full");
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    }
}
