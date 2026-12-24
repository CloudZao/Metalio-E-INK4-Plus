#include <new>
#include <esp_err.h>
#include <esp_log.h>
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "page_lifecycle.h"

static UiPageLifecycle* s_pages = nullptr; // 仅由UI任务维护，实例由页面所有者持有
static lv_obj_t* s_details_screen = nullptr; // 持有显示锁时标记回填所在屏幕
UiPageLifecycle* UiPageLifecycle::rebuild_owner_ = nullptr;
static ScreenPaintCoalesce s_page_rebuild;
static constexpr uint32_t kDetailsTimeoutMs = 10000;

void UiPageLifecycle::Bind(lv_obj_t* root, UiPageHooks hooks, bool overlay) {
    Unbind();
    if (!root) {
        return;
    }
    root_ = root;
    hooks_ = hooks;
    overlay_ = overlay;
    paused_ = false;
    last_update_ = lv_tick_get();
    active_.store(true, std::memory_order_release);
    next_ = s_pages;
    s_pages = this;
    lv_obj_add_event_cb(root, OnEvent, LV_EVENT_ALL, this);
}

void UiPageLifecycle::Unbind() {
    CancelRebuild();
    active_.store(false, std::memory_order_release);
    generation_.fetch_add(1, std::memory_order_acq_rel);
    if (!root_) {
        return;
    }
    lv_obj_remove_event_cb_with_user_data(root_, OnEvent, this);
    root_ = nullptr;
    auto** link = &s_pages;
    while (*link && *link != this) {
        link = &(*link)->next_;
    }
    if (*link) {
        *link = next_;
    }
    next_ = nullptr;
    hooks_ = {};
}

uint32_t UiPageLifecycle::Generation() const {
    return generation_.load(std::memory_order_acquire);
}

bool UiPageLifecycle::IsCurrent(uint32_t generation) const {
    return active_.load(std::memory_order_acquire) && generation == Generation();
}

void UiPageLifecycle::RequestRebuild(bool immediate) {
    if (!root_ || !hooks_.rebuild || (!immediate && root_ != lv_screen_active())) {
        return;
    }
    CancelDetails();
    rebuild_pending_ = true;
    if (paused_) {
        return;
    }
    if (immediate && EpdTryBeginUiRender()) {
        if (rebuild_owner_ == this) {
            rebuild_owner_ = nullptr;
            ScreenPaintCoalesceReset(&s_page_rebuild);
        }
        struct RenderGuard {
            ~RenderGuard() { EpdEndUiRender(); }
        } guard;
        BuildPage();
        return;
    }
    rebuild_owner_ = this;
    s_page_rebuild.paint = RunQueuedRebuild;
    ScreenPaintCoalesceRequest(&s_page_rebuild);
}

void UiPageLifecycle::RunQueuedRebuild() {
    auto* page = rebuild_owner_;
    rebuild_owner_ = nullptr;
    if (page && page->root_ == lv_screen_active() && !page->paused_) {
        page->BuildPage();
    }
}

void UiPageLifecycle::BuildPage() {
    rebuild_pending_ = false;
    try {
        hooks_.rebuild();
    } catch (const std::bad_alloc&) {
        ESP_LOGE("PageLifecycle", "operation=rebuild result=no_memory");
    }
}

void UiPageLifecycle::CancelRebuild() {
    if (rebuild_owner_ == this) {
        rebuild_owner_ = nullptr;
        ScreenPaintCoalesceReset(&s_page_rebuild);
    }
    rebuild_pending_ = false;
    CancelDetails();
}

void UiPageLifecycle::DeferDetails(void (*load)(), void (*cancel)()) {
    if (!root_ || !load || paused_) {
        return;
    }
    load_details_ = load;
    cancel_details_ = cancel;
    details_sequence_ = 0;
    details_requested_ = lv_tick_get();
}

void UiPageLifecycle::CancelDetails() {
    const auto cancel = cancel_details_;
    load_details_ = nullptr;
    cancel_details_ = nullptr;
    details_sequence_ = 0;
    if (cancel) {
        cancel();
    }
}

