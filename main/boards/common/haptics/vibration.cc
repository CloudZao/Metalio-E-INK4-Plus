#include <atomic>
#include <mutex>
#include <esp_attr.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "vibration.h"
#include "infra/tasks/task_create.h"

static const char* TAG = "Vibration";
static constexpr uint32_t kPeriodUs = 20000;
static constexpr uint32_t kOnUs[] = {0, 14000, 18000, 20000};
static constexpr uint32_t kWorkerStackBytes = 4096;
static constexpr uint32_t kFeedbackReady = 1u;
static constexpr uint32_t kPulseDue = 2u;
static constexpr uint32_t kPwmDue = 4u;
static std::recursive_mutex s_mutex;
static VibrationConfig s_config{};
static esp_timer_handle_t s_pulse_timer = nullptr;
static esp_timer_handle_t s_pwm_timer = nullptr;
static TaskHandle_t s_worker = nullptr;
static std::atomic<uint32_t> s_pending_feedback{0}; // 零表示无请求，1..3 对应反馈档位
static int64_t s_drive_started_us = 0;
static int64_t s_pulse_until = 0;
static uint32_t s_pulse_id = 0; // 在同一驱动锁下分配，区分应用脉冲与后续系统反馈
static int64_t s_pwm_due = 0;
static uint8_t s_intensity = 1;
static std::atomic<bool> s_initialized{false};
static bool s_continuous = false;
static bool s_phase_on = false;

static void IRAM_ATTR TimerInterrupt(void* arg) {
    const bool pwm = reinterpret_cast<uintptr_t>(arg) != 0;
    BaseType_t higher_priority_woken = pdFALSE;
    xTaskNotifyFromISR(s_worker, pwm ? kPwmDue : kPulseDue, eSetBits, &higher_priority_woken);
    if (higher_priority_woken) {
        esp_timer_isr_dispatch_need_yield();
    }
}

static esp_err_t WriteOutput(bool on) {
    esp_err_t err;
    if (s_config.output == VibrationOutput::ExpandedPin) {
        err = s_config.write_expanded(on);
    } else {
        err = gpio_set_direction(s_config.gpio, GPIO_MODE_OUTPUT);
        if (err == ESP_OK) {
            err = gpio_set_level(s_config.gpio, on == s_config.active_high);
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "output failed on=%d code=%d", on, err);
    }
    return err;
}

static void StopOutput() {
    if (s_pwm_timer) {
        esp_timer_stop(s_pwm_timer);
    }
    s_pwm_due = 0;
    s_phase_on = false;
    WriteOutput(false);
}

static bool ArmTimer(esp_timer_handle_t timer, uint64_t delay_us) {
    esp_timer_stop(timer);
    const esp_err_t err = esp_timer_start_once(timer, delay_us);
    if (err == ESP_OK) {
        return true;
    }
    ESP_LOGE(TAG, "timer start failed code=%d", err);
    s_continuous = false;
    s_pulse_until = 0;
    StopOutput();
    return false;
}

static void ApplyDrive() {
    if (s_intensity == 0) {
        StopOutput();
        return;
    }
    s_phase_on = true;
    if (WriteOutput(true) != ESP_OK) {
        s_continuous = false;
        s_pulse_until = 0;
        StopOutput();
        return;
    }
    s_drive_started_us = esp_timer_get_time();
    if (s_config.drive == VibrationDrive::Pwm && s_intensity < 3) {
        s_pwm_due = s_drive_started_us + kOnUs[s_intensity];
        ArmTimer(s_pwm_timer, kOnUs[s_intensity]);
    } else if (s_pwm_timer) {
        esp_timer_stop(s_pwm_timer);
        s_pwm_due = 0;
    }
}

static void PulseEnd(void*) {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    if (!s_pulse_until) {
        return;
    }

    const int64_t remaining = s_pulse_until - esp_timer_get_time();
    if (remaining > 0) {
        ArmTimer(s_pulse_timer, remaining);
        return;
    }
    s_pulse_until = 0;
    if (!s_continuous) {
        StopOutput();
    }
}

