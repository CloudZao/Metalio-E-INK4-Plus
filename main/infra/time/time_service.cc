#include <cerrno>
#include <cstdint>
#include <mutex>
#include <sys/time.h>
#include <esp_log.h>
#include "time_service.h"
#include "boards/common/rtc/pcf8563/pcf8563.h"
#include "infra/network/time/ntp_server.h"
#include "infra/storage/settings.h"

static const char* TAG = "TimeService";
static std::mutex s_clock_mutex;
static bool s_clock_ready = false;
static bool s_auto_time = true;
static uint64_t s_clock_revision = 0;

// 将公历 UTC 日历换算为 Unix 秒，避免临时改写 TZ 环境。
static time_t CivilUtcToUnix(int year, unsigned month, unsigned day, int hour, int minute, int second) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
    return static_cast<time_t>(days * 86400LL + hour * 3600LL + minute * 60LL + second);
}

// 公历：世纪年仅被 400 整除时为闰年，其余年份被 4 整除即为闰年。
int TimeServiceDaysInMonth(int year, int month) {
    static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) {
        return 0;
    }
    if (month == 2) {
        const bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
        return leap ? 29 : 28;
    }
    return kDays[month - 1];
}

static void EnsureClockAutoLocked() {
    if (s_clock_ready) {
        return;
    }
    Settings settings("clock");
    s_auto_time = settings.GetBool("auto_time", true);
    s_clock_ready = true;
    ESP_LOGI(TAG, "preferences loaded auto_time=%d", s_auto_time);
}

static bool StoreRtcLocked() {
    auto& rtc = Pcf8563::GetInstance();
    time_t now = time(nullptr);
    struct tm utc = {};
    if (gmtime_r(&now, &utc) == nullptr) {
        ESP_LOGE(TAG, "system -> RTC UTC conversion failed");
        return false;
    }
    if (!rtc.SetTime(utc)) {
        ESP_LOGW(TAG, "system -> RTC calendar write failed (ready=%d)", rtc.IsReady());
        return false;
    }
    Settings settings("clock", true);
    if (!settings.GetBool("rtc_utc") && (!settings.SetBool("rtc_utc", true) || !settings.Commit())) {
        return false;
    }
    ESP_LOGI(TAG, "RTC <- system UTC %04d-%02d-%02d %02d:%02d:%02d", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
             utc.tm_hour, utc.tm_min, utc.tm_sec);
    return true;
}

bool TimeServiceRestoreRtc() {
    std::lock_guard<std::mutex> lock(s_clock_mutex);
    auto& rtc = Pcf8563::GetInstance();
    struct tm rtc_tm = {};
    bool valid = false;
    if (!rtc.GetTime(rtc_tm, &valid)) {
        ESP_LOGW(TAG, "RTC -> system failed at calendar read (ready=%d)", rtc.IsReady());
        return false;
    }
    if (!valid) {
        ESP_LOGW(TAG, "RTC VL set, skip ApplyRtcToSystem (time untrusted)");
        return false;
    }
    // 粗检：避免把损坏寄存器灌进系统
    if (rtc_tm.tm_mon < 0 || rtc_tm.tm_mon > 11 || rtc_tm.tm_mday < 1 || rtc_tm.tm_mday > 31 || rtc_tm.tm_hour > 23 ||
        rtc_tm.tm_min > 59 || rtc_tm.tm_sec > 59) {
        ESP_LOGW(TAG, "RTC calendar out of range, skip apply");
        return false;
    }

    time_t ts = mktime(&rtc_tm);
    if (ts < 0) {
        ESP_LOGW(TAG, "RTC -> system mktime failed errno=%d", errno);
        return false;
    }
    // 旧固件保存当地日历；新格式保存 UTC 日历，用标记区分升级前的数据。
    Settings clock_settings("clock");
    if (clock_settings.GetBool("rtc_utc")) {
        ts += NtpServer::GetInstance().UtcOffset();
    }

    struct timeval tv = {
        .tv_sec = ts,
        .tv_usec = 0,
    };
    if (settimeofday(&tv, nullptr) != 0) {
        ESP_LOGW(TAG, "RTC -> system settimeofday failed errno=%d epoch=%lld", errno, static_cast<long long>(ts));
        return false;
    }
    ESP_LOGI(TAG, "system time <- RTC %04d-%02d-%02d %02d:%02d:%02d", rtc_tm.tm_year + 1900, rtc_tm.tm_mon + 1,
             rtc_tm.tm_mday, rtc_tm.tm_hour, rtc_tm.tm_min, rtc_tm.tm_sec);
    return true;
}

