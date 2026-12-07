#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "boards/common/board/dual_network_board.h"
#include "boards/common/board/nt26_board.h"
#include "business/network/network_settings.h"
#include "call_log.h"
#include "config.h"
#include "infra/storage/settings.h"
#include "infra/tasks/task_create.h"
#include "phone_call.h"
#include "sysmgmt/power/policy/power_policy.h"

static constexpr const char* kTag = "PhoneCall";
static constexpr int kSimSlotInternal = 1;          // 内置 SIM 的配置值，此卡槽不允许发起语音呼叫
static constexpr unsigned kStackBytes = 6144;       // 通话任务栈大小，单位为字节
static constexpr uint32_t kAtShortMs = 3000;        // SIM、IMS 和呼叫状态查询的应答超时，单位为毫秒
static constexpr uint32_t kDialTimeoutMs = 10000;   // 等待拨号命令应答的超时，超时后继续查询呼叫状态
static constexpr uint32_t kHangupTimeoutMs = 5000;  // 等待挂断命令应答的超时，单位为毫秒
static constexpr uint32_t kPollIntervalMs = 1500;   // 呼叫状态轮询前的等待时间，挂断通知可提前唤醒，单位为毫秒
static constexpr int64_t kSetupTimeoutUs = 15 * 1000 * 1000;  // 进入呼叫监测后持续查不到呼叫的超时，单位为微秒
static constexpr int kMaxPollFailures = 3;                    // 连续通信失败达到此次数时判定网络丢失

// 3GPP 27.007 +CLCC <stat>
enum class PhoneClccState {
    None,      // 无语音呼叫
    Active,    // 已接通或保持
    Dialing,   // 正在拨号
    Alerting,  // 对端振铃
    Unknown,   // 其他语音呼叫状态
};

struct PhoneAudioRoute {
    Board& board;  // 仅在通话工作任务内持有，早于通话电源占用释放

    ~PhoneAudioRoute() {
        const esp_err_t err = board.SetCellularVoiceRoute(false);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(kTag, "operation=restore_audio_route code=%d", int(err));
        }
    }
};

static std::mutex s_mutex;
static PhoneCallSnapshot s_snapshot;
static bool s_running = false;
static bool s_hangup_requested = false;
static TaskHandle_t s_task = nullptr;
static char s_number[kPhoneNumberMaxChars + 1] = {};

static void SetPhase(PhoneCallPhase phase) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_snapshot.phase == phase) {
        return;
    }
    s_snapshot.phase = phase;
    if (phase == PhoneCallPhase::Active && s_snapshot.active_since_us == 0) {
        s_snapshot.active_since_us = esp_timer_get_time();
    }
    ++s_snapshot.sequence;
}

static bool HangupRequested() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_hangup_requested;
}

static Nt26Board* CellularBoard() {
    auto& board = Board::GetInstance();
    auto* dual = dynamic_cast<DualNetworkBoard*>(&board);
    return dynamic_cast<Nt26Board*>(dual ? &dual->GetCurrentBoard() : &board);
}

static bool HasAtError(const std::string& resp) {
    return resp.find("ERROR") != std::string::npos && resp.find("OK") == std::string::npos;
}

static bool HasCallFailure(const std::string& resp) {
    return HasAtError(resp) || resp.find("NO CARRIER") != std::string::npos ||
           resp.find("NO ANSWER") != std::string::npos || resp.find("NO DIALTONE") != std::string::npos ||
           resp.find("BUSY") != std::string::npos;
}

// 日志仅记录结果和大小，AT 命令及应答可能包含号码或其他敏感信息。
static esp_err_t RunAt(Nt26Board* nt26, const std::string& cmd, std::string& resp, uint32_t timeout_ms) {
    resp.clear();
    const int64_t start_us = esp_timer_get_time();
    const esp_err_t err = nt26->SendAtCommandCollectUntil(cmd, resp, timeout_ms, "OK");
    ESP_LOGD(kTag, "operation=at code=%d elapsed_ms=%lld response_bytes=%u", int(err),
             static_cast<long long>((esp_timer_get_time() - start_us) / 1000), unsigned(resp.size()));
    return err;
}

