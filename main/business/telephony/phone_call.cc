#include <algorithm>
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
#include "boards/common/audio/audio_codec.h"
#include "boards/common/board/board.h"
#include "boards/common/board/dual_network_board.h"
#include "boards/common/board/nt26_board.h"
#include "business/network/network_settings.h"
#include "call_log.h"
#include "config.h"
#include "infra/storage/settings.h"
#include "infra/tasks/task_create.h"
#include "phone_call.h"
#include "phone_ringer.h"
#include "sysmgmt/power/policy/power_policy.h"

static constexpr const char* kTag = "PhoneCall";
static constexpr int kSimSlotInternal = 1;          // 内置 SIM 的配置值，此卡槽不允许发起语音呼叫
static constexpr unsigned kStackBytes = 6144;       // 通话任务栈大小，单位为字节
static constexpr uint32_t kAtShortMs = 3000;        // SIM、IMS 和呼叫状态查询的应答超时，单位为毫秒
static constexpr uint32_t kDialTimeoutMs = 10000;   // 等待拨号或接听命令应答的超时，超时后继续查询呼叫状态
static constexpr uint32_t kHangupTimeoutMs = 5000;  // 等待挂断命令应答的超时，单位为毫秒
static constexpr uint32_t kPollIntervalMs = 1500;   // 呼叫状态轮询前的等待时间，挂断通知可提前唤醒，单位为毫秒
static constexpr int64_t kSetupTimeoutUs = 15 * 1000 * 1000;  // 进入呼叫监测后持续查不到呼叫的超时，单位为微秒
static constexpr int kMaxPollFailures = 3;                    // 连续通信失败达到此次数时判定网络丢失
static constexpr int64_t kRingTimeoutUs = 60 * 1000 * 1000;   // 来电无人接听的振铃上限，单位为微秒
static constexpr int64_t kIncomingSetupTimeoutUs = 6 * 1000 * 1000;  // 振铃通知后 CLCC 始终查不到来电的上限
static constexpr int64_t kRingCooldownUs = 3 * 1000 * 1000;   // 呼叫结束后忽略残留振铃通知的时长
static constexpr int64_t kModemSessionWaitUs = 3 * 1000 * 1000;  // 来电时等待模组占用释放的上限

// 3GPP 27.007 +CLCC <stat>
enum class PhoneClccState {
    None,      // 无语音呼叫
    Active,    // 已接通或保持
    Dialing,   // 正在拨号
    Alerting,  // 对端振铃
    Incoming,  // 来电振铃或呼叫等待
    Unknown,   // 其他语音呼叫状态
};

struct PhoneClccResult {
    PhoneClccState state = PhoneClccState::None;  // 多路呼叫时取优先级最高的状态
    char number[kPhoneNumberMaxChars + 1] = {};   // 来电号码，未上报时为空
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

struct PhoneRingingSession {
    bool active = true; // 成功确认停止后，析构不再重复等待

    ~PhoneRingingSession() {
        if (active) {
            PhoneRingerStop();
        }
    }

    bool Stop() {
        active = !PhoneRingerStop();
        return !active;
    }
};

static std::mutex s_mutex;
static PhoneCallSnapshot s_snapshot;
static bool s_running = false;
static bool s_hangup_requested = false;
static int64_t s_last_end_us = 0;
static TaskHandle_t s_task = nullptr;
static void (*s_incoming_listener)() = nullptr;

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

static bool PhaseNeedsCallVolume(PhoneCallPhase phase) {
    return phase == PhoneCallPhase::Dialing || phase == PhoneCallPhase::Alerting ||
           phase == PhoneCallPhase::Active || phase == PhoneCallPhase::Answering;
}

// deviceType=3：本机仅免提扬声器通路；音量与系统 output_volume 同源（0–100）。
static esp_err_t ApplySpeakerVolume(Nt26Board* nt26, int volume, std::string& resp) {
    volume = std::clamp(volume, 0, 100);
    char cmd[24];
    std::snprintf(cmd, sizeof(cmd), "AT+CLVL=3,%d", volume);
    const esp_err_t err = RunAt(nt26, cmd, resp, kAtShortMs);
    if (err != ESP_OK || HasAtError(resp)) {
        ESP_LOGW(kTag, "operation=clvl volume=%d code=%d result=failed", volume, int(err));
        return err != ESP_OK ? err : ESP_FAIL;
    }
    ESP_LOGI(kTag, "operation=clvl volume=%d result=ok", volume);
    return ESP_OK;
}

static int CurrentOutputVolume() {
    if (auto* codec = Board::GetInstance().GetAudioCodec()) {
        return std::clamp(codec->output_volume(), 0, 100);
    }
    return 70;
}

static bool PrepareCallAudio(Nt26Board* nt26, const char* operation, std::string& resp, int& applied_volume) {
    const esp_err_t error = Board::GetInstance().SetCellularVoiceRoute(true);
    if (error != ESP_OK) {
        ESP_LOGE(kTag, "operation=%s stage=audio_route code=%d", operation, int(error));
        std::lock_guard<std::mutex> lock(s_mutex);
        s_snapshot.audio_route_error = error;
        return false;
    }
    const int volume = CurrentOutputVolume();
    applied_volume = ApplySpeakerVolume(nt26, volume, resp) == ESP_OK ? volume : -1;
    return true;
}

static void OnOutputVolumeChanged(int) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (PhaseNeedsCallVolume(s_snapshot.phase) && s_task != nullptr) {
        xTaskNotifyGive(s_task);
    }
}