bool UiPageLifecycle::IsVisibleOn(lv_obj_t* screen) const {
    return root_ && (root_ == screen ||
                     (overlay_ && lv_obj_get_screen(root_) == screen && lv_obj_is_visible(root_)));
}

void UiPageLifecycle::MarkDetails(lv_obj_t* object) {
    if (object && lv_obj_get_screen(object) == lv_screen_active() && lv_obj_is_visible(object)) {
        s_details_screen = lv_screen_active();
    }
}

bool UiPageLifecycle::HasPendingDetailsFrame(lv_obj_t* root) {
    return root && s_details_screen == root;
}

void UiPageLifecycle::FrameSubmitted(lv_obj_t* root, uint32_t sequence) {
    s_details_screen = nullptr;
    if (!sequence) {
        return;
    }
    for (auto* page = s_pages; page; page = page->next_) {
        if (page->load_details_ && !page->details_sequence_ && !page->paused_ && page->IsVisibleOn(root)) {
            page->details_sequence_ = sequence;
        }
    }
}

void UiPageLifecycle::PollDetails() {
    if (!load_details_) {
        return;
    }
    if (details_sequence_) {
        const auto stats = EpdGetStats();
        if (static_cast<int32_t>(stats.completed - details_sequence_) >= 0) {
            if (stats.last_error == ESP_OK) {
                const auto load = load_details_;
                load_details_ = nullptr;
                load();
            } else {
                CancelDetails();
            }
            return;
        }
    }
    if (lv_tick_elaps(details_requested_) >= kDetailsTimeoutMs) {
        ESP_LOGW("PageLifecycle", "operation=load_details result=refresh_timeout seq=%u",
                 static_cast<unsigned>(details_sequence_));
        CancelDetails();
    }
}

void UiPageLifecycle::OnEvent(lv_event_t* event) {
    auto* page = static_cast<UiPageLifecycle*>(lv_event_get_user_data(event));
    if (lv_event_get_target(event) != page->root_) {
        return;
    }
    const auto code = lv_event_get_code(event);
    if (code == LV_EVENT_SCREEN_UNLOADED || code == LV_EVENT_DELETE) {
        if (page->active_.exchange(false, std::memory_order_acq_rel)) {
            page->CancelRebuild();
            page->generation_.fetch_add(1, std::memory_order_acq_rel);
            if (page->hooks_.leave) {
                page->hooks_.leave();
            }
        }
        if (code == LV_EVENT_DELETE && page->root_ == lv_event_get_target(event)) {
            page->Unbind();
        }
    } else if (code == LV_EVENT_SCREEN_LOADED) {
        page->active_.store(true, std::memory_order_release);
    }
}

void UiPageLifecycle::Poll(bool navigation_pending) {
    const uint32_t now = lv_tick_get();
    for (auto* page = s_pages; page;) {
        auto* next = page->next_;
        if (page->active_.load(std::memory_order_acquire) && !page->paused_ &&
            page->IsVisibleOn(lv_screen_active())) {
            try {
                if (!navigation_pending) {
                    page->PollDetails();
                }
                if (page->hooks_.update && page->hooks_.update_ms && now - page->last_update_ >= page->hooks_.update_ms) {
                    page->last_update_ = now;
                    page->hooks_.update();
                }
            } catch (const std::bad_alloc&) {
                ESP_LOGE("PageLifecycle", "operation=update result=no_memory");
            }
        }
        page = next;
    }
}

void UiPageLifecycle::NotifyPower(UiPagePowerEvent event) {
    for (auto* page = s_pages; page;) {
        auto* next = page->next_;
        if (page->active_.load(std::memory_order_acquire)) {
            if (event == UiPagePowerEvent::PauseViews) {
                page->paused_ = true;
                const bool retry = page->rebuild_pending_ || (page->hooks_.rebuild && page->cancel_details_);
                page->CancelRebuild();
                page->rebuild_pending_ = retry;
            } else if (event == UiPagePowerEvent::ResumeViews) {
                page->paused_ = false;
            }
            if (page->hooks_.power) {
                page->hooks_.power(event);
            }
            if (event == UiPagePowerEvent::FinishResume && page->rebuild_pending_) {
                page->RequestRebuild();
            }
        }
        page = next;
    }
}
