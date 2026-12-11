#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sys/stat.h>
#include "book_home_snapshot.h"
#include "book_library.h"
#include "infra/storage/settings.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "BookHomeSnap";
static constexpr const char* kNvsNs = "reader";  // 与 book_reader_prefs 同 ns，键名 ≤15 字符（ESP-IDF NVS 限制）
static constexpr const char* kKeyRec[kBookHomeSnapshotRecentMax] = {"rec0", "rec1", "rec2", "rec3"};
static constexpr const char* kKeyHsSec = "hs_sec";
static constexpr const char* kKeyHsFin = "hs_fin";
static constexpr const char* kKeyHsOk = "hs_ok";
static constexpr const char* kKeyHsDays = "hs_days";

struct BookHomeSnapshotDayRecord {
    uint32_t date = 0, seconds = 0;
};

static std::mutex s_mu;
static bool s_hydrated = false;
static bool s_recent_dirty = false;  // 内存中的最近阅读记录已修改，首次加载不得用旧 NVS 数据覆盖
static std::string s_recent_rel[kBookHomeSnapshotRecentMax];
static BookHomeSnapshotAggregateStats s_agg;

static std::array<BookHomeSnapshotDayRecord, kBookHomeSnapshotDayCount> s_days{};
static uint32_t s_undated_seconds = 0;
static std::atomic<bool> s_persist_recent_pending{false};
static std::atomic<bool> s_persist_stats_pending{false};
static std::atomic<bool> s_persist_task_running{false};

static uint32_t AddSeconds(uint32_t current, uint32_t seconds) {
    return current + std::min(UINT32_MAX - current, seconds);
}

static bool IsReadingDate(uint32_t date) {
    return date >= 20250101 && date <= 20991231;
}

static void AddDayLocked(uint32_t date, uint32_t seconds) {
    if (!IsReadingDate(date) || seconds == 0) {
        return;
    }
    auto slot = std::find_if(s_days.begin(), s_days.end(),
                             [date](const BookHomeSnapshotDayRecord& r) { return r.date == date; });
    if (slot == s_days.end()) {
        slot = std::min_element(
            s_days.begin(), s_days.end(),
            [](const BookHomeSnapshotDayRecord& a, const BookHomeSnapshotDayRecord& b) { return a.date < b.date; });
        if (slot->date > date) {
            return;
        }
        *slot = {date, 0};
    }
    slot->seconds = AddSeconds(slot->seconds, seconds);
}

static const char* BooksRoot() {
    return kDefaultBooksDir;
}

static const char* AbsToRel(const char* abs) {
    if (abs == nullptr || abs[0] == '\0') {
        return nullptr;
    }
    const char* root = BooksRoot();
    const size_t root_len = std::strlen(root);
    if (root_len == 0) {
        return nullptr;
    }
    if (std::strncmp(abs, root, root_len) != 0) {
        return nullptr;
    }
    if (abs[root_len] == '\0' || abs[root_len] != '/') {
        return nullptr;
    }
    const char* rel = abs + root_len + 1;
    if (!SdIsValidRelativePath(rel, kBookHomeSnapshotRecentPathMaxBytes)) {
        return nullptr;
    }
    return rel;
}

static std::string RelToAbs(const std::string& rel) {
    if (!SdIsValidRelativePath(rel.c_str(), kBookHomeSnapshotRecentPathMaxBytes)) {
        return {};
    }
    std::string abs = BooksRoot();
    abs.push_back('/');
    abs += rel;
    return abs;
}

static void CompactRecentLocked() {
    size_t w = 0;
    for (size_t i = 0; i < kBookHomeSnapshotRecentMax; ++i) {
        if (s_recent_rel[i].empty()) {
            continue;
        }
        if (w != i) {
            s_recent_rel[w] = std::move(s_recent_rel[i]);
            s_recent_rel[i].clear();
        }
        ++w;
    }
    for (size_t i = w; i < kBookHomeSnapshotRecentMax; ++i) {
        s_recent_rel[i].clear();
    }
}

static bool PersistRecentNow() {
    std::string snapshot[kBookHomeSnapshotRecentMax];
    {
        std::lock_guard<std::mutex> lock(s_mu);
        for (size_t i = 0; i < kBookHomeSnapshotRecentMax; ++i) {
            snapshot[i] = s_recent_rel[i];
        }
    }
    Settings settings(kNvsNs, true);
    for (size_t i = 0; i < kBookHomeSnapshotRecentMax; ++i) {
        if (snapshot[i].empty()) {
            settings.EraseKey(kKeyRec[i]);
        } else {
            settings.SetString(kKeyRec[i], snapshot[i]);
        }
    }
    return settings.Commit();
}