static void PwmTick(void*) {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    if (!s_pwm_due || (!s_continuous && !s_pulse_until)) {
        return;
    }

    const int64_t now = esp_timer_get_time();
    if (!s_continuous && now >= s_pulse_until) {
        s_pulse_until = 0;
        StopOutput();
        return;
    }
    if (now < s_pwm_due) {
        ArmTimer(s_pwm_timer, s_pwm_due - now);
        return;
    }

    const int64_t elapsed = now - s_drive_started_us;
    const int64_t cycle_start = s_drive_started_us + elapsed / kPeriodUs * kPeriodUs;
    const bool on = elapsed % kPeriodUs < kOnUs[s_intensity];
    const int64_t next = cycle_start + (on ? kOnUs[s_intensity] : kPeriodUs);
    if (on != s_phase_on) {
        s_phase_on = on;
        if (WriteOutput(on) != ESP_OK) {
            s_continuous = false;
            s_pulse_until = 0;
            StopOutput();
            return;
        }
    }
    if (!s_continuous && esp_timer_get_time() >= s_pulse_until) {
        s_pulse_until = 0;
        StopOutput();
        return;
    }
    s_pwm_due = next;
    const int64_t remaining = next - esp_timer_get_time();
    ArmTimer(s_pwm_timer, remaining > 0 ? remaining : 1);
}

static void StartFeedback(void*) {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    const uint32_t pending = s_pending_feedback.exchange(0, std::memory_order_acq_rel);
    if (!pending) {
        return;
    }
    const unsigned level = static_cast<unsigned>(pending - 1u);
    Vibration_PulseFor(s_config.feedback_pulse_ms[level]);
}

static void VibrationWorker(void*) {
    for (;;) {
        uint32_t work = 0;
        xTaskNotifyWait(0, UINT32_MAX, &work, portMAX_DELAY);
        if (work & kPulseDue) {
            PulseEnd(nullptr);
        }
        if (work & kPwmDue) {
            PwmTick(nullptr);
        }
        if (work & kFeedbackReady) {
            StartFeedback(nullptr);
        }
    }
}

esp_err_t Vibration_Init(const VibrationConfig& config) {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    if (s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (config.feedback_pulse_ms[0] <= 0 || config.feedback_pulse_ms[1] <= 0 || config.feedback_pulse_ms[2] <= 0 ||
        config.pulse_ms <= 0 || (config.drive != VibrationDrive::Gpio && config.drive != VibrationDrive::Pwm) ||
        (config.output != VibrationOutput::DirectPin && config.output != VibrationOutput::ExpandedPin) ||
        (config.output == VibrationOutput::DirectPin && !GPIO_IS_VALID_OUTPUT_GPIO(config.gpio)) ||
        (config.output == VibrationOutput::ExpandedPin && !config.write_expanded)) {
        ESP_LOGE(TAG, "invalid output configuration");
        return ESP_ERR_INVALID_ARG;
    }
    s_config = config;
    if (config.output == VibrationOutput::DirectPin) {
        gpio_config_t gpio{};
        gpio.pin_bit_mask = 1ULL << config.gpio;
        gpio.mode = GPIO_MODE_OUTPUT;
        const esp_err_t err = gpio_config(&gpio);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "GPIO initialization failed code=%d", err);
            return err;
        }
        gpio_sleep_sel_dis(config.gpio);
    }
    const esp_err_t output_err = WriteOutput(false);
    if (output_err != ESP_OK) {
        return output_err;
    }
    const char* initialize_stage = "timer";
    esp_timer_create_args_t args{};
    const bool interrupt_output = config.output == VibrationOutput::ExpandedPin;
    args.callback = interrupt_output ? TimerInterrupt : PulseEnd;
    args.name = "vibe_pulse";
    args.dispatch_method = interrupt_output ? ESP_TIMER_ISR : ESP_TIMER_TASK;
    args.skip_unhandled_events = true;
    esp_err_t err = esp_timer_create(&args, &s_pulse_timer);
    if (err == ESP_OK && config.drive == VibrationDrive::Pwm) {
        args.callback = interrupt_output ? TimerInterrupt : PwmTick;
        args.arg = reinterpret_cast<void*>(1);
        args.name = "vibe_pwm";
        err = esp_timer_create(&args, &s_pwm_timer);
    }
    if (err == ESP_OK && config.output == VibrationOutput::ExpandedPin) {
        initialize_stage = "worker";
        if (FirmwareCreateTask(VibrationWorker, "vibe_output", kWorkerStackBytes, nullptr,
                               24, &s_worker, tskNO_AFFINITY, 0) != pdPASS) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err != ESP_OK) {
        if (s_pwm_timer) {
            esp_timer_delete(s_pwm_timer);
            s_pwm_timer = nullptr;
        }
        if (s_pulse_timer) {
            esp_timer_delete(s_pulse_timer);
        }
        s_pulse_timer = nullptr;
        ESP_LOG_LEVEL_LOCAL(err == ESP_ERR_NO_MEM ? ESP_LOG_WARN : ESP_LOG_ERROR, TAG,
                            "operation=initialize stage=%s code=%d", initialize_stage, err);
        return err;
    }
    s_initialized = true;
    ESP_LOGI(TAG, "ready drive=%d output=%d timer_dispatch=%s worker_prio=%u feedback_ms=%d,%d,%d",
             static_cast<int>(config.drive), static_cast<int>(config.output), interrupt_output ? "ISR" : "task",
             s_worker ? static_cast<unsigned>(uxTaskPriorityGet(s_worker)) : 0,
             config.feedback_pulse_ms[0], config.feedback_pulse_ms[1], config.feedback_pulse_ms[2]);
    return ESP_OK;
}

