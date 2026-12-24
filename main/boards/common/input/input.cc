#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <esp_log.h>
#include <esp_timer.h>
#include "input.h"

static std::atomic<InputActivityCallback> s_activity_callback{nullptr};
static std::atomic<bool> s_standby{false};
struct StandbyPress {
    int64_t down_us;
    int64_t up_us;
};

static portMUX_TYPE s_press_lock = portMUX_INITIALIZER_UNLOCKED;
static StandbyPress s_presses[InputKeyCount] = {};
static std::atomic<unsigned> s_sampling_pause_depth{0};  // 作用域共同持有的采样暂停引用

InputSamplingPause::InputSamplingPause() {
    s_sampling_pause_depth.fetch_add(1, std::memory_order_acq_rel);
}

InputSamplingPause::~InputSamplingPause() {
    s_sampling_pause_depth.fetch_sub(1, std::memory_order_acq_rel);
}

bool InputSamplingPaused() {
    return s_sampling_pause_depth.load(std::memory_order_acquire) != 0;
}

static std::atomic<bool> s_overflow{false};  // 界面需取消遗失的松手手势
static QueueHandle_t InputQueue() {
    static StaticQueue_t control;
    static uint8_t storage[32 * sizeof(InputEvent)];
    static QueueHandle_t queue = xQueueCreateStatic(32, sizeof(InputEvent), storage, &control);
    return queue;
}

void InputSetActivityCallback(InputActivityCallback callback) {
    s_activity_callback.store(callback, std::memory_order_release);
}

void InputSetStandby(bool standby) {
    if (standby) {
        portENTER_CRITICAL(&s_press_lock);
        for (auto& press : s_presses) {
            press = {};
        }
        portEXIT_CRITICAL(&s_press_lock);
    }
    s_standby.store(standby, std::memory_order_release);
}

bool InputIsStandby() {
    return s_standby.load(std::memory_order_acquire);
}

bool InputHasStandbyKey() {
    bool pending = false;
    portENTER_CRITICAL(&s_press_lock);
    for (const auto& press : s_presses) {
        pending |= press.down_us != 0;
    }
    portEXIT_CRITICAL(&s_press_lock);
    return pending;
}

bool InputTakeStandbyPress(InputKey key, int64_t* held_us) {
    if (static_cast<unsigned>(key) >= InputKeyCount || held_us == nullptr) {
        return false;
    }
    portENTER_CRITICAL(&s_press_lock);
    const StandbyPress press = s_presses[key];
    s_presses[key] = {};
    portEXIT_CRITICAL(&s_press_lock);
    if (!press.down_us) {
        return false;
    }
    *held_us = (press.up_us ? press.up_us : esp_timer_get_time()) - press.down_us;
    return true;
}

bool InputPostEvent(InputKey key, InputAction action) {
    // 先记录边沿，待机收尾期间完成的按压也能按实际时长分发。
    if ((action == InputPressDown || action == InputPressUp) &&
        static_cast<unsigned>(key) < InputKeyCount && InputIsStandby()) {
        const int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s_press_lock);
        auto& press = s_presses[key];
        if (action == InputPressDown) {
            press = {now, 0};
        } else if (press.down_us && !press.up_us) {
            press.up_us = now;
        }
        portEXIT_CRITICAL(&s_press_lock);
    }
    if (auto callback = s_activity_callback.load(std::memory_order_acquire)) {
        callback(key, action);
    }
    const InputEvent event{key, action};
    if (xQueueSend(InputQueue(), &event, 0) == pdTRUE) {
        return true;
    }
    if (!s_overflow.exchange(true)) {
        ESP_LOGW("Input", "operation=enqueue result=full; gestures will be cancelled");
    }
    return false;
}

bool InputTakeEvent(InputEvent* event) {
    return event && xQueueReceive(InputQueue(), event, 0) == pdTRUE;
}

bool InputTakeOverflow() {
    return s_overflow.exchange(false);
}
