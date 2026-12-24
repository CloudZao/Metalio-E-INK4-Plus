#pragma once
#include <string>
#include "infra/image/raster_image.h"

struct DeviceProfile {
    std::string owner; // 当前绑定标识
    std::string nickname;
    RasterImage avatar;
    int picture = 0; // 头像版本
    int profile = 0; // 昵称版本
    int epoch = 0; // 本机恢复出厂代次
    unsigned mount = 0;
    bool has_avatar = false;
    bool rebuild = false; // 本地资料缺失，需要请求完整副本
    bool owner_changed = false; // 换绑后即使同步失败也要清除旧显示
    bool ack_picture = false;
    bool ack_profile = false;
};

/** @brief 读取当前设备的本地资料，按显示尺寸解码头像。 */
bool DeviceProfileLoad(DeviceProfile& data, int size);

/** @brief 仅在用户信息页联网后同步一次，成功应用后由界面确认。 */
bool DeviceProfileSync(DeviceProfile& data, int size);

/** @brief 确认当前绑定下已保存并显示的分项。 */
void DeviceProfileConfirm(const DeviceProfile& data);

/** @brief 恢复出厂时作废旧资料，仅清理在场卡上的本机目录。 */
bool DeviceProfileReset(bool mounted);