bool TimeServiceStoreRtc() {
    std::lock_guard<std::mutex> lock(s_clock_mutex);
    return StoreRtcLocked();
}

bool TimeServiceSetLocalCivilTime(int year, int month, int day, int hour, int minute, int offset_seconds,
                                  bool* rtc_ok) {
    if (rtc_ok) {
        *rtc_ok = false;
    }
    std::lock_guard<std::mutex> lock(s_clock_mutex);
    EnsureClockAutoLocked();
    if (s_auto_time) {
        return false;
    }
    if (year < 2000 || year > 2099 || month < 1 || month > 12 || day < 1 || day > TimeServiceDaysInMonth(year, month) ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || offset_seconds < -50400 || offset_seconds > 50400) {
        ESP_LOGW(TAG, "manual civil time out of range");
        return false;
    }
    // 当地时间 = UTC + offset → UTC = 当地日历按 UTC 解读后再减偏移。
    const time_t utc = CivilUtcToUnix(year, static_cast<unsigned>(month), static_cast<unsigned>(day), hour, minute, 0) -
                       offset_seconds;
    if (utc < 0) {
        ESP_LOGW(TAG, "manual civil time converts to invalid UTC");
        return false;
    }
    struct tm utc_tm = {};
    if (gmtime_r(&utc, &utc_tm) == nullptr) {
        ESP_LOGE(TAG, "manual UTC conversion failed");
        return false;
    }
    const int utc_year = utc_tm.tm_year + 1900;
    if (utc_year < 2000 || utc_year > 2099) {
        ESP_LOGW(TAG, "manual UTC year %d outside RTC range", utc_year);
        return false;
    }
    struct timeval tv = {
        .tv_sec = utc,
        .tv_usec = 0,
    };
    if (settimeofday(&tv, nullptr) != 0) {
        ESP_LOGW(TAG, "manual settimeofday failed errno=%d", errno);
        return false;
    }
    ++s_clock_revision;
    const bool stored = StoreRtcLocked();
    if (rtc_ok) {
        *rtc_ok = stored;
    }
    ESP_LOGI(TAG, "manual local time applied %04d-%02d-%02d %02d:%02d offset=%d rtc_ok=%d", year, month, day, hour,
             minute, offset_seconds, stored);
    return true;
}

bool TimeServiceAutoTimeEnabled() {
    std::lock_guard<std::mutex> lock(s_clock_mutex);
    EnsureClockAutoLocked();
    return s_auto_time;
}

void TimeServiceSetAutoTimeEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(s_clock_mutex);
    EnsureClockAutoLocked();
    if (s_auto_time == enabled) {
        return;
    }
    s_auto_time = enabled;
    ++s_clock_revision;
}

uint64_t TimeServiceClockRevision() {
    std::lock_guard<std::mutex> lock(s_clock_mutex);
    EnsureClockAutoLocked();
    return s_clock_revision;
}

bool TimeServiceApplyNetworkTime(const timeval& value, uint64_t revision, bool force) {
    std::lock_guard<std::mutex> lock(s_clock_mutex);
    EnsureClockAutoLocked();
    if (revision != s_clock_revision || (!force && !s_auto_time)) {
        ESP_LOGD(TAG, "operation=apply_network_time result=discarded");
        return false;
    }
    if (settimeofday(&value, nullptr) != 0) {
        ESP_LOGE(TAG, "operation=apply_network_time result=failed errno=%d", errno);
        return false;
    }
    return true;
}

bool TimeServiceSaveAutoTimeSetting() {
    Settings settings("clock", true);
    const bool enabled = TimeServiceAutoTimeEnabled();
    if (!settings.SetBool("auto_time", enabled) || !settings.Commit()) {
        ESP_LOGE(TAG, "operation=save_auto_time result=storage_error");
        return false;
    }
    return true;
}
