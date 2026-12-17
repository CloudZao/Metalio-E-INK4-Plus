#include <atomic>
#include <esp_timer.h>
#include <esp_log.h>
#include "ui/apps/book/reader/book_auto_turn.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "business/reader/book_reader_prefs.h"
#include "business/audiobook/audiobook_prefs.h"
#include "ui/common/widgets/screen_frontlight.h"
#include "ui/apps/standby/standby_screen.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

static std::atomic<bool> s_auto_turn_enabled{false};
static std::atomic<bool> s_auto_turn_pending{false};
static bool s_auto_turn_ready = false;
static std::atomic<int64_t> s_auto_turn_due_us{0};

static void ExecuteReaderAutoTurn(void*);

static bool AutoTurnReadingVisible() {
    const auto& st = Book_State();
    auto visible = [](lv_obj_t* obj) {
        return obj && lv_obj_is_valid(obj) && !lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN);
    };
    return st.reader.read_scr && lv_obj_is_valid(st.reader.read_scr) && lv_screen_active() == st.reader.read_scr &&
           !StandbyPresentation::IsActive() && st.reader.read_chrome == BookUiState::ReadChrome::kReading &&
           !visible(st.settings.settings_sheet) && !ScreenFrontlightIsVisible() && st.reader.session &&
           st.reader.session->IsOpen() && !st.reader.opening.load() && !st.reader.standby_paused &&
           !st.reader.deferred_cleanup && !st.reader.prefs_reopen_pending && !st.reader.layout_again;
}

void PollReaderAutoTurn() {
    auto& st = Book_State();
    if (!s_auto_turn_enabled) {
        return;
    }
    // 菜单、触摸和前台翻页完成后重新计时，后台编排不推迟当前可读页。
    if (AudiobookPrefsEnabled() || !AutoTurnReadingVisible() || TouchUiFingerIsDown() || TouchUiHasPendingEdges() ||
        s_auto_turn_pending.load() || ReaderPageWorkPending() ||
        s_reader_paint.seq.load() != s_reader_paint.done.load()) {
        s_auto_turn_ready = false;
        ResetReaderAutoTurnDeadline();
        return;
    }
    if (!st.reader.session->HasNextPage()) {
        StopReaderAutoTurn();
        return;
    }
    if (!s_auto_turn_ready) {
        s_auto_turn_ready = true;
        ResetReaderAutoTurnDeadline();
        return;
    }
    if (esp_timer_get_time() < s_auto_turn_due_us) {
        return;
    }
    ResetReaderAutoTurnDeadline();
    // 导航必须在重绘之外提交，否则会被尚未完成的重绘序号拦截。
    s_auto_turn_pending.store(true);
    if (!ScreenLvAsync(ExecuteReaderAutoTurn)) {
        s_auto_turn_pending.store(false);
        ESP_LOGW("BookAutoTurn", "operation=enqueue result=queue_full retry=next_interval");
    }
}

bool ReaderAutoTurnEnabled() {
    return s_auto_turn_enabled;
}

void SetReaderAutoTurnEnabled(bool enabled) {
    if (!enabled) {
        StopReaderAutoTurn();
        return;
    }
    s_auto_turn_enabled = true;
    s_auto_turn_ready = false;
    ResetReaderAutoTurnDeadline();
}

void StopReaderAutoTurn() {
    s_auto_turn_enabled = false;
    s_auto_turn_pending.store(false);
    s_auto_turn_ready = false;
}

void ResetReaderAutoTurnDeadline() {
    s_auto_turn_due_us = esp_timer_get_time() + static_cast<int64_t>(BookReaderPrefsAutoTurnSeconds()) * 1000000;
}

void ReaderAutoTurnPageMoved() {
    if (!s_auto_turn_enabled) {
        return;
    }
    ResetReaderAutoTurnDeadline();
    PowerPolicy::GetInstance().NotifyUserActivity();
}

void ReaderAutoTurnManualInput() {
    if (!s_auto_turn_enabled.load()) {
        return;
    }
    s_auto_turn_pending.store(false);
    ResetReaderAutoTurnDeadline();
}

static void ExecuteReaderAutoTurn(void*) {
    if (!s_auto_turn_pending.exchange(false)) {
        return;
    }
    if (!s_auto_turn_enabled.load() || AudiobookPrefsEnabled() || !AutoTurnReadingVisible() ||
        ReaderPageWorkPending() || TouchUiFingerIsDown() || TouchUiHasPendingEdges()) {
        ResetReaderAutoTurnDeadline();
        return;
    }
    RequestReaderNavigation(BookSession::NavigationKind::kDelta, 1);
}
