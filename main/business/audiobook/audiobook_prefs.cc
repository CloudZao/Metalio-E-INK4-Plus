#include <algorithm>
#include <atomic>
#include <mutex>
#include <esp_log.h>
#include "audiobook_prefs.h"
#include "audiobook_voices.h"
#include "infra/storage/settings.h"

static constexpr const char* TAG = "AudiobookPrefs";
static constexpr const char* kNs = "audiobook";

static std::mutex s_mutex;
static std::atomic<bool> s_loaded{false};
static bool s_enabled = false;
static int s_speed = kAudiobookSpeedDefault;
static int s_timer_minutes = 0;
static bool s_timer_custom = false;
static int s_custom_timer_minutes = 30;
static std::string s_per = kAudiobookDefaultPer;
static std::string s_name = kAudiobookDefaultVoiceName;

static int ClampSpeed(int speed) {
    return std::clamp(speed, kAudiobookSpeedMin, kAudiobookSpeedMax);
}

static std::string LookupVoiceName(const std::string& per) {
    if (auto catalog = AudiobookVoiceGetCatalog()) {
        for (const auto& voice : catalog->voices) {
            if (voice.per == per && !voice.name.empty()) {
                return voice.name;
            }
        }
    }
    return {};
}

static std::string ResolveNameForPer(const std::string& per, const char* name) {
    if (name != nullptr && name[0] != '\0') {
        return name;
    }
    std::string from_catalog = LookupVoiceName(per);
    if (!from_catalog.empty()) {
        return from_catalog;
    }
    if (per == kAudiobookDefaultPer) {
        return kAudiobookDefaultVoiceName;
    }
    return {};
}

void AudiobookPrefsEnsureLoaded() {
    if (s_loaded.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_loaded.load(std::memory_order_relaxed)) {
        return;
    }
    Settings settings(kNs);
    s_enabled = settings.GetBool("enabled", false);
    s_speed = ClampSpeed(settings.GetInt("spd", kAudiobookSpeedDefault));
    s_timer_minutes = std::clamp<int32_t>(settings.GetInt("timer", 0), 0, kAudiobookTimerMaxMinutes);
    s_timer_custom = s_timer_minutes > 0 &&
                     settings.GetBool("timer_custom", false);
    s_custom_timer_minutes = std::clamp<int32_t>(settings.GetInt("custom_timer", 30), 1, kAudiobookTimerMaxMinutes);
    const std::string per = settings.GetString("per", kAudiobookDefaultPer);
    s_per = per.empty() ? kAudiobookDefaultPer : per;
    s_name = settings.GetString("name", "");
    if (s_name.empty()) {
        s_name = (s_per == kAudiobookDefaultPer) ? kAudiobookDefaultVoiceName : "";
    }
    s_loaded.store(true, std::memory_order_release);
}

bool AudiobookPrefsEnabled() {
    AudiobookPrefsEnsureLoaded();
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_enabled;
}

bool AudiobookPrefsSetEnabled(bool enabled) {
    AudiobookPrefsEnsureLoaded();
    std::lock_guard<std::mutex> lock(s_mutex);
    s_enabled = enabled;
    Settings settings(kNs, true);
    if (!settings.SetBool("enabled", enabled) || !settings.Commit()) {
        ESP_LOGE(TAG, "save enabled failed");
        return false;
    }
    return true;
}

std::string AudiobookPrefsVoiceSnapshot() {
    AudiobookPrefsEnsureLoaded();
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_per;
}

bool AudiobookPrefsSetPer(const char* per, const char* name) {
    AudiobookPrefsEnsureLoaded();
    if (per == nullptr || per[0] == '\0') {
        return false;
    }
    const std::string resolved = ResolveNameForPer(per, name);
    std::lock_guard<std::mutex> lock(s_mutex);
    Settings settings(kNs, true);
    if (!settings.SetString("per", per) || !settings.SetString("name", resolved) || !settings.Commit()) {
        ESP_LOGE(TAG, "save per/name failed");
        return false;
    }
    s_per = per;
    s_name = resolved;
    return true;
}