// 从 +CLIP / +CLCC 行中取第一个引号内的号码，跨行或不合法时保持为空。
static void ExtractQuotedNumber(const char* line, char (&number)[kPhoneNumberMaxChars + 1]) {
    number[0] = '\0';
    const char* open = line;
    while (*open != '\0' && *open != '"' && *open != '\r' && *open != '\n') {
        ++open;
    }
    if (*open != '"') {
        return;
    }
    const char* close = std::strchr(open + 1, '"');
    if (close == nullptr) {
        return;
    }
    const size_t len = static_cast<size_t>(close - open - 1);
    if (len == 0 || len > kPhoneNumberMaxChars) {
        return;
    }
    char candidate[kPhoneNumberMaxChars + 1];
    std::memcpy(candidate, open + 1, len);
    candidate[len] = '\0';
    if (PhoneNumberValid(candidate)) {
        std::memcpy(number, candidate, len + 1);
    }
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

static int ClccPriority(PhoneClccState state) {
    switch (state) {
        case PhoneClccState::Active:
            return 4;
        case PhoneClccState::Alerting:
            return 3;
        case PhoneClccState::Dialing:
            return 2;
        case PhoneClccState::Incoming:
            return 1;
        default:
            return 0;
    }
}

static PhoneClccResult ParseClcc(const std::string& resp) {
    PhoneClccResult result;
    bool found = false;
    for (size_t pos = resp.find("+CLCC:"); pos != std::string::npos; pos = resp.find("+CLCC:", pos + 1)) {
        int id = 0;
        int dir = 0;
        int stat = 0;
        int mode = 0;
        if (std::sscanf(resp.c_str() + pos, "+CLCC: %d,%d,%d,%d", &id, &dir, &stat, &mode) != 4 || mode != 0) {
            continue;
        }
        PhoneClccState state = PhoneClccState::Unknown;
        switch (stat) {
            case 0:
            case 1:
                state = PhoneClccState::Active;
                break;
            case 2:
                state = PhoneClccState::Dialing;
                break;
            case 3:
                state = PhoneClccState::Alerting;
                break;
            case 4:
            case 5:
                state = PhoneClccState::Incoming;
                if (result.number[0] == '\0') {
                    ExtractQuotedNumber(resp.c_str() + pos, result.number);
                }
                break;
            default:
                break;
        }
        if (!found || ClccPriority(state) > ClccPriority(result.state)) {
            result.state = state;
        }
        found = true;
    }
    return result;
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

// 调用方持有 s_mutex，号码已校验或为空。
static void SetIncomingNumberLocked(const char* number) {
    if (s_snapshot.number[0] != '\0' || number[0] == '\0') {
        return;
    }
    std::memcpy(s_snapshot.number, number, std::strlen(number) + 1);
    ++s_snapshot.sequence;
}

// 振铃、拨号与接通共用状态轮询；振铃期间接听返回 None，由调用方切换音频。
static PhoneCallEnd MonitorCall(Nt26Board* nt26, std::string& resp, int applied_volume, bool ringing = false) {
    const int64_t dial_us = esp_timer_get_time();
    bool seen = false;
    bool clcc_supported = true;
    int failures = 0;
    int empty_polls = 0;
    PhoneClccState last_state = PhoneClccState::Unknown;
    esp_err_t last_error = ESP_OK;
    while (true) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kPollIntervalMs));
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_hangup_requested) {
                return ringing ? PhoneCallEnd::Rejected : PhoneCallEnd::LocalHangup;
            }
            if (ringing && s_snapshot.phase == PhoneCallPhase::Answering) {
                return PhoneCallEnd::None;
            }
        }
        const int64_t elapsed_us = esp_timer_get_time() - dial_us;
        if (ringing && elapsed_us > kRingTimeoutUs) {
            ESP_LOGI(kTag, "operation=ring result=timeout");
            return PhoneCallEnd::Missed;
        }
        if (!ringing) {
            const int volume = CurrentOutputVolume();
            if (volume != applied_volume && ApplySpeakerVolume(nt26, volume, resp) == ESP_OK) {
                applied_volume = volume;
            }
        }
        if (!clcc_supported) {
            continue;
        }
        resp.clear();
        const esp_err_t err = nt26->SendAtCommandCollectUntil("AT+CLCC", resp, kAtShortMs, "OK");
        const PhoneClccResult clcc = ParseClcc(resp);
        const PhoneClccState state = clcc.state;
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
        if (ringing) {
            std::lock_guard<std::mutex> lock(s_mutex);
            SetIncomingNumberLocked(clcc.number);
        }
        if (state != PhoneClccState::None) {
            empty_polls = 0;
        }
        if (ringing && state != PhoneClccState::None) {
            seen = true;
            continue;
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
            case PhoneClccState::Incoming:
            case PhoneClccState::Unknown:
                seen = true;
                break;
            case PhoneClccState::None:
                if (seen && resp.find("NO CARRIER") != std::string::npos) {
                    ESP_LOGI(kTag, "operation=monitor result=remote_hangup source=no_carrier");
                    return ringing ? PhoneCallEnd::Missed : PhoneCallEnd::RemoteHangup;
                }
                // 迟到的 ATD 应答可能提前结束本次 CLCC 收集，连续两次无呼叫才确认结束
                if (seen && ++empty_polls >= 2) {
                    ESP_LOGI(kTag, "operation=monitor result=remote_hangup source=clcc");
                    return ringing ? PhoneCallEnd::Missed : PhoneCallEnd::RemoteHangup;
                }
                if (elapsed_us > (ringing ? kIncomingSetupTimeoutUs : kSetupTimeoutUs) && (!ringing || !seen)) {
                    if (!ringing) {
                        ESP_LOGW(kTag, "operation=monitor result=no_call_in_clcc");
                    }
                    return ringing ? PhoneCallEnd::Missed : PhoneCallEnd::DialFailed;
                }
                break;
        }
    }
}