static bool PersistStatsNow() {
    BookHomeSnapshotAggregateStats snap;
    std::string value = "1;";
    {
        std::lock_guard<std::mutex> lock(s_mu);
        snap = s_agg;
        value += "0:" + std::to_string(s_undated_seconds) + ";";
        for (const auto& day : s_days) {
            if (!day.date) {
                continue;
            }
            char entry[40];
            std::snprintf(entry, sizeof(entry), "%u:%u;", static_cast<unsigned>(day.date),
                          static_cast<unsigned>(day.seconds));
            value += entry;
        }
    }
    Settings settings(kNvsNs, true);
    return settings.SetString(kKeyHsSec, std::to_string(snap.total_seconds)) &&
           settings.SetInt(kKeyHsFin, snap.finished_count) && settings.SetInt(kKeyHsOk, snap.valid ? 1 : 0) &&
           settings.SetString(kKeyHsDays, value) && settings.Commit();
}

static void PersistSnapshot() {
    unsigned failures = 0;
    for (;;) {
        bool recent = false;
        bool stats = false;
        bool hydration_failed = false;
        bool allocation_failed = false;
        const char* stage = "hydrate";
        try {
            // 合并持久化日期记录后再保存启动期间的增量；不在持 s_mu 时打开 NVS。
            hydration_failed = !BookHomeSnapshotHydrateFromNvs();
            recent = s_persist_recent_pending.exchange(false, std::memory_order_acq_rel);
            stats = s_persist_stats_pending.exchange(false, std::memory_order_acq_rel);
            if (recent && !hydration_failed) {
                stage = "recent";
                if (PersistRecentNow()) {
                    recent = false;
                    ESP_LOGD(TAG, "operation=save_recent_books result=committed");
                }
            }
            if (stats && !hydration_failed) {
                stage = "reading_stats";
                if (PersistStatsNow()) {
                    stats = false;
                    ESP_LOGD(TAG, "operation=save_reading_stats result=committed");
                }
            }
        } catch (const std::bad_alloc&) {
            allocation_failed = true;
            if (failures == 0) {
                ESP_LOGW(TAG, "operation=save_snapshot stage=%s result=no_memory; retrying pending records", stage);
            }
        }
        if (recent) {
            s_persist_recent_pending.store(true, std::memory_order_release);
        }
        if (stats) {
            s_persist_stats_pending.store(true, std::memory_order_release);
        }
        if (allocation_failed || hydration_failed || recent || stats) {
            if (++failures < 3) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            // 持续失败不占住任务；未提交的请求保留到下次既有保存入口重试。
            s_persist_task_running.store(false, std::memory_order_release);
            ESP_LOGE(TAG, "operation=save_snapshot result=retry_exhausted; pending retained for next save");
            break;
        }
        failures = 0;
        // 交还任务所有权后再次确认 pending，覆盖保存与退出交错的窗口。
        s_persist_task_running.store(false, std::memory_order_release);
        if (s_persist_recent_pending.load(std::memory_order_acquire) ||
            s_persist_stats_pending.load(std::memory_order_acquire)) {
            bool expected = false;
            if (s_persist_task_running.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
                continue;
            }
        }
        break;
    }
}

static void SchedulePersist(bool recent, bool stats) {
    if (recent) {
        s_persist_recent_pending.store(true, std::memory_order_release);
    }
    if (stats) {
        s_persist_stats_pending.store(true, std::memory_order_release);
    }
    bool expected = false;
    if (!s_persist_task_running.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;  // 已有任务会排空 pending
    }
    if (!TaskExecutor::Schedule(PersistSnapshot, TaskDomain::Storage)) {
        s_persist_task_running.store(false, std::memory_order_release);
        ESP_LOGW(TAG, "operation=save_snapshot stage=submit result=rejected action=retain_pending");
    }
}

