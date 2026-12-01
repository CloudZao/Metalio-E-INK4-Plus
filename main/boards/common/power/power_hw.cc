#include <esp_pm.h>
#include <esp_private/esp_clk.h>
#include <esp_log.h>
#include "power_hw.h"

static constexpr const char* TAG = "PowerHw";

static PowerHardwareCallbacks s_callbacks{};  // 启动时绑定，后台任务启动后只读

void power_hw_configure(const PowerHardwareCallbacks* callbacks) {
    if (callbacks) {
        s_callbacks = *callbacks;
    }
}
void power_hw_network_prepare_off() {
    if (s_callbacks.prepare_network_power_off) {
        s_callbacks.prepare_network_power_off();
    }
}
void power_hw_network_restored(bool recover) {
    if (s_callbacks.network_power_restored) {
        s_callbacks.network_power_restored(recover);
    }
}
void power_hw_network_resume() {
    if (s_callbacks.resume_network) {
        s_callbacks.resume_network();
    }
}
bool power_hw_sleep_cancelled() {
    return !s_callbacks.sleep_cancelled || s_callbacks.sleep_cancelled();
}

static int s_cpu_failed_mhz = 0;
static esp_err_t s_cpu_last_error = ESP_OK;

static esp_err_t ApplyCpuFreq(int mhz) {
    #if CONFIG_PM_ENABLE
    esp_pm_config_t cfg = {
        .max_freq_mhz = mhz,
        .min_freq_mhz = mhz,
        .light_sleep_enable = false,
    };
    return esp_pm_configure(&cfg);
    #else
    (void)mhz;
    return ESP_ERR_NOT_SUPPORTED;
    #endif
}

esp_err_t power_hw_cpu_freq_set(int mhz) {
    const esp_err_t err = ApplyCpuFreq(mhz);
    const bool failed = err != ESP_OK && (s_cpu_last_error != err || s_cpu_failed_mhz != mhz);
    if (err != ESP_OK) {
        s_cpu_failed_mhz = mhz;
    }
    s_cpu_last_error = err;
    if (failed) {
        ESP_LOGE(TAG, "operation=cpu_frequency target_mhz=%d actual_mhz=%d code=%d", mhz,
                 power_hw_cpu_freq_get(), static_cast<int>(err));
    }
    return err;
}

int power_hw_cpu_freq_get() {
    return esp_clk_cpu_freq() / 1000000;
}