// 查询 IMS 注册状态；查询失败或无法解析时按未注册处理，不修改模组配置。
static bool QueryImsRegistration(Nt26Board* nt26, std::string& resp) {
    // +CIREG: <n>,<reg_info>；reg_info=1 表示 IMS 已注册
    int n = 0;
    int reg = 0;
    const esp_err_t err = RunAt(nt26, "AT+CIREG?", resp, kAtShortMs);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "operation=dial stage=ims code=%d result=unknown", int(err));
        return false;
    }
    const size_t pos = resp.find("+CIREG:");
    const bool registered =
        pos != std::string::npos && std::sscanf(resp.c_str() + pos, "+CIREG: %d,%d", &n, &reg) == 2 && reg == 1;
    ESP_LOGI(kTag, "operation=dial stage=ims registered=%d", registered ? 1 : 0);
    return registered;
}

static PhoneClccState ParseClcc(const std::string& resp) {
    for (size_t pos = resp.find("+CLCC:"); pos != std::string::npos; pos = resp.find("+CLCC:", pos + 1)) {
        int id = 0;
        int dir = 0;
        int stat = 0;
        int mode = 0;
        if (std::sscanf(resp.c_str() + pos, "+CLCC: %d,%d,%d,%d", &id, &dir, &stat, &mode) != 4 || mode != 0) {
            continue;
        }
        switch (stat) {
            case 0:
            case 1:
                return PhoneClccState::Active;
            case 2:
                return PhoneClccState::Dialing;
            case 3:
                return PhoneClccState::Alerting;
            default:
                return PhoneClccState::Unknown;
        }
    }
    return PhoneClccState::None;
}

static PhoneCallEnd CheckReady(Nt26Board* nt26, bool& ims_registered, std::string& resp) {
    if (NetworkSettingsCurrentType() != NetworkType::CELLULAR || nt26 == nullptr) {
        return PhoneCallEnd::NeedCellular;
    }
    if (!nt26->IsUserEnabled()) {
        return PhoneCallEnd::CellularOff;
    }
    if (Settings("network", false).GetInt("sim_slot", 0) == kSimSlotInternal) {
        return PhoneCallEnd::InternalSim;
    }
    const esp_err_t err = RunAt(nt26, "AT+CPIN?", resp, kAtShortMs);
    if (err != ESP_OK || resp.find("READY") == std::string::npos) {
        ESP_LOGW(kTag, "operation=dial stage=sim code=%d result=not_ready", int(err));
        return PhoneCallEnd::SimNotReady;
    }
    ims_registered = QueryImsRegistration(nt26, resp);
    return PhoneCallEnd::None;
}

static PhoneCallEnd Dial(Nt26Board* nt26, const char* number, std::string& resp) {
    // 末尾分号表示语音呼叫，缺省时模组按数据呼叫处理
    const std::string cmd = std::string("ATD") + number + ";";
    const esp_err_t err = RunAt(nt26, cmd, resp, kDialTimeoutMs);
    if (HasCallFailure(resp)) {
        ESP_LOGW(kTag, "operation=dial stage=atd result=rejected");
        return resp.find("BUSY") != std::string::npos ? PhoneCallEnd::Busy : PhoneCallEnd::DialFailed;
    }
    if (err == ESP_ERR_TIMEOUT) {
        // 部分模组接通后才回 OK；呼叫是否建立交给 CLCC 判断
        ESP_LOGI(kTag, "operation=dial stage=atd result=no_final_response; continue with CLCC");
        return PhoneCallEnd::None;
    }
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "operation=dial stage=atd code=%d result=failed", int(err));
        return PhoneCallEnd::DialFailed;
    }
    return PhoneCallEnd::None;
}

