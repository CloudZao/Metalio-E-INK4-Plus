#include <atomic>
#include <cstring>
#include <mutex>
#include <optional>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "book_audiobook_ctrl.h"
#include "book_settings_sheet.h"
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "assets/lang_screen.h"
#include "business/audiobook/audiobook_prefs.h"
#include "business/audiobook/audiobook_preview.h"
#include "business/audiobook/audiobook_session.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/reader/book_auto_turn.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/standby/standby_screen.h"
#include "ui/common/widgets/screen_common.h"

static std::atomic<bool> s_next_page_requested{false};
static std::atomic<bool> s_wanted{false};
static std::mutex s_page_mutex;
static std::string s_page_text;
static bool s_auto_turn_queued = false;
static std::atomic<bool> s_page_ready{false};
static std::atomic<bool> s_auto_turn_failed{false};
static std::atomic<int64_t> s_sleep_until_us{0};
static std::optional<PowerNeedHold> s_standby_hold;
static int64_t s_last_listen_activity_us = 0;
static bool s_preview_mode = false;
static bool s_voice_picker_hold = false;
static bool s_resume_after_voice_picker = false;
static bool s_restart_pending = false;
static int64_t s_restart_at = 0;
static std::string s_preview_voice;
static AudiobookPreviewRequest s_preview_result;

static void ClearPreviewState(bool stop_preview = true) {
    if (stop_preview) {
        AudiobookPreviewStop();
    }
    s_preview_mode = false;
    s_preview_voice.clear();
    s_preview_result.reset();
}

static void ScheduleRestart(int64_t delay_us = 0) {
    s_restart_pending = true;
    s_restart_at = esp_timer_get_time() + delay_us;
}

static void ClearPlaybackIntent() {
    s_restart_pending = false;
    s_voice_picker_hold = false;
    s_resume_after_voice_picker = false;
    ClearPreviewState(false);
}

static bool AudiobookReaderVisible() {
    const auto& st = Book_State();
    return st.reader.read_scr && lv_obj_is_valid(st.reader.read_scr) && lv_screen_active() == st.reader.read_scr &&
           !StandbyPresentation::IsActive() && st.reader.session && st.reader.session->IsOpen() &&
           !st.reader.opening.load() && !st.reader.standby_paused && !st.reader.deferred_cleanup;
}

static bool AudiobookSleepExpired() {
    const int64_t until_us = s_sleep_until_us.load(std::memory_order_acquire);
    return until_us > 0 && esp_timer_get_time() >= until_us;
}

static void DisarmAudiobookSleep() {
    s_sleep_until_us.store(0, std::memory_order_release);
}

static void ArmAudiobookSleep() {
    const int minutes = AudiobookPrefsTimerMinutes();
    if (minutes <= 0) {
        DisarmAudiobookSleep();
        return;
    }
    s_sleep_until_us.store(esp_timer_get_time() + static_cast<int64_t>(minutes) * 60 * 1000000,
                           std::memory_order_release);
}

static void SyncAudiobookStandbyHold() {
    const bool busy = AudiobookSessionIsActive() || !AudiobookSessionSettled() ||
                      s_restart_pending || s_preview_mode || s_voice_picker_hold;
    const bool hold = busy && AudiobookPrefsEnabled() && AudiobookReaderVisible() && !AudiobookSleepExpired();
    if (hold) {
        const int64_t now = esp_timer_get_time();
        if (!s_standby_hold) {
            s_standby_hold.emplace(PowerNeed::StandbyInhibit);
        }
        // 听书期间不累计无操作待机时间。
        if (s_last_listen_activity_us == 0 || now - s_last_listen_activity_us >= 1000000) {
            PowerPolicy::GetInstance().NotifyUserActivity();
            s_last_listen_activity_us = now;
        }
        return;
    }
    if (s_standby_hold) {
        s_standby_hold.reset();
        s_last_listen_activity_us = 0;
    }
}

static void CapturePageText() {
    const auto& st = Book_State();
    auto text = st.reader.session ? AudiobookCollectPageText(st.reader.session->CurrentPageData()) : std::string();
    std::lock_guard<std::mutex> lock(s_page_mutex);
    s_page_text = std::move(text);
}

static std::string GetPageTextFromWorker() {
    std::lock_guard<std::mutex> lock(s_page_mutex);
    return s_page_text;
}

static bool StillWanted() {
    return s_wanted.load() && !AudiobookSleepExpired();
}

static bool RequestNextPageFromWorker() {
    s_page_ready.store(false);
    s_auto_turn_failed.store(false);
    s_next_page_requested.store(true);
    return true;
}

