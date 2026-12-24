#pragma once
#include <cstdint>
#include <functional>

/** @brief OTA 包前 32 字节头，按小端解析 */
struct BtChipOtaHeader {
    uint16_t vid = 0;           // 厂商 ID
    uint16_t pid = 0;           // 产品 ID
    uint16_t device_class = 0;  // 设备类别
    uint16_t mcu_ver = 0;       // 打包工具写入的版本计数，与 AT+GVER 不是同一套编号
    uint16_t flag = 0;          // 断点续传标志
    uint16_t crc = 0;           // 头之后数据的 CRC-16/CCITT-FALSE
    uint32_t len = 0;           // 头之后数据的长度
    uint32_t addr1 = 0;         // 数据在芯片 Flash 中的起始地址
    uint32_t addr2 = 0;         // MCU/ENV/DSP 数据起始地址
    uint32_t ota_ver = 0;       // OTA 版本，未填写时为 0xFFFFFFFF
};

enum class BtChipOtaError {
    None,      // 升级完成并已通知芯片重启
    File,      // 升级包无法读取或格式不对
    Enter,     // 串口被占用，或 AT+OTA=1 失败
    Query,     // 0x01 没有收到就绪的 0x02
    Request,   // 0x03 没有收到 0x04
    Rejected,  // 芯片拒绝升级
    Data,      // 数据帧发送失败
    PageCheck, // 分段 CRC 超时或重传次数用尽
    Verify,    // 0x07 没有收到成功的 0x08
};

/** @brief 返回错误阶段名称，用于日志 */
const char* BtChipOta_ErrorName(BtChipOtaError error);

/** @brief 校验升级包长度和整包 CRC，可选输出头部字段 */
bool BtChipOta_ValidateFile(const char* path, BtChipOtaHeader* header);

/**
 * @brief 通过 UART1 执行完整升级：AT+OTA=1 进入 OTA 模式，再按 0x01 到 0x0B 发送升级包
 * @param progress 已发送比例回调，0 到 100，在调用线程执行
 * @note 阻塞直到结束，期间独占蓝牙串口；芯片固件需 V1.11 及以上
 */
BtChipOtaError BtChipOta_Run(const char* path, const std::function<void(int)>& progress);

/**
 * @brief 开机兜底：发送 0x0B 中止重启（0B 00 01 00 01），让卡在 OTA 模式的芯片清掉升级状态并重启回正常固件
 * @return false 表示串口被占用或发送失败
 * @note 不等待芯片应答；内部等待约 2 秒供芯片重启
 */
bool BtChipOta_SendAbortReboot();
