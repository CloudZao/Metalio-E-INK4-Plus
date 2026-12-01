#include <climits>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include "boards/common/power/power_hw.h"
#include "power_policy_priv.h"

static constexpr const char* TAG = "PowerCpu";
static constexpr int kCpuFrequencies[][3] = {
    BOARD_CPU_PERFORMANCE_MHZ,
    BOARD_CPU_NORMAL_MHZ,
    BOARD_CPU_SAVING_MHZ,
};
static constexpr const char* kCpuStateNames[] = {"special", "active", "idle"};
static_assert(BOARD_CPU_MODE_DEFAULT >= 0 && BOARD_CPU_MODE_DEFAULT < 3);
static_assert(BOARD_CPU_ACTIVE_HOLD_MS > 0);
static_assert([] {
    for (const auto& mode : kCpuFrequencies) {
        if (mode[0] < mode[1] || mode[1] < mode[2] || mode[2] <= 0) {
            return false;
        }
    }
    return true;
}(), "CPU频率须满足特定场景不低于活跃、活跃不低于空闲");

static StaticSemaphore_t s_cpu_mutex_storage;
static SemaphoreHandle_t s_cpu_mutex = xSemaphoreCreateMutexStatic(&s_cpu_mutex_storage);
static PowerCpuMode s_cpu_mode = static_cast<PowerCpuMode>(BOARD_CPU_MODE_DEFAULT);
static PowerCpuState s_cpu_state = PowerCpuState::Special;
static uint32_t s_cpu_work_refs[2]{};
static uint32_t s_cpu_keys = 0;
static bool s_cpu_touch = false;
static bool s_cpu_policy_scene = true; // 初始化完成前保持启动频率
static int64_t s_cpu_active_until_us = 0;
static int s_cpu_applied_mhz = 0;
static esp_timer_handle_t s_cpu_idle_timer = nullptr;

static void LogCpuReferenceError(bool acquire, unsigned state, uint32_t refs) {
    ESP_LOGE(TAG, "operation=cpu_work acquire=%d state=%u refs=%u", acquire, state, static_cast<unsigned>(refs));
}

static PowerCpuMode NormalizeCpuMode(PowerCpuMode mode) {
    if (static_cast<unsigned>(mode) >= 3) {
        return static_cast<PowerCpuMode>(BOARD_CPU_MODE_DEFAULT);
    }
    return mode;
}

static PowerCpuState EvaluateCpuStateLocked() {
    if (s_cpu_policy_scene || s_cpu_work_refs[0] != 0) {
        return PowerCpuState::Special;
    }
    if (s_cpu_work_refs[1] != 0 || s_cpu_touch || s_cpu_keys != 0 ||
        esp_timer_get_time() < s_cpu_active_until_us) {
        return PowerCpuState::Active;
    }
    return PowerCpuState::Idle;
}

static esp_err_t ApplyCpuStateLocked() {
    const auto next = EvaluateCpuStateLocked();
    const int mhz = kCpuFrequencies[static_cast<unsigned>(s_cpu_mode)][static_cast<unsigned>(next)];
    if (s_cpu_state != next) {
        ESP_LOGD(TAG, "state=%u mode=%u target_mhz=%d", static_cast<unsigned>(next),
                 static_cast<unsigned>(s_cpu_mode), mhz);
        s_cpu_state = next;
    }
    if (s_cpu_applied_mhz == mhz) {
        return ESP_OK;
    }
    // 状态变更与硬件定频共用一把锁，旧降频无法越过更新的升频申请。
    const esp_err_t result = power_hw_cpu_freq_set(mhz);
    if (result == ESP_OK) {
        s_cpu_applied_mhz = mhz;
        ESP_LOGI(TAG, "state=%s target=%dMHz actual=%dMHz", kCpuStateNames[static_cast<unsigned>(next)], mhz,
                 power_hw_cpu_freq_get());
    }
    return result;
}

static void ExtendCpuActivityLocked() {
    s_cpu_active_until_us = esp_timer_get_time() + static_cast<int64_t>(BOARD_CPU_ACTIVE_HOLD_MS) * 1000;
    if (s_cpu_idle_timer != nullptr) {
        esp_timer_stop(s_cpu_idle_timer);
        if (s_cpu_touch || s_cpu_keys != 0 || s_cpu_work_refs[1] != 0) {
            return;
        }
        const auto result = esp_timer_start_once(s_cpu_idle_timer, static_cast<uint64_t>(BOARD_CPU_ACTIVE_HOLD_MS) * 1000);
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "idle timer arm code=%d; policy tick fallback", static_cast<int>(result));
        }
    }
}