static void AppendLog(CallLogDirection direction, const char* number, std::time_t start_epoch) {
    CallLogEntry entry;
    entry.direction = direction;
    static_assert(sizeof(entry.number) > kPhoneNumberMaxChars);
    std::memcpy(entry.number, number, std::strlen(number) + 1);
    entry.start_epoch = start_epoch > kCallLogMinValidEpoch ? static_cast<int64_t>(start_epoch) : 0;
    const int64_t active_us = PhoneCallGetSnapshot().active_since_us;
    entry.duration_s = active_us > 0 ? static_cast<uint32_t>((esp_timer_get_time() - active_us) / 1000000) : 0;
    CallLogAppend(entry);
}

static void HangupCall(Nt26Board* nt26, std::string& resp) {
    const esp_err_t err = RunAt(nt26, "ATH", resp, kHangupTimeoutMs);
    const bool rejected = HasAtError(resp);
    if (err != ESP_OK || rejected) {
        ESP_LOGW(kTag, "operation=hangup stage=ath code=%d rejected=%d", int(err), rejected);
    }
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
    int applied_volume = -1;
    if (!PrepareCallAudio(nt26, "dial", resp, applied_volume)) {
        return PhoneCallEnd::AudioRouteFailed;
    }
    SetPhase(PhoneCallPhase::Dialing);
    // IMS 未注册时仍尝试拨号：部分运营商可回落到 2G/3G 语音
    PhoneCallEnd end = PhoneCallEnd::StartFailed;
    try {
        end = Dial(nt26, number, resp);
        if (end == PhoneCallEnd::None) {
            end = MonitorCall(nt26, resp, applied_volume);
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
        HangupCall(nt26, resp);
    }
    // 释放 PhoneCall 后可能立即进入待机并卸载 SD，须在此之前登记通话记录写入
    AppendLog(CallLogDirection::Outgoing, number, start_epoch);
    return end;
}

static PhoneCallEnd AnswerAndMonitor(Nt26Board* nt26, std::string& resp) {
    auto& board = Board::GetInstance();
    PhoneAudioRoute route{board};
    int applied_volume = -1;
    if (!PrepareCallAudio(nt26, "answer", resp, applied_volume)) {
        return PhoneCallEnd::AudioRouteFailed;
    }
    const esp_err_t err = RunAt(nt26, "ATA", resp, kDialTimeoutMs);
    if (HasCallFailure(resp)) {
        ESP_LOGW(kTag, "operation=answer stage=ata result=rejected");
        return resp.find("NO CARRIER") != std::string::npos ? PhoneCallEnd::Missed : PhoneCallEnd::AnswerFailed;
    }
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
        ESP_LOGW(kTag, "operation=answer stage=ata code=%d result=failed", int(err));
        return PhoneCallEnd::AnswerFailed;
    }
    SetPhase(PhoneCallPhase::Active);
    return MonitorCall(nt26, resp, applied_volume);
}