static bool WaitPageReadyFromWorker() {
    const int64_t deadline = esp_timer_get_time() + 20000000;
    while (StillWanted() && AudiobookSessionIsActive() && !s_auto_turn_failed.load()) {
        if (s_page_ready.load()) {
            return true;
        }
        if (esp_timer_get_time() >= deadline) {
            ESP_LOGE(TAG, "operation=listen_page result=timeout");
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

static bool AudiobookErrorLooksLikeNetwork(const char* err) {
    if (err == nullptr || err[0] == '\0') {
        return false;
    }
    return std::strcmp(err, "network not ready") == 0 || std::strcmp(err, "disconnected") == 0 ||
           std::strcmp(err, "ws connect failed") == 0 || std::strcmp(err, "transport error") == 0 ||
           std::strcmp(err, "synthesize timeout") == 0 || std::strcmp(err, "synthesis send failed") == 0;
}

/** @brief 听书会话刚进入断网类 Error 时弹一次网络提示 toast。 */
static void MaybeToastAudiobookNetworkError() {
    static bool s_error_toasted = false;
    const auto state = AudiobookSessionGetState();
    if (state != AudiobookSessionState::Error) {
        s_error_toasted = false;
        return;
    }
    if (s_error_toasted) {
        return;
    }
    s_error_toasted = true;
    if (!AudiobookErrorLooksLikeNetwork(AudiobookSessionLastError())) {
        return;
    }
    ScreenShowToast(LangString_OTA_CHECK_FAILED);
}

static void StartSessionIfNeeded(bool force = false) {
    if (!AudiobookPrefsEnabled() || !AudiobookReaderVisible() || AudiobookSleepExpired()) {
        return;
    }
    if (s_preview_mode || s_voice_picker_hold || (!force && AudiobookSessionIsActive())) {
        return;
    }
    if (!AudiobookSessionSettled() || !AudiobookPreviewSettled()) {
        s_restart_pending = true;
        return;
    }
    if (s_sleep_until_us.load(std::memory_order_acquire) == 0 && AudiobookPrefsTimerMinutes() > 0) {
        ArmAudiobookSleep();
    }
    CapturePageText();
    s_wanted.store(true);
    AudiobookSessionStart(GetPageTextFromWorker, RequestNextPageFromWorker, WaitPageReadyFromWorker, StillWanted);
}

void BookAudiobookApplyEnabled(bool enabled) {
    if (AudiobookPrefsEnabled() != enabled && !AudiobookPrefsSetEnabled(enabled)) {
        ScreenShowToast(LangString_COMMON_SAVE_FAILED);
    }
    ResetReaderAutoTurnDeadline();
    if (!enabled) {
        s_wanted.store(false);
        s_next_page_requested.store(false);
        s_auto_turn_queued = false;
        ClearPlaybackIntent();
        AudiobookPreviewStop();
        AudiobookSessionForgetPosition();
        DisarmAudiobookSleep();
        AudiobookSessionStop();
        SyncAudiobookStandbyHold();
        return;
    }
    if (s_voice_picker_hold) {
        s_resume_after_voice_picker = true;
    }
    ArmAudiobookSleep();
    SyncAudiobookStandbyHold();
    StartSessionIfNeeded();
}

void BookAudiobookNotifyPageChanged(bool from_audiobook_auto) {
    if (!AudiobookPrefsEnabled()) {
        return;
    }
    CapturePageText();
    if (from_audiobook_auto && s_auto_turn_queued) {
        s_auto_turn_queued = false;
        s_page_ready.store(true, std::memory_order_release);
        return;
    }
    s_auto_turn_queued = false;
    s_next_page_requested.store(false);
    AudiobookPreviewStop();
    AudiobookSessionForgetPosition();
    AudiobookSessionStop();
    if (s_preview_mode) {
        ClearPreviewState(false);
    }
    // 手动翻页时旧会话仍可能 Active；必须强制 Start，否则 generation 作废后无人重开。
    StartSessionIfNeeded(true);
}

void BookAudiobookLeaveReader() {
    s_wanted.store(false);
    s_next_page_requested.store(false);
    s_auto_turn_queued = false;
    s_page_ready.store(false);
    ClearPlaybackIntent();
    AudiobookPreviewStop();
    AudiobookSessionForgetPosition();
    DisarmAudiobookSleep();
    AudiobookSessionStop();
    s_standby_hold.reset();
    s_last_listen_activity_us = 0;
}

void BookAudiobookMaybeResume() {
    SyncAudiobookStandbyHold();
    StartSessionIfNeeded();
}

void BookAudiobookOnTimerChanged() {
    if (!AudiobookPrefsEnabled() || !AudiobookReaderVisible()) {
        DisarmAudiobookSleep();
        SyncAudiobookStandbyHold();
        return;
    }
    ArmAudiobookSleep();
    SyncAudiobookStandbyHold();
}

void BookAudiobookOnSettingsChanged() {
    if (s_preview_mode) {
        // 音色页或试听中改语速：重拉预览；听书等退出列表再续。
        BookAudiobookPreviewVoice(AudiobookPrefsVoiceSnapshot().c_str());
        return;
    }
    if (s_voice_picker_hold || (!AudiobookSessionIsActive() && !s_restart_pending)) {
        return;
    }
    AudiobookSessionPreservePosition();
    AudiobookSessionStop();
    ScheduleRestart(400000);
}

void BookAudiobookOnVoicePickerOpened() {
    if (s_voice_picker_hold) {
        return;
    }
    s_wanted.store(false);
    s_voice_picker_hold = true;
    if (AudiobookSessionIsActive() || s_restart_pending) {
        s_resume_after_voice_picker = true;
        AudiobookSessionPreservePosition();
        AudiobookSessionStop();
        s_restart_pending = false;
    } else {
        s_resume_after_voice_picker = false;
    }
}

void BookAudiobookOnVoicePickerClosed() {
    if (!s_voice_picker_hold) {
        return;
    }
    ClearPreviewState();
    const bool resume =
        s_resume_after_voice_picker && AudiobookReaderVisible() && !AudiobookSleepExpired() && AudiobookPrefsEnabled();
    s_voice_picker_hold = false;
    s_resume_after_voice_picker = false;
    if (resume) {
        ScheduleRestart();
    }
}

void BookAudiobookPreviewVoice(const char* per) {
    if (!AudiobookReaderVisible() || !s_voice_picker_hold) {
        return;
    }
    s_wanted.store(false);
    s_preview_mode = true;
    AudiobookPreviewStop();
    AudiobookSessionStop();
    s_restart_pending = false;
    s_preview_voice = per ? per : AudiobookPrefsVoiceSnapshot();
    s_restart_at = esp_timer_get_time() + 300000;
    ScreenShowToast(LangString_BOOK_LOADING);
}

void BookAudiobookPoll() {
    const bool wanted = AudiobookPrefsEnabled() && AudiobookReaderVisible() && !AudiobookSleepExpired() &&
                        !s_preview_mode && !s_voice_picker_hold;
    s_wanted.store(wanted);
    if (s_next_page_requested.load() && !s_auto_turn_queued) {
        if (!wanted || !AudiobookSessionIsActive() || !AudiobookSessionWantsResume()) {
            s_next_page_requested.store(false);
            s_auto_turn_failed.store(true);
        } else if (!ReaderPageWorkPending() && !ReaderWorkersBusy() &&
                   !Book_State().reader.layout_again && !Book_State().reader.prefs_reopen_pending &&
                   s_reader_paint.seq.load() == s_reader_paint.done.load()) {
            auto& st = Book_State();
            const bool accepted = st.reader.session->HasNextPage() && QueueReaderPageTurn(1);
            s_auto_turn_queued = accepted && ReaderPageWorkPending();
            s_next_page_requested.store(accepted && !s_auto_turn_queued);
            s_auto_turn_failed.store(!accepted);
        }
    }
    MaybeToastAudiobookNetworkError();
    if (AudiobookPrefsEnabled() && AudiobookSleepExpired()) {
        BookAudiobookApplyEnabled(false);
        if (Book_State().reader.read_chrome == BookUiState::ReadChrome::kSettings) {
            RequestSettingsSheetPaint();
        }
        return;
    }
    // 任意路径关掉音色页（含切 tab / 关 sheet）都在此收尾并续播。
    if (s_voice_picker_hold && !BookAudiobookVoicePickerOpen()) {
        BookAudiobookOnVoicePickerClosed();
    }
    if (s_preview_mode) {
        const bool picker_visible =
            AudiobookReaderVisible() && Book_State().reader.read_chrome == BookUiState::ReadChrome::kSettings &&
            BookAudiobookVoicePickerOpen();
        if (!picker_visible) {
            ClearPreviewState();
        } else if (!s_preview_voice.empty() && esp_timer_get_time() >= s_restart_at &&
                   AudiobookSessionSettled() && AudiobookPreviewSettled()) {
            s_preview_result = AudiobookPreviewPlay(s_preview_voice.c_str(), AudiobookPrefsSpeed());
            if (!s_preview_result) {
                ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
            }
            s_preview_voice.clear();
        }
    }
    if (s_preview_result && s_preview_result->completed.load(std::memory_order_acquire)) {
        if (!s_preview_result->ok) {
            // 取消/切音色打断不弹失败；网络类沿用统一断网文案。
            if (std::strcmp(s_preview_result->error, "cancelled") != 0) {
                const bool network = AudiobookErrorLooksLikeNetwork(s_preview_result->error) ||
                                     std::strcmp(s_preview_result->error, "preview open failed") == 0 ||
                                     std::strncmp(s_preview_result->error, "HTTP ", 5) == 0;
                ScreenShowToast(network ? LangString_OTA_CHECK_FAILED
                                        : LangString_BOOK_AUDIOBOOK_PREVIEW_FAIL);
            }
        }
        s_preview_result.reset();
    }
    if (s_restart_pending && !s_preview_mode && esp_timer_get_time() >= s_restart_at &&
        AudiobookSessionSettled() && AudiobookPreviewSettled()) {
        s_restart_pending = false;
        StartSessionIfNeeded();
    }
    SyncAudiobookStandbyHold();
}
