#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "battery_gauge.h"

#if BOARD_BATTERY_USE_CHIP_SOC
#include "infra/storage/settings.h"

#define TAG "Bq27220Gauge"

static constexpr uint8_t kRegVoltage = 0x08;
static constexpr uint8_t kRegBatteryStatus = 0x0A;
static constexpr uint8_t kRegCurrent = 0x0C;
static constexpr uint8_t kRegRemainingCapacity = 0x10;
static constexpr uint8_t kRegFullChargeCapacity = 0x12;
static constexpr uint8_t kRegSoc = 0x2C;
static constexpr uint8_t kRegOperationStatus = 0x3A;
static constexpr uint8_t kRegDesignCapacity = 0x3C;
static constexpr uint16_t kConfigUpdate = 1u << 10;
static constexpr uint16_t kSecurityMask = 3u << 1;
static constexpr uint16_t kBatteryPresent = 1u << 3; // BatteryStatus.BATTPRES
static constexpr uint16_t kInitializationComplete = 1u << 5; // OperationStatus.INITCOMP
static constexpr uint16_t kGaugingSuspended = kConfigUpdate | 1u; // CFGUPDATE 或 CALMD
static_assert(BOARD_BATTERY_DESIGN_CAPACITY_MAH > 0 && BOARD_BATTERY_DESIGN_CAPACITY_MAH <= 32767,
              "Battery design capacity must be within 1..32767 mAh");

bool BatteryGauge::WriteWord(uint8_t reg, uint16_t value) {
    // 两板电源总线均为 100kHz，命令字及校验提交使用一次连续写事务。
    uint8_t data[] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)};
    if (!TransferRegister(reg, data, sizeof(data), true)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    return true;
}

bool BatteryGauge::WaitOperationStatus(uint16_t mask, uint16_t expected, uint16_t& status) {
    for (int i = 0; i <= 10; ++i) {
        if (i > 0) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        if (!ReadU16(kRegOperationStatus, &status)) {
            return false;
        }
        if ((status & mask) == expected) {
            return true;
        }
    }
    ESP_LOGW(TAG, "operation=wait_status result=timeout mask=0x%04x expected=0x%04x actual=0x%04x",
             mask, expected, status);
    return false;
}

