#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

constexpr int kAddrHexLen = 12;
enum class AudioClient : uint32_t;
enum class BtMode : uint8_t { kNone = 0, kMode1, kMode2, kMode3, kMode5 = 5 };
enum class ConnState : uint8_t { kIdle, kConnecting, kConnected };

struct BtDevice {
    char address[kAddrHexLen + 1] = {};
    char name[64] = {};
};

struct BluetoothControlSnapshot {
    uint32_t revision = 0;
    uint32_t devices_revision = 0;
    uint32_t status_revision = 0; // 仅状态提示发生更新时递增
    char status[128] = {};
    char name[64] = {};
    char last_address[kAddrHexLen + 1] = {};
    bool scanning = false;
    uint32_t saved_revision = 0;
    std::vector<BtDevice> saved;
    ConnState connection = ConnState::kIdle;
    std::vector<BtDevice> devices;
};

/** @brief 接入UART附加接收；控制能力持续接收在途操作的确认，不依赖页面。 */
void BluetoothStartControl();

/** @brief 读取发生变更的状态快照，无变更时不复制设备列表。 */
bool BluetoothReadControl(BluetoothControlSnapshot& snapshot);

/** @brief 查询当前已确认的模块模式。 */
BtMode BluetoothCurrentMode();

/** @brief 查询是否有模式切换或复位操作尚未收尾。 */
bool BluetoothCommandsBusy();

/** @brief 请求切换模块模式，投递失败保留原模式并归还忙碌状态。 */
bool Bluetooth_send_mode_command(BtMode mode);

/** @brief 查询模块名称，串口事务繁忙时返回false。 */
bool Bluetooth_query_name();

/** @brief 发送界面预设的HID指令，释放按键时允许越过模式忙标记。 */
bool Bluetooth_send_hid_shortcut(const char* shortcut);

/** @brief 提交耳机扫描。 */
bool BluetoothScanDevices();

/** @brief 在存储任务中重新读取已保存设备。 */
void BluetoothLoadDevices();

/** @brief 连接附近或已保存的设备，换机时先等待旧链路断开。 */
void BluetoothConnectDevice(const BtDevice& device);

/** @brief 移除本地记录，当前连接还需等待芯片确认清除配对。 */
void BluetoothForgetDevice(const BtDevice& device);

/** @brief 在语音或录音工作任务中切换通路，开麦前限时等待 SCO 确认。 */
void BluetoothRequestVoicePath(AudioClient client, bool need_mic);

/** @brief 提交模块复位；复位前等待调用方提供的安全窗口，不借用页面。 */
bool BluetoothResetModule(std::function<bool()> ready);

/** @brief 停止页面监听，保留模式二链路事件接收。 */
void BluetoothLeaveControlPage();
