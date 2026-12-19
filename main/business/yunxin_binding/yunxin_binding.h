#pragma once

#include <string>
#include <cstdint>
#include <esp_err.h>

class YunxinBinding {
public:
    /** @brief 当前板型和云服务是否使用国际版扫码绑定 */
    static bool Enabled();

    /** @brief 当前国际版网易设备是否仍需完成扫码绑定 */
    static bool NeedsBinding();

    /** @brief 查询是否已有有效的待绑定二维码，不复制二维码数据。 */
    static bool HasBindingQr();

    struct Snapshot {
        std::string qr_content;  // 当前绑定二维码数据
        bool request_failed = false;     // 最近请求是否失败
        uint32_t revision = UINT32_MAX;       // 状态版本
    };

    /** @brief 仅在绑定状态或二维码变化时更新快照，首次读取返回 true */
    static bool ReadChanges(Snapshot& snapshot);

    /** @brief 是否已到下一次查询时间 */
    static bool IsDue();

    /** @brief 查询绑定状态并更新二维码；仅由串行网络任务调用，成功时写入 active */
    static esp_err_t Check(bool& active);
};
