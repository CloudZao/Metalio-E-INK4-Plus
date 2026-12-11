#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "boards/common/haptics/vibration.h"
#include "business/app_store/app_audio_player.h"
#include "phone_ringer.h"
#include "ringtone_preferences.h"

static constexpr const char* kTag = "PhoneRinger";
static constexpr int kVibrateOnMs = 1000;
static constexpr uint32_t kVibrateStepS = 3;
static constexpr uint32_t kVibrateBurstSteps = 10;
static constexpr uint32_t kVibrateRestS = 10;
static constexpr uint32_t kVibrateCycleS = kVibrateStepS * kVibrateBurstSteps + kVibrateRestS;
static constexpr uint8_t kVibrateIntensity = 3;
static constexpr uint32_t kLoopGapMs = 600;
static constexpr uint32_t kStopWaitMs = 3000;

static std::mutex s_playback_mutex;
static std::shared_ptr<AppAudioPlayer> s_player;
static std::mutex s_vibrate_mutex;
static esp_timer_handle_t s_vibrate_timer = nullptr;
static bool s_vibrating = false;
static uint32_t s_vibrate_second = 0;
static uint32_t s_vibrate_pulse = 0;
static uint8_t s_saved_intensity = 0;

static void OnVibrateTick(void*) {
    std::lock_guard<std::mutex> lock(s_vibrate_mutex);
    if (!s_vibrating) {
        return;
    }
    const uint32_t second = s_vibrate_second++ % kVibrateCycleS;
    if (second < kVibrateStepS * kVibrateBurstSteps && second % kVibrateStepS == 0) {
        Vibration_SetIntensity(kVibrateIntensity);
        s_vibrate_pulse = Vibration_PulseFor(kVibrateOnMs);
    }
}

static void StartVibration() {
    {
        std::lock_guard<std::mutex> lock(s_vibrate_mutex);
        if (s_vibrating) {
            return;
        }
        if (s_vibrate_timer == nullptr) {
            const esp_timer_create_args_t args{.callback = OnVibrateTick, .name = "phone_vibe"};
            if (esp_timer_create(&args, &s_vibrate_timer) != ESP_OK) {
                s_vibrate_timer = nullptr;
                ESP_LOGE(kTag, "operation=vibrate stage=create_timer result=failed");
                return;
            }
        }
        if (esp_timer_start_periodic(s_vibrate_timer, 1000 * 1000) != ESP_OK) {
            ESP_LOGE(kTag, "operation=vibrate stage=start_timer result=failed");
            return;
        }
        s_saved_intensity = Vibration_GetIntensity();
        s_vibrate_second = 0;
        s_vibrating = true;
    }
    OnVibrateTick(nullptr);
}

static void StopVibration() {
    std::lock_guard<std::mutex> lock(s_vibrate_mutex);
    if (!s_vibrating) {
        return;
    }
    s_vibrating = false;
    esp_timer_stop(s_vibrate_timer);
    Vibration_CancelPulse(s_vibrate_pulse);
    s_vibrate_pulse = 0;
    Vibration_SetIntensity(s_saved_intensity);
}

void PhoneRingerStart() {
    // 仅在内部 RAM 栈的通话任务读取偏好，播放与解码交给公共播放器。
    const bool vibrate = RingtoneVibrationIsEnabled();
    const std::string path = RingtoneRelativePath(RingtoneEffectiveSelected());
    std::lock_guard<std::mutex> lock(s_playback_mutex);
    if (AppAudioBusy(s_player)) {
        ESP_LOGW(kTag, "operation=ring stage=start result=previous_playback_busy");
        return;
    }
    if (vibrate) {
        StartVibration();
    }
    if (path.empty()) {
        return;
    }
    try {
        s_player = AppAudioCreate({});
        AppAudioSetForeground(s_player, true);
        xz_app_audio_config_t config{};
        config.struct_size = sizeof(config);
        config.source = XZ_APP_AUDIO_SD;
        config.format = XZ_APP_AUDIO_MP3;
        config.loop = 1;
        config.path = path.c_str();
        config.flags = XZ_APP_AUDIO_SKIP_IDLE_CHECK;
        const int result = AppAudioPlay(s_player, &config, kLoopGapMs);
        if (result != XZ_APP_OK) {
            ESP_LOGW(kTag, "operation=ring stage=play code=%d fallback=vibration", result);
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGE(kTag, "operation=ring stage=play result=no_memory fallback=vibration");
    }
}

bool PhoneRingerStop() {
    std::shared_ptr<AppAudioPlayer> player;
    {
        std::lock_guard<std::mutex> lock(s_playback_mutex);
        player = s_player;
        AppAudioStop(player);
        StopVibration();
    }
    const int64_t deadline = esp_timer_get_time() + int64_t(kStopWaitMs) * 1000;
    while (AppAudioBusy(player) && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (AppAudioBusy(player)) {
        ESP_LOGW(kTag, "operation=ring stage=stop result=timeout");
        return false;
    }
    std::lock_guard<std::mutex> lock(s_playback_mutex);
    if (s_player == player) {
        s_player.reset();
    }
    return true;
}
