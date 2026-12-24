#pragma once
#include <cstdint>
#include <esp_err.h>

inline constexpr unsigned kPhoneNumberMaxChars = 20;  // 号码字符数上限，不含字符串结束符

enum class PhoneCallPhase : uint8_t {
    Idle,       // 无通话
    Preparing,  // 检查网络、SIM 并占用模组
    Dialing,    // 已发起呼叫，尚未振铃
    Alerting,   // 对方振铃
    Active,     // 通话中
    Ending,     // 正在挂断并恢复音频选路
    Incoming,   // 来电振铃，等待接听或拒接
    Answering,  // 已请求接听，正在选路并发送接听命令
};

enum class PhoneCallEnd : uint8_t {
    None,              // 尚未结束过通话
    LocalHangup,       // 本机挂断
    RemoteHangup,      // 对方挂断或拒接
    NeedCellular,      // 当前为 Wi-Fi 模式
    CellularOff,       // 4G 用户开关已关闭
    InternalSim,       // 内置卡不支持语音
    SimNotReady,       // SIM 未就绪
    ModemBusy,         // 模组被切卡、产测等操作占用
    DialFailed,        // 拨号指令失败或未建立呼叫
    Busy,              // 对方忙
    NetworkLost,       // 通话中模组不可用
    StartFailed,       // 任务创建失败或运行时内存不足
    NoVolte,           // IMS 未注册，4G 下无法建立语音呼叫
    AudioRouteFailed,  // 音频选路失败，未发送拨号命令
    Rejected,          // 本机拒接来电
    Missed,            // 来电未接：对方先挂断或振铃超时
    AnswerFailed,      // 接听命令失败
};

struct PhoneCallSnapshot {
    PhoneCallPhase phase = PhoneCallPhase::Idle;  // 当前通话阶段
    PhoneCallEnd last_end = PhoneCallEnd::None;   // 最近一次结束原因，新呼叫开始时清空
    uint32_t sequence = 0;                        // 每次阶段、结束原因或来电号码变化递增
    uint32_t call_id = 0;                         // 每次呼叫开始递增，供延后界面操作核对身份
    int64_t active_since_us = 0;                  // 接通时的单调时钟微秒数，未接通为零
    esp_err_t audio_route_error = ESP_OK;         // 最近一次音频选路失败的原始错误码
    bool incoming = false;                        // 当前或最近一次呼叫是否为来电
    char number[kPhoneNumberMaxChars + 1] = {};   // 呼叫号码；来电时运营商未提供则为空，可能稍后补上
};

/** @brief 号码长度 1–20，仅含数字、* 和 #，+ 只允许在开头。 */
bool PhoneNumberValid(const char* number);

/** @brief 注册模组来电通知；非蜂窝板卡不执行操作，启动阶段调用一次。 */
void PhoneCallInit();

/**
 * @brief 设置来电开始振铃时的通知，用于打开来电界面
 * @note 在通话工作任务中调用，不得阻塞；界面操作须自行投递到 UI 线程。
 */
void PhoneCallSetIncomingListener(void (*listener)());

/**
 * @brief 后台发起语音呼叫；通话期间保持满功率、功放与蜂窝音频选路。
 * @param number 须满足 PhoneNumberValid
 * @return 已接纳返回 true；号码无效、已有通话或任务创建失败返回 false
 */
bool PhoneCallDial(const char* number);

/** @brief 接听正在振铃的来电，非振铃阶段不执行操作。 */
void PhoneCallAnswer();

/** @brief 拒接正在振铃的来电，非振铃阶段不执行操作。 */
void PhoneCallReject();

/** @brief 请求挂断当前呼叫，振铃阶段等同拒接，未在通话时不执行操作。 */
void PhoneCallHangup();

/** @brief 读取通话状态快照，可在任意任务调用。 */
PhoneCallSnapshot PhoneCallGetSnapshot();

/**
 * @brief 通话中发送单个 DTMF 音（AT+VTS）。
 * @param digit 仅允许 0–9、*、#
 * @return 命令成功返回 true；非接通阶段、字符无效或 AT 失败返回 false。
 */
bool PhoneCallSendDtmf(char digit);
