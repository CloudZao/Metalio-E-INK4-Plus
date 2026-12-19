#include <atomic>
#include <cstdio>
#include <memory>
#include <new>
#include <utility>
#include <esp_log.h>
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "boards/common/board/board.h"
#include "business/reader/book_reading_sync.h"
#include "infra/network/http/download_gate.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/application_ui.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/shelf/book_home.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/apps/standby/standby_screen.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/widgets/binding_panel.h"
#include "ui/common/widgets/screen_common.h"

struct ReadingSyncWork {
    DownloadGate gate;
    BookReadingSyncResult result = BookReadingSyncResult::Cancelled;
};

struct BootReadingSyncNotice : ScreenUiCompletion {
    BookReadingSyncResult result = BookReadingSyncResult::Ok;
};

static std::shared_ptr<ReadingSyncWork> s_sync_work;
static std::atomic<bool> s_sync_running{false}; // 无窗口时仍防重入，后台收尾后发布结果
static lv_obj_t* s_sync_window = nullptr;
static UiPageLifecycle s_sync_lifecycle;

static void ShowReadingSyncFailure(BookReadingSyncResult result) {
    char text[64];
    std::snprintf(text, sizeof(text), LangString_BOOK_READING_SYNC_FAILED_FMT, static_cast<int>(result));
    ScreenShowToast(text);
}

static void PostBootReadingSyncFailure(BookReadingSyncResult result) {
    static BootReadingSyncNotice notice; // 每次开机最多投递一次
    notice.result = result;
    notice.apply = [](ScreenUiCompletion* completion) {
        ShowReadingSyncFailure(static_cast<BootReadingSyncNotice*>(completion)->result);
    };
    ScreenCompleteWork(&notice);
}

static BookReadingSyncResult SubmitReadingSync(const std::shared_ptr<ReadingSyncWork>& work) try {
    if (TaskExecutor::Schedule([work] {
            DownloadGate boot_gate;
            const auto result = RunBookReadingSync(work ? work->gate : boot_gate);
            if (work) {
                work->result = result;
            } else if (result != BookReadingSyncResult::Ok && result != BookReadingSyncResult::Cancelled) {
                PostBootReadingSyncFailure(result);
            }
            s_sync_running.store(false, std::memory_order_release);
        }, TaskDomain::NetworkIo)) {
        return BookReadingSyncResult::Ok;
    }
    s_sync_running.store(false, std::memory_order_release);
    ESP_LOGE(TAG, "operation=sync stage=submit result=failed");
    return BookReadingSyncResult::SubmitFailed;
} catch (const std::bad_alloc&) {
    s_sync_running.store(false, std::memory_order_release);
    ESP_LOGE(TAG, "operation=sync stage=submit result=no_memory");
    return BookReadingSyncResult::NoMemory;
}

void UiTryStartBootReadingSync() {
    static bool attempted = false; // 仅由系统节拍任务访问
    if (attempted) {
        return;
    }
    auto& board = Board::GetInstance();
    if (!board.IsNetworkReady() || board.IsWifiConfigMode() || s_sync_running.exchange(true)) {
        return;
    }
    attempted = true;
    const auto result = SubmitReadingSync(nullptr);
    if (result != BookReadingSyncResult::Ok) {
        PostBootReadingSyncFailure(result);
    }
}

static void CloseReadingSyncWindow() {
    if (s_sync_window) {
        lv_obj_delete(s_sync_window);
    }
}

static void CancelReadingSync() try {
    const auto work = std::move(s_sync_work);
    if (work) {
        work->gate.RequestCancel();
    }
    if (work && s_sync_running.load(std::memory_order_acquire) &&
        !TaskExecutor::Schedule([work]() { work->gate.AbortBoundHttp(); }, TaskDomain::Cleanup)) {
        ESP_LOGW(TAG, "operation=cancel_sync stage=abort_submit result=rejected");
    }
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "operation=cancel_sync stage=abort_submit result=no_memory");
}

static void OnReadingSyncWindowDeleted(lv_event_t* event) {
    if (lv_event_get_target(event) == s_sync_window) {
        s_sync_window = nullptr;
        s_sync_lifecycle.Unbind();
        CancelReadingSync();
    }
}

static void PollReadingSync() {
    if (!s_sync_work || s_sync_running.load(std::memory_order_acquire)) {
        return;
    }
    const auto result = s_sync_work->result;
    s_sync_work.reset();
    CloseReadingSyncWindow();
    if (result == BookReadingSyncResult::Ok) {
        ScreenShowToast(LangString_BOOK_READING_SYNC_DONE);
    } else if (result != BookReadingSyncResult::NetworkUnavailable && result != BookReadingSyncResult::Cancelled) {
        ShowReadingSyncFailure(result);
    }
}

void OnReadingSyncClicked(lv_event_t* event) try {
    auto* screen = lv_obj_get_screen(lv_event_get_target_obj(event));
    if (!screen || lv_screen_active() != screen || ShelfDeleteBusy() || StandbyPresentation::IsActive()) {
        return;
    }
    if (s_sync_work || s_sync_running.load(std::memory_order_acquire) || BindingPromptIfNeeded()) {
        return;
    }
    auto& board = Board::GetInstance();
    if (const auto* error = board.GetNetworkErrorText(nullptr)) {
        ScreenShowToast(error);
        return;
    }
    if (board.IsWifiConfigMode()) {
        return;
    }
    auto work = std::make_shared<ReadingSyncWork>();
    ScreenDialogAction actions[] = {{LangString_COMMON_CANCEL, {}}};
    s_sync_window = ScreenShowChoiceDialog(screen, LangString_BOOK_READING_SYNC_RUNNING, actions, 1, nullptr, false);
    if (!s_sync_window) {
        ESP_LOGW(TAG, "operation=sync stage=dialog result=unavailable");
        ShowReadingSyncFailure(BookReadingSyncResult::NoMemory);
        return;
    }
    if (!lv_obj_add_event_cb(s_sync_window, OnReadingSyncWindowDeleted, LV_EVENT_DELETE, nullptr)) {
        CloseReadingSyncWindow();
        s_sync_window = nullptr;
        throw std::bad_alloc();
    }
    s_sync_lifecycle.Bind(s_sync_window, {PollReadingSync, [](UiPagePowerEvent event) {
        if (event == UiPagePowerEvent::PauseApplications) {
            CloseReadingSyncWindow();
        }
    }, CloseReadingSyncWindow, 100}, true);
    if (s_sync_running.exchange(true)) {
        CloseReadingSyncWindow();
        return;
    }
    const auto result = SubmitReadingSync(work);
    if (result != BookReadingSyncResult::Ok) {
        CloseReadingSyncWindow();
        ShowReadingSyncFailure(result);
        return;
    }
    s_sync_work = std::move(work);
} catch (const std::bad_alloc&) {
    CloseReadingSyncWindow();
    ESP_LOGE(TAG, "operation=sync stage=prepare result=no_memory");
    ShowReadingSyncFailure(BookReadingSyncResult::NoMemory);
}