bool BatteryGauge::UpdateDataWord(uint16_t address, uint16_t value) {
    if (!WriteWord(0x3E, address)) {
        return false;
    }
    uint8_t block[36];
    if (!TransferRegister(0x3E, block, sizeof(block)) || block[0] != (address & 0xff) ||
        block[1] != (address >> 8) || block[35] < 6 || block[35] > sizeof(block)) {
        ESP_LOGW(TAG, "operation=data_word stage=read result=invalid_block address=0x%04x", address);
        return false;
    }
    uint8_t sum = 0;
    for (unsigned i = 0; i < block[35] - 2u; ++i) {
        sum += block[i];
    }
    if (static_cast<uint8_t>(sum + block[34]) != 0xff) {
        ESP_LOGW(TAG, "operation=data_word stage=read result=checksum address=0x%04x", address);
        return false;
    }
    if (((block[2] << 8) | block[3]) == value) {
        return true;
    }
    // 地址小端、参数大端，校验和与长度只覆盖本次提交的单个参数。
    block[2] = static_cast<uint8_t>(value >> 8);
    block[3] = static_cast<uint8_t>(value);
    if (!TransferRegister(0x3E, block, 4, true)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    const uint8_t checksum = 0xff - (block[0] + block[1] + block[2] + block[3]);
    if (!WriteWord(0x60, checksum | (6u << 8))) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    uint8_t verify[4];
    if (!WriteWord(0x3E, address) || !TransferRegister(0x3E, verify, sizeof(verify)) ||
        verify[0] != block[0] || verify[1] != block[1] || ((verify[2] << 8) | verify[3]) != value) {
        ESP_LOGW(TAG, "operation=data_word stage=verify result=failed address=0x%04x", address);
        return false;
    }
    return true;
}

bool BatteryGauge::ConfigureBq27220() {
    constexpr uint16_t factoryCapacity = 3000;
    constexpr uint16_t designCapacity = BOARD_BATTERY_DESIGN_CAPACITY_MAH;
    constexpr int configVersion = 1; // 充电电压、满充窗口或配置流程变化时递增
    uint16_t status = 0;
    uint16_t fcc = 0;
    uint16_t design = 0;
    // 主控可能在上次配置期间复位；先退出残留配置模式，再读取计量参数。
    if (!ReadU16(kRegOperationStatus, &status)) {
        return false;
    }
    if ((status & kConfigUpdate) &&
        (!WriteWord(0x00, 0x0092) || !WaitOperationStatus(kConfigUpdate, 0, status))) {
        return false;
    }
    if (!(status & kInitializationComplete) &&
        !WaitOperationStatus(kInitializationComplete, kInitializationComplete, status)) {
        return false;
    }
    if (!ReadU16(kRegFullChargeCapacity, &fcc) || !ReadU16(kRegDesignCapacity, &design)) {
        return false;
    }
    Settings settings("bq27220", true);
    const bool initialized = settings.GetBool("fcc_init");
    const int version = settings.GetInt("config_ver");
    if (settings.ReadFailed()) {
        ESP_LOGW(TAG, "operation=gauge_config stage=read_init_flag result=failed");
        return false;
    }
    // 普通配置位于易失 RAM，必须同时核对芯片状态和设计容量。FCC 可随学习变化。
    if (version == configVersion && initialized && design == designCapacity && fcc != 0 &&
        (status & (kSecurityMask | kGaugingSuspended)) == kSecurityMask) {
        ESP_LOGI(TAG, "operation=gauge_config result=retained design_mah=%u fcc_mah=%u", design, fcc);
        return true;
    }
    if (version && (!settings.EraseKey("config_ver") || !settings.Commit())) {
        ESP_LOGW(TAG, "operation=gauge_config stage=invalidate result=failed");
        return false;
    }
    const bool seed_fcc = fcc == factoryCapacity &&
                          (design == factoryCapacity || (!initialized && design == designCapacity));
    ESP_LOGI(TAG, "operation=capacity action=%s design_mah=%u fcc_mah=%u",
             seed_fcc ? "initialize" : "preserve", design, fcc);
    bool access = true;
    // 采用 Espressif BQ27220 驱动的解封顺序，与 SLUUBD4A 第 3.3 节不同。
    if ((status & kSecurityMask) == kSecurityMask) {
        access = false;
        // 短暂锁定期间需要重新发送序列，仅等待状态无法完成解封。
        for (int i = 0; i < 17; ++i) {
            if (!WriteWord(0x00, 0x0414) || !WriteWord(0x00, 0x3672)) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(500));
            if (!ReadU16(kRegOperationStatus, &status)) {
                break;
            }
            const uint16_t security = status & kSecurityMask;
            if (security == (2u << 1) || security == (1u << 1)) {
                access = true;
                break;
            }
        }
        if (!access) {
            ESP_LOGW(TAG, "operation=gauge_config stage=unseal result=failed status=0x%04x",
                     status);
        } else {
            ESP_LOGI(TAG, "operation=gauge_config stage=unseal result=ok status=0x%04x",
                     status);
        }
    }
    if (access && (status & kSecurityMask) != (1u << 1)) {
        access = WriteWord(0x00, 0xffff) && WriteWord(0x00, 0xffff) &&
                 WaitOperationStatus(kSecurityMask, 1u << 1, status);
        if (!access) {
            ESP_LOGW(TAG, "operation=gauge_config stage=full_access result=failed");
        }
    }
    const bool entered = access && WriteWord(0x00, 0x0090);
    // 手册要求进入配置模式后至少等待两秒再读取状态。
    if (access) {
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    const bool updated = entered && WaitOperationStatus(kConfigUpdate, kConfigUpdate, status) &&
                         (!seed_fcc || UpdateDataWord(0x929D, designCapacity)) &&
                         UpdateDataWord(0x929F, designCapacity) &&
                         UpdateDataWord(0x91FD, 4400) && UpdateDataWord(0x92A5, 100);
    // 首次载入 FCC 需要重新初始化计量，普通启动保留 SOC 和累计容量。
    const bool reinit = updated && seed_fcc;
    const bool exited = !access || (WriteWord(0x00, reinit ? 0x0091 : 0x0092) &&
                                    WaitOperationStatus(kConfigUpdate, 0, status) &&
                                    (!reinit || WaitOperationStatus(kInitializationComplete, kInitializationComplete, status)));
    const bool sealed = WriteWord(0x00, 0x0030) && WaitOperationStatus(kSecurityMask, kSecurityMask, status);
    if (!exited || !sealed) {
        ESP_LOGE(TAG, "operation=gauge_config stage=cleanup exited=%d sealed=%d", exited, sealed);
        return false;
    }
    if (!updated) {
        return false;
    }
    if (!ReadU16(kRegDesignCapacity, &design) || design != designCapacity ||
        !ReadU16(kRegFullChargeCapacity, &fcc) || !fcc || (seed_fcc && fcc != designCapacity)) {
        ESP_LOGW(TAG, "operation=gauge_config stage=verify_capacity result=failed");
        return false;
    }
    if ((!initialized && !settings.SetBool("fcc_init", true)) ||
        !settings.SetInt("config_ver", configVersion) || !settings.Commit()) {
        ESP_LOGW(TAG, "operation=gauge_config stage=save result=failed");
        return false;
    }
    ESP_LOGI(TAG, "operation=gauge_config result=verified design_mah=%u fcc_mah=%u", design, fcc);
    return true;
}

bool BatteryGauge::SampleBq27220() {
    const int64_t now = esp_timer_get_time();
    if (last_sample_us_ && now - last_sample_us_ < kSamplePeriodUs) {
        return battery_snapshot_.load() != 0;
    }
    last_sample_us_ = now;
    sample_ = {true};
    // 连续读取至设计容量，复用原始采样，不额外轮询容量寄存器。
    uint8_t data[kRegDesignCapacity - kRegVoltage + 2];
    if (!TransferRegister(kRegVoltage, data, sizeof(data))) {
        return false;
    }
    auto word = [&](uint8_t reg) {
        const size_t offset = reg - kRegVoltage;
        return static_cast<uint16_t>(data[offset] | (static_cast<uint16_t>(data[offset + 1]) << 8));
    };
    const uint16_t mv = word(kRegVoltage);
    const uint16_t soc = word(kRegSoc);
    const uint16_t status = word(kRegOperationStatus);
    const bool gauging = (word(kRegBatteryStatus) & kBatteryPresent) &&
                         (status & kInitializationComplete) && !(status & kGaugingSuspended);
    const bool voltage_valid = mv >= 2500 && mv <= 5000;
    sample_.mv = voltage_valid ? mv : 0;
    sample_.ma = static_cast<int16_t>(word(kRegCurrent));
    if (gauging && word(kRegDesignCapacity) != BOARD_BATTERY_DESIGN_CAPACITY_MAH) {
        ready_ = false;
        return ReportError("design_capacity", word(kRegDesignCapacity), kRegDesignCapacity);
    }
    const bool soc_valid = voltage_valid && gauging && soc <= 100 && word(kRegFullChargeCapacity) != 0;
    if (!soc_valid) {
        return ReportError("soc_invalid", status, kRegOperationStatus);
    }
    sample_.percent = soc;
    sample_.design_mah = word(kRegDesignCapacity);
    sample_.full_mah = word(kRegFullChargeCapacity);
    sample_.remaining_mah = word(kRegRemainingCapacity);
    if (displayed_soc_ < 0 || soc > displayed_soc_) {
        displayed_soc_ = soc;
        last_soc_step_us_ = now;
    } else if (soc < displayed_soc_ && now - last_soc_step_us_ >= kSocStepUs) {
        --displayed_soc_;
        last_soc_step_us_ = now;
    }
    PublishLevel(displayed_soc_, sample_.ma > 5 && displayed_soc_ < 100, sample_.ma < -5);
    return true;
}
#endif
