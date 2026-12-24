#include <algorithm>
#include <atomic>
#include <new>
#include <esp_log.h>
#include <esp_timer.h>
#include "wifi_station.h"
#include "boards/common/board/board.h"
#include "boards/common/board/dual_network_board.h"
#include "business/network/network_settings.h"
#include "infra/network/time/ntp_server.h"
#include "infra/time/time_service.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"
#include "sysmgmt/time/network_time.h"

static constexpr const char* TAG = "NetworkTime";
static constexpr int64_t kPeriodicSyncUs = 6LL * 60 * 60 * 1000000;
static std::atomic<bool> s_busy{false};
static std::atomic<int64_t> s_next_sync_us{0};
static std::atomic<unsigned> s_failures{0};
static std::atomic<uint64_t> s_revision{0};

static TimeSyncResult RunSync(bool force, uint64_t revision, bool connect) {
    auto& board = Board::GetInstance();
    if (board.IsWifiConfigMode()) {
        return TimeSyncResult::ConfigMode;
    }
    if (revision != TimeServiceClockRevision() || (!force && !TimeServiceAutoTimeEnabled())) {
        return TimeSyncResult::Cancelled;
    }
    PowerNeedHold network(PowerNeed::ForegroundNetwork);
    if (!board.IsNetworkReady()) {
        if (!connect) {
            return TimeSyncResult::NetworkTimeout;
        }
        const bool cellular = NetworkSettingsCurrentType() == NetworkType::CELLULAR;
        if (cellular ? !NetworkCellularIsEnabled() : !WifiStation::GetInstance().IsUserEnabled()) {
            return cellular ? TimeSyncResult::CellularOff : TimeSyncResult::WifiOff;
        }
        if (!board.EnsureNetworkReady()) {
            ESP_LOGW(TAG, "operation=sync stage=connect result=timeout");
            return TimeSyncResult::NetworkTimeout;
        }
    }
    if (revision != TimeServiceClockRevision() || (!force && !TimeServiceAutoTimeEnabled())) {
        return TimeSyncResult::Cancelled;
    }
    timeval value{};
    if (!NtpServer::GetInstance().SyncTime(value)) {
        return TimeSyncResult::Failed;
    }
    if (!TimeServiceApplyNetworkTime(value, revision, force)) {
        return revision != TimeServiceClockRevision() ? TimeSyncResult::Cancelled : TimeSyncResult::Failed;
    }
    s_revision.store(revision);
    s_failures.store(0);
    s_next_sync_us.store(esp_timer_get_time() + kPeriodicSyncUs);
    Board::GetInstance().OnNetworkTimeSynced();
    ESP_LOGI(TAG, "operation=sync result=ok");
    return TimeSyncResult::Ok;
}

static bool ScheduleSync(bool force, bool connect, const std::shared_ptr<TimeSyncRequest>& request) {
    bool expected = false;
    if (!s_busy.compare_exchange_strong(expected, true)) {
        return false;
    }
    try {
        const uint64_t revision = TimeServiceClockRevision();
        // Network 使用内部 RAM 栈，允许校时后的 RTC/NVS 写回。
        if (TaskExecutor::Schedule([force, connect, request, revision] {
                TimeSyncResult result = TimeSyncResult::Failed;
                try {
                    result = RunSync(force, revision, connect);
                } catch (const std::bad_alloc&) {
                    ESP_LOGE(TAG, "operation=sync result=no_memory");
                }
                if (result != TimeSyncResult::Ok && result != TimeSyncResult::Cancelled) {
                    static constexpr int delays[] = {30, 120, 600, 1800};
                    const unsigned attempt = std::min(s_failures.load(), 3u);
                    s_failures.store(attempt + 1);
                    s_next_sync_us.store(esp_timer_get_time() + int64_t(delays[attempt]) * 1000000);
                }
                if (request) {
                    request->result = result;
                    request->done.store(true, std::memory_order_release);
                }
                s_busy.store(false);
            }, TaskDomain::Network)) {
            return true;
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=sync stage=prepare result=no_memory");
    }
    s_busy.store(false);
    ESP_LOGE(TAG, "operation=sync stage=schedule result=failed");
    return false;
}

void TimeServiceCommitNetworkTime() {
    if (TimeServiceAutoTimeEnabled()) {
        s_failures.store(0);
        s_next_sync_us.store(esp_timer_get_time() + kPeriodicSyncUs);
        Board::GetInstance().OnNetworkTimeSynced();
    }
}

bool TimeServiceSyncNetwork() {
    if (!TimeServiceAutoTimeEnabled()) {
        return true;
    }
    auto& board = Board::GetInstance();
    if (!board.IsNetworkReady() || board.IsWifiConfigMode()) {
        return false;
    }
    const uint64_t revision = TimeServiceClockRevision();
    const bool changed = s_revision.exchange(revision) != revision;
    if (changed) {
        s_next_sync_us.store(0);
    }
    if (esp_timer_get_time() < s_next_sync_us.load()) {
        return true;
    }
    return ScheduleSync(false, false, nullptr);
}

std::shared_ptr<const TimeSyncRequest> TimeServiceRequestNetworkSync(bool force) try {
    auto request = std::make_shared<TimeSyncRequest>();
    if (!ScheduleSync(force, true, request)) {
        return nullptr;
    }
    return request;
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=request_sync result=no_memory");
    return nullptr;
}

std::shared_ptr<const AutoTimeSettingRequest> TimeServiceSetAutoTimeEnabledAsync(bool enabled) try {
    auto request = std::make_shared<AutoTimeSettingRequest>();
    TimeServiceSetAutoTimeEnabled(enabled);
    if (!TaskExecutor::Schedule([request] {
            try {
                request->ok = TimeServiceSaveAutoTimeSetting();
            } catch (const std::bad_alloc&) {
                ESP_LOGE(TAG, "operation=save_auto_time result=no_memory");
            }
            request->done.store(true, std::memory_order_release);
        }, TaskDomain::Storage)) {
        ESP_LOGE(TAG, "operation=save_auto_time stage=schedule result=failed");
        return nullptr;
    }
    return request;
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=set_auto_time stage=prepare result=no_memory");
    return nullptr;
}