// 呼叫结束原因；本机请求挂断时返回 LocalHangup
static PhoneCallEnd MonitorCall(Nt26Board* nt26, std::string& resp) {
    const int64_t dial_us = esp_timer_get_time();
    bool seen = false;
    bool clcc_supported = true;
    int failures = 0;
    int empty_polls = 0;
    PhoneClccState last_state = PhoneClccState::Unknown;
    esp_err_t last_error = ESP_OK;
    while (true) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kPollIntervalMs));
        if (HangupRequested()) {
            return PhoneCallEnd::LocalHangup;
        }
        if (!clcc_supported) {
            continue;
        }
        resp.clear();
        const esp_err_t err = nt26->SendAtCommandCollectUntil("AT+CLCC", resp, kAtShortMs, "OK");
        const PhoneClccState state = ParseClcc(resp);
        if (state != last_state || err != last_error) {
            // 仅在状态或错误变化时记录，避免轮询重复输出。
            ESP_LOGD(kTag, "operation=monitor stage=clcc code=%d state=%d response_bytes=%u", int(err), int(state),
                     unsigned(resp.size()));
            last_state = state;
            last_error = err;
        }
        if (err != ESP_OK || HasAtError(resp)) {
            if (err == ESP_OK) {
                ESP_LOGW(kTag, "operation=monitor stage=clcc result=unsupported; remote hangup not detected");
                clcc_supported = false;
            } else if (++failures >= kMaxPollFailures) {
                ESP_LOGW(kTag, "operation=monitor stage=clcc code=%d failures=%d result=network_lost", int(err),
                         failures);
                return PhoneCallEnd::NetworkLost;
            }
            continue;
        }
        failures = 0;
        if (state != PhoneClccState::None) {
            empty_polls = 0;
        }
        switch (state) {
            case PhoneClccState::Active:
                seen = true;
                SetPhase(PhoneCallPhase::Active);
                break;
            case PhoneClccState::Alerting:
                seen = true;
                SetPhase(PhoneCallPhase::Alerting);
                break;
            case PhoneClccState::Dialing:
            case PhoneClccState::Unknown:
                seen = true;
                break;
            case PhoneClccState::None:
                if (seen && resp.find("NO CARRIER") != std::string::npos) {
                    ESP_LOGI(kTag, "operation=monitor result=remote_hangup source=no_carrier");
                    return PhoneCallEnd::RemoteHangup;
                }
                // 迟到的 ATD 应答可能提前结束本次 CLCC 收集，连续两次无呼叫才确认结束
                if (seen && ++empty_polls >= 2) {
                    ESP_LOGI(kTag, "operation=monitor result=remote_hangup source=clcc");
                    return PhoneCallEnd::RemoteHangup;
                }
                if (esp_timer_get_time() - dial_us > kSetupTimeoutUs) {
                    ESP_LOGW(kTag, "operation=monitor result=no_call_in_clcc after %llds",
                             static_cast<long long>(kSetupTimeoutUs / 1000000));
                    return PhoneCallEnd::DialFailed;
                }
                break;
        }
    }
}

static void AppendOutgoingLog(const char* number, std::time_t start_epoch) {
    CallLogEntry entry;
    entry.direction = CallLogDirection::Outgoing;
    static_assert(sizeof(entry.number) > kPhoneNumberMaxChars);
    std::memcpy(entry.number, number, std::strlen(number) + 1);
    entry.start_epoch = start_epoch > kCallLogMinValidEpoch ? static_cast<int64_t>(start_epoch) : 0;
    const int64_t active_us = PhoneCallGetSnapshot().active_since_us;
    entry.duration_s = active_us > 0 ? static_cast<uint32_t>((esp_timer_get_time() - active_us) / 1000000) : 0;
    CallLogAppend(entry);
}

