#pragma once

#include <cstddef>
#include <cstdint>

constexpr uint8_t kKeyKeyButtonsInputReport = 1;     // HID Report Reference 的输入报告类型
constexpr uint8_t kKeyKeyButtonsReportId = 1;        // 键盘输入报告编号
constexpr uint8_t kKeyKeyButtonsInvalid = 0xff;      // 不支持的报告
constexpr uint8_t kKeyKeyButtonsPreviousHid = 0x4b;  // Keyboard PageUp
constexpr uint8_t kKeyKeyButtonsNextHid = 0x4e;      // Keyboard PageDown

/** @brief 判断 KeyKey Mini/Pro 的按键输入报告 */
inline bool KeyKeyButtonsIsButtonReport(uint8_t id, uint8_t type) {
    return type == kKeyKeyButtonsInputReport && id == kKeyKeyButtonsReportId;
}

/** @brief 解码 8 字节键盘报告；0 松开，1 上一页，2 下一页 */
inline uint8_t KeyKeyButtonsDecode(uint8_t report_id, const uint8_t* data, size_t size) {
    if (!data || report_id != kKeyKeyButtonsReportId || size != 8) {
        return kKeyKeyButtonsInvalid;
    }
    switch (data[2]) {
        case 0:
            return 0;
        case kKeyKeyButtonsPreviousHid:
            return 1;
        case kKeyKeyButtonsNextHid:
            return 2;
        default:
            return kKeyKeyButtonsInvalid;
    }
}