uint32_t Vibration_PulseFor(int duration_ms) {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    if (!s_initialized || s_continuous || s_intensity == 0) {
        return 0;
    }
    if (duration_ms <= 0) {
        duration_ms = s_config.pulse_ms;
    }
    s_pulse_until = esp_timer_get_time() + static_cast<int64_t>(duration_ms) * 1000;
    if (++s_pulse_id == 0) {
        ++s_pulse_id;
    }
    ApplyDrive();
    if (s_pulse_until) {
        // 以开启命令完成为脉宽起点，取锁与写入等待不占用有效反馈时长。
        s_pulse_until = s_drive_started_us + static_cast<int64_t>(duration_ms) * 1000;
        const int64_t remaining = s_pulse_until - esp_timer_get_time();
        if (remaining > 0) {
            ArmTimer(s_pulse_timer, remaining);
        } else {
            s_pulse_until = 0;
            StopOutput();
        }
    }
    return s_pulse_until ? s_pulse_id : 0;
}

void Vibration_CancelPulse(uint32_t pulse_id) {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    if (pulse_id && pulse_id == s_pulse_id && s_pulse_until && !s_continuous) {
        Vibration_Set(false);
    }
}

bool Vibration_PulseActive(void) {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    return s_pulse_until != 0;
}

void Vibration_Set(bool on) {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    if (!s_initialized) {
        return;
    }
    if (!on) {
        s_pending_feedback.store(0, std::memory_order_release);
    }
    esp_timer_stop(s_pulse_timer);
    s_pulse_until = 0;
    s_continuous = on && s_intensity != 0;
    if (s_continuous) {
        ApplyDrive();
    } else {
        StopOutput();
    }
}

void Vibration_SetIntensity(uint8_t level) {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    s_intensity = level > 3 ? 3 : level;
    if (!s_initialized) {
        return;
    }
    if (s_continuous || s_pulse_until) {
        ApplyDrive();
    } else if (!s_intensity) {
        StopOutput();
    }
}

uint8_t Vibration_GetIntensity() {
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    return s_intensity;
}

void Vibration_PulseFeedback(uint8_t level) {
    if (!s_initialized.load(std::memory_order_acquire)) {
        return;
    }
    level = level <= 2 ? level : 0;
    if (s_worker) {
        s_pending_feedback.store(level + 1u, std::memory_order_release);
        xTaskNotify(s_worker, kFeedbackReady, eSetBits);
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(s_mutex);
    Vibration_PulseFor(s_config.feedback_pulse_ms[level]);
}
