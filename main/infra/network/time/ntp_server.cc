#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sys/time.h>
#include <esp_log.h>
#include <esp_netif_sntp.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "ntp_server.h"
#include "infra/storage/settings.h"

static constexpr const char* TAG = "NtpServer";
static constexpr int kUnknownOffset = 1000000;
static constexpr int kMaxOffsetSeconds = 14 * 60 * 60;
static std::atomic<bool> time_received{false};
static timeval s_received_time{};
static int64_t s_received_at_us = 0;

// SDK 扩展入口只接收时间；由请求方核对设置版本后写入，避免过期请求覆盖手动设置。
extern "C" void sntp_sync_time(struct timeval* value) {
    s_received_time = *value;
    s_received_at_us = esp_timer_get_time();
    time_received.store(true, std::memory_order_release);
}

static bool IsValidOffset(double offset) {
    return std::isfinite(offset) && offset >= -kMaxOffsetSeconds && offset <= kMaxOffsetSeconds &&
           std::trunc(offset) == offset;
}

NtpServer& NtpServer::GetInstance() {
    static NtpServer instance;
    return instance;
}

void NtpServer::Initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    Settings settings("clock");
    const int offset = settings.GetInt("offset", kUnknownOffset);
    SetTimezoneLocked(IsValidOffset(offset) ? offset : 8 * 60 * 60,
                      IsValidOffset(offset) ? settings.GetString("timezone") : "");
}

bool NtpServer::SetTimezone(int offset, const std::string& timezone) {
    std::lock_guard<std::mutex> lock(mutex_);
    return SetTimezoneLocked(offset, timezone);
}

bool NtpServer::SetTimezoneLocked(int offset, const std::string& timezone) {
    if (!IsValidOffset(offset) || timezone.size() > 96) {
        ESP_LOGE(TAG, "Timezone validation failed");
        return false;
    }
    // POSIX TZ 的符号与 UTC 偏移相反；当前版本仅使用接口提供的当前偏移。
    const int magnitude = std::abs(offset);
    char tz[32];
    snprintf(tz, sizeof(tz), "UTC%c%d:%02d:%02d", offset < 0 ? '+' : '-', magnitude / 3600, magnitude / 60 % 60,
             magnitude % 60);
    if (setenv("TZ", tz, 1) != 0) {
        ESP_LOGE(TAG, "Timezone environment update failed");
        return false;
    }
    tzset();
    Settings settings("clock", true);
    if (settings.GetInt("offset", kUnknownOffset) != offset) {
        settings.SetInt("offset", offset);
    }
    if (settings.GetString("timezone") != timezone) {
        settings.SetString("timezone", timezone);
    }
    const bool saved = settings.Commit();
    if (!saved) {
        ESP_LOGW(TAG, "operation=save_timezone result=storage_error; runtime timezone retained");
    }
    offset_seconds_.store(offset);
    return saved;
}

bool NtpServer::SyncTime(timeval& result) {
    std::lock_guard<std::mutex> lock(sync_mutex_);
    result = {};
    constexpr const char* servers[] = {"ntp.aliyun.com", "pool.ntp.org", "time.cloudflare.com"};
    for (unsigned i = 0; i < sizeof(servers) / sizeof(servers[0]); ++i) {
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(servers[i]);
        time_received.store(false);
        config.wait_for_sync = false;
        ESP_LOGI(TAG, "Starting NTP sync: server=%u", i);
        esp_err_t err = esp_netif_sntp_init(&config);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "NTP init failed: err=%d", err);
            return false;
        }
        const int64_t deadline = esp_timer_get_time() + 10000000;
        while (!time_received.load(std::memory_order_acquire) && esp_timer_get_time() < deadline) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        esp_netif_sntp_deinit();
        // deinit 等待 TCP/IP 操作结束，也接受恰好在等待超时后到达的响应。
        if (!time_received.load()) {
            ESP_LOGW(TAG, "operation=receive_ntp server=%u result=timeout", i);
            continue;
        }
        const int64_t elapsed = esp_timer_get_time() - s_received_at_us;
        const int64_t microseconds = s_received_time.tv_usec + elapsed;
        result.tv_sec = s_received_time.tv_sec + microseconds / 1000000;
        result.tv_usec = microseconds % 1000000;
        ESP_LOGI(TAG, "NTP response received");
        return true;
    }
    return false;
}