static PhoneCallEnd RunIncoming(std::time_t start_epoch) {
    std::optional<PowerNeedHold> awake(std::in_place, PowerNeed::StandbyInhibit);
    std::optional<PowerNeedHold> call;
    PhoneCallEnd end = PhoneCallEnd::StartFailed;
    {
        // 信号采样等短操作可能正占用模组，稍候再取
        std::optional<NetworkModemSession> modem;
        const int64_t deadline = esp_timer_get_time() + kModemSessionWaitUs;
        while (true) {
            modem.emplace();
            if (*modem || esp_timer_get_time() >= deadline) {
                break;
            }
            modem.reset();
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        Nt26Board* nt26 = CellularBoard();
        if (!*modem) {
            end = PhoneCallEnd::ModemBusy;
        } else if (nt26 == nullptr) {
            end = PhoneCallEnd::NeedCellular;
        } else {
            void (*listener)() = nullptr;
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                listener = s_incoming_listener;
            }
            if (listener != nullptr) {
                listener();
            }
            std::string resp;
            try {
                PhoneRingingSession ringing;
                PhoneRingerStart();
                end = MonitorCall(nt26, resp, -1, true);
                // 须先归还本地播放，再切换蜂窝音频选路
                if (!ringing.Stop()) {
                    std::lock_guard<std::mutex> lock(s_mutex);
                    s_snapshot.audio_route_error = ESP_ERR_TIMEOUT;
                    end = PhoneCallEnd::AudioRouteFailed;
                } else if (end == PhoneCallEnd::None) {
                    call.emplace(PowerNeed::PhoneCall);
                    awake.reset();
                    end = AnswerAndMonitor(nt26, resp);
                }
            } catch (const std::bad_alloc&) {
                ESP_LOGE(kTag, "operation=incoming result=no_memory");
                end = PhoneCallEnd::StartFailed;
            }
            SetPhase(PhoneCallPhase::Ending);
            if (end != PhoneCallEnd::RemoteHangup) {
                HangupCall(nt26, resp);
            }
        }
    }
    const PhoneCallSnapshot snap = PhoneCallGetSnapshot();
    // 未接通且无号码的多为残留振铃通知，不写入记录
    if (snap.active_since_us > 0 || snap.number[0] != '\0') {
        AppendLog(snap.active_since_us > 0 ? CallLogDirection::Incoming : CallLogDirection::Missed, snap.number,
                  start_epoch);
    }
    return end;
}

static void CallWorker(void*) {
    char number[kPhoneNumberMaxChars + 1];
    bool incoming = false;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        std::memcpy(number, s_snapshot.number, sizeof(number));
        incoming = s_snapshot.incoming;
    }
    const int64_t start_us = esp_timer_get_time();
    const std::time_t start_epoch = std::time(nullptr);
    PhoneCallEnd end = PhoneCallEnd::StartFailed;
    try {
        end = incoming ? RunIncoming(start_epoch) : RunCall(number, start_epoch);
    } catch (const std::bad_alloc&) {
        ESP_LOGE(kTag, "operation=call result=no_memory");
    }
    ESP_LOGI(kTag, "operation=call result=end incoming=%d reason_code=%d elapsed_ms=%lld", incoming ? 1 : 0,
             static_cast<int>(end), static_cast<long long>((esp_timer_get_time() - start_us) / 1000));
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_snapshot.phase = PhoneCallPhase::Idle;
        s_snapshot.last_end = end;
        ++s_snapshot.sequence;
        s_running = false;
        s_task = nullptr;
        s_last_end_us = esp_timer_get_time();
    }
    vTaskDelete(nullptr);
}

