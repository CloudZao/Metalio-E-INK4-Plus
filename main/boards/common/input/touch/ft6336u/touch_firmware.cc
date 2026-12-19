#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "sdkconfig.h"
#include "touch_firmware.h"
#include "boards/common/bus/i2c/shared_i2c_bus.h"
#include "boards/common/display/epdiy/panel/epd_board_adapter.h"
#include "config.h"
#include "ft6336u_upgrade_protocol.h"

static constexpr const char* TAG = "touch_upgrade";

#if BOARD_TOUCH_UPGRADE_ON_BOOT
extern const uint8_t firmware_start[] asm("_binary_ft6336u_v04_app_bin_start");
extern const uint8_t firmware_end[] asm("_binary_ft6336u_v04_app_bin_end");
#endif

struct TouchFirmwareTransport {
    uint8_t reported_ids = 0;

    bool Write(const uint8_t* bytes, size_t size) {
        return shared_i2c_bus_transmit_locked(I2C_NUM_1, TOUCH_I2C_ADDR, bytes, size, 500) == ESP_OK;
    }

    bool Read(const uint8_t* command, size_t command_size, uint8_t* output, size_t size) {
        const esp_err_t err =
            shared_i2c_bus_transmit_receive_locked(I2C_NUM_1, TOUCH_I2C_ADDR, command, command_size, output, size, 500);
        const uint8_t bit = command[0] == 0xa3   ? 1
                            : command[0] == 0x9f ? 2
                            : command[0] == 0xa6 ? 4
                            : command[0] == 0x90 ? 8
                                                 : 0;
        if (bit && !(reported_ids & bit)) {
            reported_ids |= bit;
            ESP_LOGI(TAG, "ID reg=0x%02X result=%s byte0=0x%02X byte1=0x%02X", command[0],
                     esp_err_to_name(err), err == ESP_OK ? output[0] : 0, err == ESP_OK && size > 1 ? output[1] : 0);
        }
        return err == ESP_OK;
    }

    void Delay(int ms) {
        vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(ms)));
    }
};

static bool CheckController(TouchFirmwareTransport& io, bool upgrade) {
    #if BOARD_TOUCH_UPGRADE_ON_BOOT
    if (upgrade) {
        int attempts = 0;
        const auto result = Ft6336uUpgradeRun(io, firmware_start, firmware_end - firmware_start, &attempts);
        if (result != Ft6336uUpgradeResult::Current && result != Ft6336uUpgradeResult::Updated) {
            ESP_LOGW(TAG, "upgrade failed result=%d attempts=%d", static_cast<int>(result), attempts);
            return false;
        }
        ESP_LOGI(TAG, "touch firmware %s; attempts=%d",
                 result == Ft6336uUpgradeResult::Updated ? "updated and verified V04" : "already current; skipped",
                 attempts);
        return true;
    }
    #else
    (void)upgrade;
    #endif
    // 关闭升级或异常恢复时只确认应用可用，不重新刷写。
    const uint8_t id_reg = 0xa3, id2_reg = 0x9f;
    uint8_t chip = 0, chip2 = 0;
    return io.Read(&id_reg, 1, &chip, 1) && chip == 0x64 && io.Read(&id2_reg, 1, &chip2, 1) && chip2 == 0x26;
}

bool TouchFirmware_PrepareOnBoot() {
    // 复位线与 4G 共用，所有硬件复位均在网络初始化前完成。
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt) {
            ESP_LOGW(TAG, "touch init failed, resetting before retry");
        }
        epd_board_adapter_tp_reset();
        if (!shared_i2c_bus_lock(1000)) {
            ESP_LOGW(TAG, "touch init I2C lock timeout");
            continue;
        }
        TouchFirmwareTransport io;
        bool ready = CheckController(io, attempt == 0);
        if (ready) {
            // 按下期间 INT 保持低电平，下降沿启动采样。
            const uint8_t mode = 0;
            const esp_err_t err = shared_i2c_bus_write_reg_locked(I2C_NUM_1, TOUCH_I2C_ADDR, 0xa4, &mode, 1, 50);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "touch INT mode write failed (%s)", esp_err_to_name(err));
                ready = false;
            }
        }
        shared_i2c_bus_unlock();
        if (ready) {
            return true;
        }
    }
    ESP_LOGE(TAG, "touch recovery failed, input disabled");
    return false;
}
