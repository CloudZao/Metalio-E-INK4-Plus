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
};

struct PhoneCallSnapshot {
    PhoneCallPhase phase = PhoneCallPhase::Idle;  // 当前通话阶段
    PhoneCallEnd last_end = PhoneCallEnd::None;   // 最近一次结束原因，新呼叫开始时清空
    uint32_t sequence = 0;                        // 每次阶段或结束原因变化递增
    int64_t active_since_us = 0;                  // 接通时的单调时钟微秒数，未接通为零
    esp_err_t audio_route_error = ESP_OK;         // 最近一次音频选路失败的原始错误码
};

/** @brief 号码长度 1–20，仅含数字、* 和 #，+ 只允许在开头。 */
bool PhoneNumberValid(const char* number);

/**
 * @brief 后台发起语音呼叫；通话期间保持满功率、功放与蜂窝音频选路。
 * @param number 须满足 PhoneNumberValid
 * @return 已接纳返回 true；号码无效、已有通话或任务创建失败返回 false
 */
bool PhoneCallDial(const char* number);

/** @brief 请求挂断当前呼叫，未在通话时不执行操作。 */
void PhoneCallHangup();

/** @brief 读取通话状态快照，可在任意任务调用。 */
PhoneCallSnapshot PhoneCallGetSnapshot();
