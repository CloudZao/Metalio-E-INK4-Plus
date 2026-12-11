#include <driver/i2c_master.h>
#include "rtc_service.h"
#include "boards/common/bus/i2c/shared_i2c_bus.h"
#include "boards/common/bus/i2c/power_i2c.h"
#include "boards/common/rtc/pcf8563/pcf8563.h"
#include "config.h"
#include "infra/time/time_service.h"

void RtcService_Init(void) {
    const power_i2c_t bus = {I2C_NUM_1, shared_i2c_bus_lock, shared_i2c_bus_unlock, shared_i2c_bus_device_locked};
    if (Pcf8563::GetInstance().Begin(&bus, PCF8563_I2C_ADDR)) {
        TimeServiceRestoreRtc();
    }
}
