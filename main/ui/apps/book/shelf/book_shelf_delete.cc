#include <algorithm>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <esp_log.h>
#include <esp_timer.h>
#include "assets/lang_config.h"
#include "business/reader/book_library.h"
#include "business/reader/book_delete.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "business/reader/reader.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/apps/standby/standby_screen.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"

struct ShelfDeleteWork : ScreenUiCompletion {
    lv_obj_t* screen = nullptr; // 仅UI比较，不由后台访问
    std::string directory;
    BookDeleteRequest request;
};
static std::unique_ptr<ShelfDeleteWork> s_delete_work;
static UiPageLifecycle s_delete_lifecycle;

static ScreenBusyDialog s_delete_dialog;

bool ShelfDeleteBusy() { return s_delete_work != nullptr; }

void CancelShelfDelete() {
    if (s_delete_work) {
        BookDeleteCancel(s_delete_work->request);
    }
}

static void ShelfDeleteTick(bool completed) try {
    if (!completed) {
        if (!s_delete_work) {
            return;
        }
        const auto& shelf = Book_State().shelf;
        if (shelf.list_scr != s_delete_work->screen || lv_screen_active() != s_delete_work->screen ||
            shelf.shelf_dir != s_delete_work->directory || StandbyPresentation::IsActive()) {
            CancelShelfDelete();
            s_delete_dialog.Close();
        } else if (shelf.delete_stopping) {
            s_delete_dialog.SetText(LangString_BOOK_DELETE_STOPPING);
        }
        return;
    }
    auto work = std::move(s_delete_work);
    s_delete_dialog.Close();
    s_delete_lifecycle.Unbind();
    unsigned removed = 0;
    for (uint8_t done : work->request->removed) {
        removed += done != 0;
    }
    ESP_LOGI(TAG, "book batch delete finished selected_removed=%u failed=%u stopped=%d elapsed_ms=%lld", removed,
             work->request->failed, work->request->stopped, (esp_timer_get_time() - work->request->started_us) / 1000);
    auto& shelf = Book_State().shelf;
    if (shelf.list_scr != work->screen || !shelf.list_scr || shelf.shelf_dir != work->directory ||
        shelf.back_root != BookUiState::NavRoot::kShelf) {
        return;
    }
    for (size_t i = 0; i < work->request->entries.size(); ++i) {
        if (!work->request->removed[i]) {
            continue;
        }
        const auto& path = work->request->entries[i].path;
        shelf.shelf_selected.erase(std::remove_if(shelf.shelf_selected.begin(), shelf.shelf_selected.end(),
                                                  [&](const BookDirEntry& entry) { return entry.path == path; }),
                                   shelf.shelf_selected.end());
    }
    if (lv_screen_active() != work->screen || StandbyPresentation::IsActive()) {
        if (shelf.shelf_selected.empty()) {
            shelf.shelf_multi = false;
        }
        return;
    }
    if (work->request->failed) {
        ScreenShowToast(LangString_BOOK_DELETE_FAILED);
    }
    if (shelf.shelf_selected.empty()) {
        ExitShelfMultiMode();
    }
    shelf.selected = -1;
    ReloadShelfDirListing();
    RefreshShelfFooterMode();
    RequestRenderBookLibrary();
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "book batch delete result refresh failed stage=allocate");
    ScreenShowToast(LangString_BOOK_DELETE_FAILED);
}

void StartShelfDelete() try {
    auto& shelf = Book_State().shelf;
    if (ShelfDeleteBusy() || shelf.directory_loading || shelf.shelf_selected.empty() || StandbyPresentation::IsActive()) {
        return;
    }
    auto work = std::make_unique<ShelfDeleteWork>();
    work->screen = shelf.list_scr;
    work->directory = shelf.shelf_dir;
    if (!s_delete_dialog.Show(shelf.list_scr, LangString_BOOK_DELETING, Book_ItemFont(),
                              [](void*) { CancelShelfDelete(); })) {
        ESP_LOGE(TAG, "book batch delete dialog creation failed");
        ScreenShowToast(LangString_BOOK_DELETE_FAILED);
        return;
    }
    CancelListCoverFill();
    CancelShelfDirectory();
    shelf.delete_stopping = false;
    s_delete_work = std::move(work);
    auto* context = s_delete_work.get();
    context->apply = [](ScreenUiCompletion*) { ShelfDeleteTick(true); };
    context->request = BookDeleteStart(shelf.shelf_selected, [context]() { ScreenCompleteWork(context); });
    if (!context->request) {
        s_delete_work.reset();
        s_delete_dialog.Close();
        ScreenShowToast(LangString_BOOK_DELETE_FAILED);
        return;
    }
    s_delete_lifecycle.Bind(shelf.list_scr, {[]() { ShelfDeleteTick(false); }, [](UiPagePowerEvent event) {
        if (event == UiPagePowerEvent::PauseApplications) {
            CancelShelfDelete();
            s_delete_dialog.Close();
        }
    }, []() { CancelShelfDelete(); s_delete_dialog.Close(); }, 100});
    ESP_LOGI(TAG, "book batch delete started selected=%u", static_cast<unsigned>(shelf.shelf_selected.size()));
    RefreshShelfFooterMode();
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "book batch delete preparation failed stage=allocate");
    ScreenShowToast(LangString_BOOK_DELETE_FAILED);
}