// 调用方持有 s_mutex；number 已校验或为空
static bool StartWorkerLocked(bool incoming, const char* number) {
    ++s_snapshot.call_id;
    s_hangup_requested = false;
    s_snapshot.phase = incoming ? PhoneCallPhase::Incoming : PhoneCallPhase::Preparing;
    s_snapshot.last_end = PhoneCallEnd::None;
    s_snapshot.active_since_us = 0;
    s_snapshot.audio_route_error = ESP_OK;
    s_snapshot.incoming = incoming;
    std::memcpy(s_snapshot.number, number, std::strlen(number) + 1);
    ++s_snapshot.sequence;
    s_running = true;
    if (FirmwareCreateTask(CallWorker, "phone_call", kStackBytes, nullptr, 5, &s_task, tskNO_AFFINITY, 0) != pdPASS) {
        s_running = false;
        s_task = nullptr;
        s_snapshot.phase = PhoneCallPhase::Idle;
        s_snapshot.last_end = PhoneCallEnd::StartFailed;
        ++s_snapshot.sequence;
        ESP_LOGE(kTag, "operation=%s stage=create_task result=unavailable", incoming ? "incoming" : "dial");
    }
    return s_running;
}

// 在模组主任务中执行，只解析和投递，不得发送 AT 命令
static void OnVoiceUrc(const std::string& urc) {
    char number[kPhoneNumberMaxChars + 1] = {};
    const size_t clip = urc.find("+CLIP:");
    if (clip != std::string::npos) {
        ExtractQuotedNumber(urc.c_str() + clip, number);
    }
    const bool ring = clip != std::string::npos || urc.find("RING") != std::string::npos;
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_running) {
        if (s_snapshot.incoming) {
            SetIncomingNumberLocked(number);
        }
        if (s_task != nullptr && urc.find("NO CARRIER") != std::string::npos) {
            xTaskNotifyGive(s_task);
        }
        return;
    }
    if (!ring || (s_last_end_us != 0 && esp_timer_get_time() - s_last_end_us < kRingCooldownUs)) {
        return;
    }
    ESP_LOGI(kTag, "operation=incoming result=ringing has_number=%d", number[0] != '\0' ? 1 : 0);
    StartWorkerLocked(true, number);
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

void PhoneCallInit() {
    Nt26Board* nt26 = CellularBoard();
    if (nt26 != nullptr) {
        nt26->SetVoiceUrcCallback(OnVoiceUrc);
        if (auto* codec = Board::GetInstance().GetAudioCodec()) {
            codec->SetOutputVolumeListener(OnOutputVolumeChanged);
        }
    }
}

void PhoneCallSetIncomingListener(void (*listener)()) {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_incoming_listener = listener;
}

bool PhoneCallDial(const char* number) {
    if (!PhoneNumberValid(number)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_running) {
        return false;
    }
    return StartWorkerLocked(false, number);
}

void PhoneCallAnswer() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_running || s_snapshot.phase != PhoneCallPhase::Incoming || s_hangup_requested) {
        return;
    }
    s_snapshot.phase = PhoneCallPhase::Answering;
    ++s_snapshot.sequence;
    if (s_task != nullptr) {
        xTaskNotifyGive(s_task);
    }
}

void PhoneCallReject() {
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_snapshot.phase != PhoneCallPhase::Incoming) {
            return;
        }
    }
    PhoneCallHangup();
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

bool PhoneCallSendDtmf(char digit) {
    if (!((digit >= '0' && digit <= '9') || digit == '*' || digit == '#')) {
        return false;
    }
    PhoneCallPhase phase;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        phase = s_snapshot.phase;
    }
    if (!PhaseNeedsCallVolume(phase)) {
        return false;
    }
    Nt26Board* nt26 = CellularBoard();
    if (nt26 == nullptr) {
        return false;
    }
    char cmd[24];
    std::snprintf(cmd, sizeof(cmd), "AT+VTS=\"%c\"", digit);
    std::string resp;
    if (RunAt(nt26, cmd, resp, kAtShortMs) != ESP_OK || HasAtError(resp)) {
        ESP_LOGW(kTag, "operation=vts result=failed");
        return false;
    }
    return true;
}