static bool HydrateLocked() {
    if (s_hydrated) {
        return false;
    }
    Settings settings(kNvsNs, false);
    const std::string sec = settings.GetString(kKeyHsSec, "0");
    const std::string days = settings.GetString(kKeyHsDays);
    const bool stored_valid = settings.GetInt(kKeyHsOk, 0) != 0;
    const int stored_finished = std::max<int32_t>(0, settings.GetInt(kKeyHsFin, 0));
    if (settings.ReadFailed()) {
        return false;
    }
    char* end = nullptr;
    const unsigned long long value = std::strtoull(sec.c_str(), &end, 10);
    if (end == sec.c_str() || *end != '\0' || value > UINT32_MAX) {
        ESP_LOGW(TAG, "operation=load_reading_stats result=invalid_total");
        return false;
    }
    const uint32_t stored_total = static_cast<uint32_t>(value);
    if (!s_recent_dirty) {
        for (size_t i = 0; i < kBookHomeSnapshotRecentMax; ++i) {
            s_recent_rel[i].clear();
            const std::string v = settings.GetString(kKeyRec[i], "");
            if (SdIsValidRelativePath(v.c_str(), kBookHomeSnapshotRecentPathMaxBytes)) {
                s_recent_rel[i] = v;
            }
        }
        CompactRecentLocked();
    }
    if (settings.ReadFailed()) {
        return false;
    }
    uint32_t stored_day_seconds = 0;
    if (days.compare(0, 2, "1;") == 0) {
        size_t offset = 2;
        for (size_t n = 0; n < s_days.size() + 1 && offset < days.size(); ++n) {
            unsigned date = 0, seconds = 0;
            int used = 0;
            if (std::sscanf(days.c_str() + offset, "%u:%u;%n", &date, &seconds, &used) != 2 || used <= 0) {
                break;
            }
            if (date == 0) {
                s_undated_seconds = AddSeconds(s_undated_seconds, seconds);
                stored_day_seconds = AddSeconds(stored_day_seconds, seconds);
            } else if (IsReadingDate(date)) {
                // 首次加载前的内存记录是增量，应与持久化记录合并。
                AddDayLocked(date, seconds);
                stored_day_seconds = AddSeconds(stored_day_seconds, seconds);
            }
            offset += static_cast<size_t>(used);
        }
    }
    // 旧版本分别写入总时长和每日记录，以仍保留的阅读记录补齐总时长下限。
    const bool repaired = stored_total < stored_day_seconds;
    s_agg.total_seconds = AddSeconds(s_agg.total_seconds, std::max(stored_total, stored_day_seconds));
    s_agg.finished_count = static_cast<int>(
        std::clamp<int64_t>(static_cast<int64_t>(stored_finished) + s_agg.finished_count, 0, INT32_MAX));
    s_agg.valid = s_agg.valid || stored_valid || stored_total != 0 || stored_finished != 0 || repaired;
    if (repaired) {
        ESP_LOGW(TAG, "operation=load_reading_stats result=recovered_total stored=%u retained=%u",
                 static_cast<unsigned>(stored_total), static_cast<unsigned>(stored_day_seconds));
    }
    s_hydrated = true;
    size_t recent_n = 0;
    for (size_t i = 0; i < kBookHomeSnapshotRecentMax; ++i) {
        if (!s_recent_rel[i].empty()) {
            ++recent_n;
        }
    }
    ESP_LOGI(TAG, "hydrated recent_n=%u agg_valid=%d sec=%u fin=%d", static_cast<unsigned>(recent_n),
             s_agg.valid ? 1 : 0, static_cast<unsigned>(s_agg.total_seconds), s_agg.finished_count);
    return repaired;
}

void BookHomeSnapshotAddReadingSeconds(uint32_t date, uint32_t seconds) {
    bool changed = seconds != 0;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (date == 0) {
            s_undated_seconds = AddSeconds(s_undated_seconds, seconds);
        } else if (IsReadingDate(date)) {
            // 时钟恢复后归档未定日期的时长，总时长已在计时时累加。
            AddDayLocked(date, s_undated_seconds);
            changed = s_undated_seconds != 0 || seconds != 0;
            s_undated_seconds = 0;
            AddDayLocked(date, seconds);
        } else {
            return;
        }
        if (seconds != 0) {
            s_agg.total_seconds = AddSeconds(s_agg.total_seconds, seconds);
            s_agg.valid = true;
        }
    }
    if (changed) {
        SchedulePersist(false, true);
    }
}