static PhoneCallEnd RunCall(const char* number, std::time_t start_epoch) {
    std::optional<PowerNeedHold> awake(std::in_place, PowerNeed::StandbyInhibit);
    NetworkModemSession modem;
    if (!modem) {
        return PhoneCallEnd::ModemBusy;
    }
    Nt26Board* nt26 = CellularBoard();
    bool ims_registered = false;
    std::string resp;
    const PhoneCallEnd ready = CheckReady(nt26, ims_registered, resp);
    if (ready != PhoneCallEnd::None) {
        return ready;
    }
    if (HangupRequested()) {
        return PhoneCallEnd::LocalHangup;
    }

    // 先选路并开功放，避免回铃音开头被截断
    PowerNeedHold call(PowerNeed::PhoneCall);
    awake.reset();
    auto& board = Board::GetInstance();
    PhoneAudioRoute route{board};
    const esp_err_t route_err = board.SetCellularVoiceRoute(true);
    if (route_err != ESP_OK) {
        ESP_LOGE(kTag, "operation=dial stage=audio_route code=%d result=not_dialed", int(route_err));
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_snapshot.audio_route_error = route_err;
        }
        return PhoneCallEnd::AudioRouteFailed;
    }
    SetPhase(PhoneCallPhase::Dialing);
    // IMS 未注册时仍尝试拨号：部分运营商可回落到 2G/3G 语音
    PhoneCallEnd end = PhoneCallEnd::StartFailed;
    try {
        end = Dial(nt26, number, resp);
        if (end == PhoneCallEnd::None) {
            end = MonitorCall(nt26, resp);
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGE(kTag, "operation=dial result=no_memory");
        end = PhoneCallEnd::StartFailed;
    }
    if (end == PhoneCallEnd::DialFailed && !ims_registered) {
        end = PhoneCallEnd::NoVolte;
    }
    SetPhase(PhoneCallPhase::Ending);
    if (end == PhoneCallEnd::LocalHangup || end == PhoneCallEnd::DialFailed || end == PhoneCallEnd::NoVolte ||
        end == PhoneCallEnd::StartFailed || end == PhoneCallEnd::NetworkLost) {
        const esp_err_t err = RunAt(nt26, "ATH", resp, kHangupTimeoutMs);
        const bool rejected = HasAtError(resp);
        if (err != ESP_OK || rejected) {
            ESP_LOGW(kTag, "operation=hangup stage=ath code=%d rejected=%d", int(err), rejected);
        }
    }
    // 释放 PhoneCall 后可能立即进入待机并卸载 SD，须在此之前登记通话记录写入
    AppendOutgoingLog(number, start_epoch);
    return end;
}

static void CallWorker(void*) {
    char number[kPhoneNumberMaxChars + 1];
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        std::memcpy(number, s_number, sizeof(number));
    }
    const int64_t start_us = esp_timer_get_time();
    const std::time_t start_epoch = std::time(nullptr);
    PhoneCallEnd end = PhoneCallEnd::StartFailed;
    try {
        end = RunCall(number, start_epoch);
    } catch (const std::bad_alloc&) {
        ESP_LOGE(kTag, "operation=call result=no_memory");
    }
    ESP_LOGI(kTag, "operation=call result=end reason_code=%d elapsed_ms=%lld", static_cast<int>(end),
             static_cast<long long>((esp_timer_get_time() - start_us) / 1000));
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_snapshot.phase = PhoneCallPhase::Idle;
        s_snapshot.last_end = end;
        ++s_snapshot.sequence;
        s_running = false;
        s_task = nullptr;
    }
    vTaskDelete(nullptr);
}

bool PhoneNumberValid(const char* number) {
    const size_t len = number != nullptr ? std::strlen(number) : 0;
    if (len == 0 || len > kPhoneNumberMaxChars) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        const char c = number[i];
        // '+' 仅允许在开头，作国际号码前缀
        if (!std::isdigit(static_cast<unsigned char>(c)) && c != '*' && c != '#' && !(c == '+' && i == 0)) {
            return false;
        }
    }
    return true;
}

bool PhoneCallDial(const char* number) {
    if (!PhoneNumberValid(number)) {
        return false;
    }
    const size_t len = std::strlen(number);
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_running) {
        return false;
    }
    std::memcpy(s_number, number, len + 1);
    s_hangup_requested = false;
    s_snapshot.phase = PhoneCallPhase::Preparing;
    s_snapshot.last_end = PhoneCallEnd::None;
    s_snapshot.active_since_us = 0;
    s_snapshot.audio_route_error = ESP_OK;
    ++s_snapshot.sequence;
    s_running = true;
    if (FirmwareCreateTask(CallWorker, "phone_call", kStackBytes, nullptr, 5, &s_task, tskNO_AFFINITY, 0) != pdPASS) {
        s_running = false;
        s_task = nullptr;
        s_snapshot.phase = PhoneCallPhase::Idle;
        s_snapshot.last_end = PhoneCallEnd::StartFailed;
        ++s_snapshot.sequence;
        ESP_LOGE(kTag, "operation=dial stage=create_task result=unavailable");
    }
    return s_running;
}

void PhoneCallHangup() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_running || s_hangup_requested) {
        return;
    }
    s_hangup_requested = true;
    if (s_task != nullptr) {
        xTaskNotifyGive(s_task);
    }
}

PhoneCallSnapshot PhoneCallGetSnapshot() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_snapshot;
}