static void CpuIdleTimer(void*) {
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    ApplyCpuStateLocked();
    xSemaphoreGive(s_cpu_mutex);
}

void PowerPolicyCpuInit(PowerCpuMode mode) {
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    s_cpu_mode = NormalizeCpuMode(mode);
    if (s_cpu_idle_timer == nullptr) {
        const esp_timer_create_args_t args = {
            .callback = CpuIdleTimer,
            .arg = nullptr,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "cpu_idle",
            .skip_unhandled_events = true,
        };
        const auto result = esp_timer_create(&args, &s_cpu_idle_timer);
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "idle timer unavailable code=%d; use policy tick", static_cast<int>(result));
        }
    }
    ExtendCpuActivityLocked();
    ApplyCpuStateLocked();
    xSemaphoreGive(s_cpu_mutex);
}

bool PowerPolicyCpuSetMode(PowerCpuMode mode) {
    mode = NormalizeCpuMode(mode);
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    const bool changed = mode != s_cpu_mode;
    s_cpu_mode = mode;
    ApplyCpuStateLocked();
    if (changed) {
        ESP_LOGI(TAG, "mode=%u", static_cast<unsigned>(mode));
    }
    xSemaphoreGive(s_cpu_mutex);
    return changed;
}

void PowerPolicyCpuSetPolicyScene(bool held) {
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    s_cpu_policy_scene = held;
    ApplyCpuStateLocked();
    xSemaphoreGive(s_cpu_mutex);
}

PowerCpuMode PowerPolicy::GetCpuMode() const {
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    const auto mode = s_cpu_mode;
    xSemaphoreGive(s_cpu_mutex);
    return mode;
}

PowerCpuSnapshot PowerPolicy::GetCpuSnapshot() const {
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    const PowerCpuSnapshot snapshot{
        s_cpu_mode, s_cpu_state,
        kCpuFrequencies[static_cast<unsigned>(s_cpu_mode)][static_cast<unsigned>(s_cpu_state)],
        power_hw_cpu_freq_get(),
    };
    xSemaphoreGive(s_cpu_mutex);
    return snapshot;
}

void PowerPolicy::NotifyCpuActivity() {
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    ExtendCpuActivityLocked();
    ApplyCpuStateLocked();
    xSemaphoreGive(s_cpu_mutex);
}

void PowerPolicy::NotifyTouchPressed(bool pressed) {
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    const bool changed = pressed != s_cpu_touch;
    if (changed) {
        s_cpu_touch = pressed;
        ExtendCpuActivityLocked();
        ApplyCpuStateLocked();
    }
    xSemaphoreGive(s_cpu_mutex);
}

void PowerPolicy::NotifyKeyActivity(InputKey key, InputAction action) {
    if (static_cast<unsigned>(key) >= InputKeyCount) {
        return;
    }
    const uint32_t bit = uint32_t{1} << static_cast<unsigned>(key);
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    if (action == InputPressDown) {
        s_cpu_keys |= bit;
    } else if (action == InputPressUp || action == InputCancel) {
        s_cpu_keys &= ~bit;
    }
    ExtendCpuActivityLocked();
    ApplyCpuStateLocked();
    xSemaphoreGive(s_cpu_mutex);
    if (action != InputPressUp && action != InputCancel) {
        NotifyUserActivity();
    }
}

esp_err_t PowerPolicy::AcquireCpuWork(PowerCpuState state, bool& acquired) {
    acquired = false;
    const auto index = static_cast<unsigned>(state);
    if (index >= 2) {
        LogCpuReferenceError(true, index, 0);
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    if (s_cpu_work_refs[index] == UINT32_MAX) {
        xSemaphoreGive(s_cpu_mutex);
        LogCpuReferenceError(true, index, UINT32_MAX);
        return ESP_ERR_INVALID_STATE;
    }
    ++s_cpu_work_refs[index];
    acquired = true;
    const auto result = ApplyCpuStateLocked();
    xSemaphoreGive(s_cpu_mutex);
    return result;
}

void PowerPolicy::ReleaseCpuWork(PowerCpuState state) {
    const auto index = static_cast<unsigned>(state);
    if (index >= 2) {
        LogCpuReferenceError(false, index, 0);
        return;
    }
    xSemaphoreTake(s_cpu_mutex, portMAX_DELAY);
    if (s_cpu_work_refs[index] == 0) {
        xSemaphoreGive(s_cpu_mutex);
        LogCpuReferenceError(false, index, 0);
        return;
    }
    --s_cpu_work_refs[index];
    if (state == PowerCpuState::Active && s_cpu_work_refs[index] == 0) {
        ExtendCpuActivityLocked();
    }
    ApplyCpuStateLocked();
    xSemaphoreGive(s_cpu_mutex);
}