int AudiobookPrefsSpeed() {
    AudiobookPrefsEnsureLoaded();
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_speed;
}

bool AudiobookPrefsSetSpeed(int speed) {
    AudiobookPrefsEnsureLoaded();
    speed = ClampSpeed(speed);
    std::lock_guard<std::mutex> lock(s_mutex);
    Settings settings(kNs, true);
    if (!settings.SetInt("spd", speed) || !settings.Commit()) {
        ESP_LOGE(TAG, "save spd failed");
        return false;
    }
    s_speed = speed;
    return true;
}

int AudiobookPrefsTimerMinutes() {
    AudiobookPrefsEnsureLoaded();
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_timer_minutes;
}

bool AudiobookPrefsSetTimerMinutes(int minutes) {
    AudiobookPrefsEnsureLoaded();
    minutes = std::clamp(minutes, 0, kAudiobookTimerMaxMinutes);
    std::lock_guard<std::mutex> lock(s_mutex);
    Settings settings(kNs, true);
    if (!settings.SetInt("timer", minutes) || !settings.SetBool("timer_custom", false) || !settings.Commit()) {
        ESP_LOGE(TAG, "save timer failed");
        return false;
    }
    s_timer_minutes = minutes;
    s_timer_custom = false;
    return true;
}

bool AudiobookPrefsTimerCustom() {
    AudiobookPrefsEnsureLoaded();
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_timer_custom;
}
int AudiobookPrefsCustomTimerMinutes() {
    AudiobookPrefsEnsureLoaded();
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_custom_timer_minutes;
}
bool AudiobookPrefsSetCustomTimerMinutes(int minutes) {
    if (minutes < 1 || minutes > kAudiobookTimerMaxMinutes) {
        return false;
    }
    AudiobookPrefsEnsureLoaded();
    std::lock_guard<std::mutex> lock(s_mutex);
    Settings settings(kNs, true);
    if (!settings.SetInt("timer", minutes) || !settings.SetBool("timer_custom", true) ||
        !settings.SetInt("custom_timer", minutes) || !settings.Commit()) {
        ESP_LOGE(TAG, "operation=save_custom_timer result=failed");
        return false;
    }
    s_timer_minutes = minutes;
    s_custom_timer_minutes = minutes;
    s_timer_custom = true;
    return true;
}

bool AudiobookPrefsRestoreDefaults() {
    AudiobookPrefsEnsureLoaded();
    std::lock_guard<std::mutex> lock(s_mutex);
    Settings settings(kNs, true);
    if (!settings.SetBool("enabled", false) || !settings.SetInt("spd", kAudiobookSpeedDefault) ||
        !settings.SetInt("timer", 0) || !settings.SetBool("timer_custom", false) ||
        !settings.SetInt("custom_timer", 30) || !settings.SetString("per", kAudiobookDefaultPer) ||
        !settings.SetString("name", kAudiobookDefaultVoiceName) || !settings.Commit()) {
        ESP_LOGE(TAG, "restore defaults failed");
        return false;
    }
    s_enabled = false;
    s_speed = kAudiobookSpeedDefault;
    s_timer_minutes = 0;
    s_timer_custom = false;
    s_custom_timer_minutes = 30;
    s_per = kAudiobookDefaultPer;
    s_name = kAudiobookDefaultVoiceName;
    return true;
}

std::string AudiobookPrefsVoiceName() {
    AudiobookPrefsEnsureLoaded();
    std::string per;
    std::string cached;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        per = s_per;
        cached = s_name;
    }
    const std::string from_catalog = LookupVoiceName(per);
    if (!from_catalog.empty()) {
        return from_catalog;
    }
    return !cached.empty() ? cached : per;
}
