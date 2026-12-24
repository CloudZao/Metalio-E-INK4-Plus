#pragma once

#include "bluetooth_control.h"

enum class BtDeviceAction { Load, Remember, Remove };

/** @brief 在存储任务中读取或更新指定挂载代次的记录，成功后返回最新列表。 */
bool BluetoothUpdateDevices(BtDeviceAction action, const BtDevice& device, unsigned generation,
                            std::vector<BtDevice>& devices);