BookHomeSnapshotWeekStats BookHomeSnapshotLoadWeekStats(time_t now) {
    BookHomeSnapshotWeekStats result;
    tm local{};
    if (now == static_cast<time_t>(-1) || !localtime_r(&now, &local) || local.tm_year < 125 || local.tm_year > 199) {
        std::lock_guard<std::mutex> lock(s_mu);
        result.undated_seconds = s_undated_seconds;
        return result;
    }
    const uint32_t today = (local.tm_year + 1900) * 10000 + (local.tm_mon + 1) * 100 + local.tm_mday;
    BookHomeSnapshotAddReadingSeconds(today, 0);
    local.tm_hour = 12;
    local.tm_min = 0;
    local.tm_sec = 0;
    local.tm_mday -= (local.tm_wday + 6) % 7;
    for (int i = 0; i < 7; ++i) {
        local.tm_isdst = -1;
        if (mktime(&local) == static_cast<time_t>(-1)) {
            return {};
        }
        result.dates[i] = (local.tm_year + 1900) * 10000 + (local.tm_mon + 1) * 100 + local.tm_mday;
        ++local.tm_mday;
    }
    std::lock_guard<std::mutex> lock(s_mu);
    result.valid = s_hydrated;
    for (int i = 0; i < 7; ++i) {
        for (const auto& day : s_days) {
            if (day.date == result.dates[i]) {
                result.seconds[i] = day.seconds;
            }
        }
        if (result.dates[i] <= today) {
            result.total_seconds = AddSeconds(result.total_seconds, result.seconds[i]);
        }
    }
    return result;
}

bool BookHomeSnapshotHydrateFromNvs() {
    bool repaired;
    bool hydrated;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        repaired = HydrateLocked();
        hydrated = s_hydrated;
    }
    if (repaired || !hydrated) {
        SchedulePersist(false, repaired);
    }
    return hydrated;
}

void BookHomeSnapshotNoteOpenedBook(const char* book_abs_path) {
    const char* rel = AbsToRel(book_abs_path);
    if (!rel) {
        ESP_LOGW(TAG, "recent record rejected: invalid book path");
        return;
    }

    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        // 未 hydrate 时也允许改内存（启动竞态）；不在此读 Flash
        if (s_recent_rel[0].empty() || s_recent_rel[0] != rel) {
            std::string next[kBookHomeSnapshotRecentMax];
            next[0] = rel;
            size_t w = 1;
            for (size_t i = 0; i < kBookHomeSnapshotRecentMax && w < kBookHomeSnapshotRecentMax; ++i) {
                if (s_recent_rel[i].empty() || s_recent_rel[i] == rel) {
                    continue;
                }
                next[w++] = std::move(s_recent_rel[i]);
            }
            for (size_t i = 0; i < kBookHomeSnapshotRecentMax; ++i) {
                if (i < w) {
                    s_recent_rel[i] = std::move(next[i]);
                } else {
                    s_recent_rel[i].clear();
                }
            }
            s_recent_dirty = true;
            changed = true;
            ESP_LOGI(TAG, "recent records updated count=%u", static_cast<unsigned>(w));
        }
    }
    if (changed || s_persist_recent_pending.load(std::memory_order_acquire) ||
        s_persist_stats_pending.load(std::memory_order_acquire)) {
        SchedulePersist(changed, false);
    }
}

void BookHomeSnapshotRemoveBook(const char* book_abs_path) {
    const char* rel = AbsToRel(book_abs_path);
    if (!rel) {
        return;
    }
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(s_mu);
        for (size_t i = 0; i < kBookHomeSnapshotRecentMax; ++i) {
            if (s_recent_rel[i] == rel) {
                s_recent_rel[i].clear();
                changed = true;
            }
        }
        if (changed) {
            CompactRecentLocked();
            s_recent_dirty = true;
            ESP_LOGI(TAG, "recent record removed");
        }
    }
    if (changed) {
        SchedulePersist(true, false);
    }
}

size_t BookHomeSnapshotLoadRecentAbsPaths(std::vector<std::string>& out) {
    out.clear();
    std::lock_guard<std::mutex> lock(s_mu);
    for (const auto& relative : s_recent_rel) {
        if (relative.empty()) {
            continue;
        }
        const std::string absolute = RelToAbs(relative);
        if (!absolute.empty()) {
            out.push_back(absolute);
        }
    }
    return out.size();
}

std::string BookHomeSnapshotLoadLatestAbsPath() {
    std::lock_guard<std::mutex> lock(s_mu);
    for (const auto& rel : s_recent_rel) {
        if (!rel.empty()) {
            return RelToAbs(rel);
        }
    }
    return {};
}

BookHomeSnapshotAggregateStats BookHomeSnapshotLoadAggregateStats() {
    std::lock_guard<std::mutex> lock(s_mu);
    // UI：只返回内存，绝不打开 NVS
    return s_agg;
}

void BookHomeSnapshotUpdateFinishedCount(bool old_finished, bool finished) {
    if (old_finished == finished) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s_mu);
        const int64_t count = static_cast<int64_t>(s_agg.finished_count) + int(finished) - int(old_finished);
        s_agg.finished_count = static_cast<int>(std::clamp<int64_t>(count, s_hydrated ? 0 : INT32_MIN, INT32_MAX));
        s_agg.valid = true;
    }
    SchedulePersist(false, true);
}
