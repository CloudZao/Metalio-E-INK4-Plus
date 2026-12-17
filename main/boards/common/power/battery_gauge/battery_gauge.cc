#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "battery_gauge.h"

#define TAG "BatteryGauge"

static constexpr uint8_t kRegVoltage = 0x08;
static constexpr uint8_t kRegCurrent = 0x0C;
static constexpr int kI2cTimeoutMs = 200;  // 含时钟拉伸
static constexpr int kProbeTimeoutMs = 100;
static constexpr uint16_t kBatteryEmptyMv = 3300;
#if !BOARD_BATTERY_LINEAR
static constexpr uint16_t kDischargeMv[] = BOARD_BATTERY_DISCHARGE_MV;
#endif

#ifdef BOARD_CX2271_SENSE_MILLIOHM
static bool Cx2271CanSample(uint8_t state) {
    // 厂家确认正常计量也可能报告 Sleep，仍须通过实际采样校验。
    return state == 0x08 || state == 0x10;
}
#endif

float BatteryGauge::VoltageToPercent(uint16_t mv, bool charging) {
    if (mv <= kBatteryEmptyMv) {
        return 0.0f;
    }
    if (charging || BOARD_BATTERY_LINEAR) {
        if (mv >= kFullConfirmMv) {
            return 100.0f;
        }
        return (mv - kBatteryEmptyMv) * 100.0f / (kFullConfirmMv - kBatteryEmptyMv);
    }
    #if !BOARD_BATTERY_LINEAR
    for (int i = 1; i < 11; ++i) {
        if (mv <= kDischargeMv[i]) {
            return (i - 1) * 10.0f + (mv - kDischargeMv[i - 1]) * 10.0f / (kDischargeMv[i] - kDischargeMv[i - 1]);
        }
    }
    #endif
    return 100.0f;
}

bool BatteryGauge::Begin(const power_i2c_t* bus) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (bus == nullptr) {
        return ReportError("bus", ESP_ERR_INVALID_ARG);
    }
    if (!bus_valid_) {
        bus_ = *bus;
        bus_valid_ = true;
    }
    return EnsureReady();
}

bool BatteryGauge::EnsureReady() {
    if (ready_) {
        #ifdef BOARD_CX2271_SENSE_MILLIOHM
        if (addr_ == 0x18) {
            uint8_t state = 0;
            if (!TransferRegister(0x09, &state, 1)) {
                return false;
            }
            if (!Cx2271CanSample(state)) {
                ready_ = false;
                retry_at_us_ = 0;
            }
        }
        #endif
        if (ready_) {
            return true;
        }
    }
    if (!bus_valid_ || esp_timer_get_time() < retry_at_us_) {
        return false;
    }
    battery_snapshot_.store(0, std::memory_order_release);
    model_name_.store(nullptr);
    sample_ = {};
    retry_at_us_ = esp_timer_get_time() + 10LL * 1000 * 1000;
    addr_ = 0x55;
    esp_err_t err = power_i2c_probe(&bus_, addr_, kProbeTimeoutMs);
    #ifdef BOARD_CX2271_SENSE_MILLIOHM
    if (err == ESP_ERR_NOT_FOUND) {
        addr_ = 0x18;
        err = power_i2c_probe(&bus_, addr_, kProbeTimeoutMs);
    }
    #endif
    if (err != ESP_OK) {
        return ReportError("probe", err);
    }
    if (addr_ == 0x55) {
        model_name_.store("BQ27220", std::memory_order_relaxed);
    }
    #ifdef BOARD_CX2271_SENSE_MILLIOHM
    if (addr_ == 0x18) {
        uint8_t value = 0;
        if (!TransferRegister(0x00, &value, 1)) {
            return false;
        }
        // 先确认 CX2271 身份，禁止仅凭地址 ACK 写唤醒命令。
        if (value != 0x01) {
            return ReportError("identity", value);
        }
        model_name_.store("CX2271", std::memory_order_relaxed);
        if (!TransferRegister(0x09, &value, 1)) {
            return false;
        }
        if (!Cx2271CanSample(value)) {
            if (value != 0x02) {
                return ReportError("state", value, 0x09);
            }
            // V0.0.11：先解锁，再按顺序退出 shutdown 并启动计量。
            uint8_t commands[][2] = {{0x90, 0x00}, {0x91, 0x55}, {0x08, 0x26}, {0x08, 0x06}};
            for (auto& command : commands) {
                if (!TransferRegister(command[0], &command[1], 1, true)) {
                    return false;
                }
            }
        }
    }
    #endif
    // 状态就绪与首次采样共用两次检查，第二次等待 500ms。
    int32_t mv = 0;
    for (int i = 0; i < 2; ++i) {
        if (i > 0) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        #ifdef BOARD_CX2271_SENSE_MILLIOHM
        if (addr_ == 0x18) {
            uint8_t state = 0;
            if (!TransferRegister(0x09, &state, 1)) {
                return false;
            }
            if (!Cx2271CanSample(state)) {
                if (i == 1) {
                    return ReportError("activate", state, 0x09);
                }
                continue;
            }
        }
        #endif
        if (ReadSample(true, mv)) {
            #if BOARD_BATTERY_USE_CHIP_SOC
            if (addr_ == 0x55) {
                sample_.chip_soc = ConfigureBq27220();
                if (!sample_.chip_soc) {
                    ESP_LOGW(TAG, "operation=soc_config result=failed fallback=voltage");
                }
            }
            #endif
            ResetDisplay();
            full_confirmed_ = false;
            ready_ = true;
            next_error_us_ = 0;
            ESP_LOGI(TAG, "online addr=0x%02x voltage=%u mV", addr_, static_cast<unsigned>(mv));
            return true;
        }
    }
    return false;
}

bool BatteryGauge::ReadSample(bool voltage, int32_t& sample) {
    uint8_t reg = voltage ? kRegVoltage : kRegCurrent;
    #ifdef BOARD_CX2271_SENSE_MILLIOHM
    if (addr_ == 0x18) {
        reg = voltage ? 0x02 : 0x0e;
    }
    #endif
    uint16_t raw = 0;
    if (!ReadU16(reg, &raw)) {
        return false;
    }
    int32_t value = voltage ? raw : static_cast<int16_t>(raw);
    #ifdef BOARD_CX2271_SENSE_MILLIOHM
    if (addr_ == 0x18) {
        if (voltage) {
            // V0.0.11：VCELL 高两位保留，低 14 位采样结果换算为 mV。
            value = ((raw & 0x3fffu) * 73242u + 50000u) / 100000u;
        } else {
            // CURRENT 的 LSB 为 3.662µV，按板级采样电阻换算为 mA。
            value = value * 3662 / (BOARD_CX2271_SENSE_MILLIOHM * 1000);
        }
    }
    #endif
    if (voltage && (value < 2500 || value > 5000)) {
        ready_ = false;
        battery_snapshot_.store(0, std::memory_order_release);
        return ReportError("voltage", value, reg);
    }
    if (!voltage && (value < INT16_MIN || value > INT16_MAX)) {
        return ReportError("current_range", value, reg);
    }
    sample = value;
    return true;
}

bool __attribute__((noinline)) BatteryGauge::ReadMeasurement(bool voltage, int32_t& sample) {
    std::lock_guard<std::mutex> lock(mutex_);
    return EnsureReady() && ReadSample(voltage, sample);
}

bool BatteryGauge::ReadVoltageMv(uint16_t& mv) {
    int32_t sample = 0;
    if (!ReadMeasurement(true, sample)) {
        return false;
    }
    mv = static_cast<uint16_t>(sample);
    return true;
}

bool BatteryGauge::ReadCurrentMa(int16_t& current_ma) {
    int32_t sample = 0;
    if (!ReadMeasurement(false, sample)) {
        return false;
    }
    current_ma = static_cast<int16_t>(sample);
    return true;
}

int BatteryGauge::ApplyMonoStep(int target_pct, bool charging) {
    target_pct = (target_pct / kSocStepPct) * kSocStepPct;

    const int64_t now = esp_timer_get_time();
    if (displayed_soc_ < 0) {
        displayed_soc_ = target_pct;
        last_soc_step_us_ = now;
        return displayed_soc_;
    }

    if (now - last_soc_step_us_ < kSocStepUs) {
        return displayed_soc_;
    }

    if (charging || BOARD_BATTERY_LINEAR) {
        if (target_pct > displayed_soc_) {
            displayed_soc_ += kSocStepPct;
            last_soc_step_us_ = now;
        }
    } else {
        if (target_pct < displayed_soc_) {
            displayed_soc_ -= kSocStepPct;
            last_soc_step_us_ = now;
        }
    }
    return displayed_soc_;
}

void BatteryGauge::PublishLevel(int level) {
    const bool charging = sample_.ma > 5 && level < 100;
    const bool discharging = sample_.ma < -5;
    battery_snapshot_.store(
        0x100u | static_cast<uint32_t>(level) | (charging ? 0x200u : 0) | (discharging ? 0x400u : 0),
        std::memory_order_release);
}

bool BatteryGauge::GetBatteryLevel(int& level, bool& charging, bool& discharging, Sample* sample) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool ready = EnsureReady();
    bool valid = false;
    if (ready) {
        #if BOARD_BATTERY_USE_CHIP_SOC
        valid = sample_.chip_soc ? SampleBq27220() : SampleVoltageLevel();
        #else
        valid = SampleVoltageLevel();
        #endif
    }
    if (!valid) {
        battery_snapshot_.store(0, std::memory_order_release);
    }
    if (sample) {
        *sample = ready && ready_ ? sample_ : Sample{};
    }
    return valid && GetCachedBatteryLevel(level, charging, discharging);
}

bool BatteryGauge::SampleVoltageLevel() {
    sample_.mv = 0;
    int32_t voltage = 0;
    int32_t current = 0;
    if (!ReadSample(true, voltage) || !ReadSample(false, current)) {
        full_above_since_us_ = 0;
        return false;
    }
    sample_.mv = static_cast<uint16_t>(voltage);
    sample_.ma = static_cast<int16_t>(current);
    const uint16_t mv = sample_.mv;
    const int64_t now = esp_timer_get_time();
    if (now < sample_ready_at_us_) {
        return false;
    }
    if (last_sample_us_ != 0 && now - last_sample_us_ > 2 * kSamplePeriodUs) {
        full_above_since_us_ = 0;
    }
    last_sample_us_ = now;
    const bool raw_charging = sample_.ma > 5;
    // 两条曲线的百分比不能混合滤波；保留显示值及正常步进限制。
    if (displayed_soc_ >= 0 && raw_charging != (last_charge_dir_ > 0)) {
        filter_primed_ = false;
    }
    float smoothed;
    if (!filter_primed_ || now - last_filter_us_ >= kSamplePeriodUs) {
        smoothed = FilterPush(VoltageToPercent(mv, raw_charging));
        last_filter_us_ = now;
    } else {
        smoothed = filter_sum_ / kFilterSize;
    }
    int target = static_cast<int>(smoothed);
    if (target < 0) {
        target = 0;
    }
    if (target > 100) {
        target = 100;
    }

    bool full_ok = false;
    if (mv >= kFullConfirmMv) {
        if (full_above_since_us_ == 0) {
            full_above_since_us_ = now;
        }
        full_ok = (now - full_above_since_us_ >= kFullHoldUs);
    } else {
        full_above_since_us_ = 0;
    }
    if (full_ok) {
        full_confirmed_ = true;
    }
    if (mv < kFullExitMv) {
        full_confirmed_ = false;
    }
    if (target >= 100 && !full_confirmed_) {
        target = 100 - kSocStepPct;
    }
    if (full_confirmed_) {
        target = 100;
    }

    const bool discharging = sample_.ma < -5;
    const int charge_dir = raw_charging ? 1 : (discharging ? -1 : 0);

    if (displayed_soc_ >= 0 && charge_dir != last_charge_dir_) {
        last_soc_step_us_ = now;
        last_charge_dir_ = charge_dir;
    } else if (displayed_soc_ < 0) {
        last_charge_dir_ = charge_dir;
    }

    // 尾充终止后电流可归零，已确认满电仍允许沿步进升至 100%。
    PublishLevel(ApplyMonoStep(target, raw_charging || full_confirmed_));
    return true;
}

bool BatteryGauge::GetCachedBatteryLevel(int& level, bool& charging, bool& discharging) const {
    const auto snapshot = battery_snapshot_.load(std::memory_order_acquire);
    if (!(snapshot & 0x100u)) {
        return false;
    }
    level = snapshot & 0xffu;
    charging = (snapshot & 0x200u) != 0;
    discharging = (snapshot & 0x400u) != 0;
    return true;
}

void BatteryGauge::ResetDisplay() {
    battery_snapshot_.store(0, std::memory_order_release);
    displayed_soc_ = -1;
    last_sample_us_ = 0;
    filter_primed_ = false;
    full_above_since_us_ = 0;
}

void BatteryGauge::ResumeFromStandby() {
    std::lock_guard<std::mutex> lock(mutex_);
    ResetDisplay();
    #if BOARD_BATTERY_USE_CHIP_SOC
    if (ready_ && sample_.chip_soc) {
        SampleBq27220();
        return;
    }
    #endif
    sample_ready_at_us_ = esp_timer_get_time() + kStartupDelayUs;
}

// 限频与日志共用一个调用点，控制双芯片适配的固件开销。
bool __attribute__((noinline)) BatteryGauge::ReportError(const char* stage, int code, uint8_t reg) {
    const int64_t now = esp_timer_get_time();
    if (now >= next_error_us_) {
        ESP_LOGW(TAG, "addr=0x%02x stage=%s reg=0x%02x code=0x%x", addr_, stage, reg, static_cast<unsigned>(code));
        next_error_us_ = now + 10LL * 1000 * 1000;
    }
    return false;
}

bool BatteryGauge::TransferRegister(uint8_t reg, uint8_t* data, size_t size, bool write) {
    const esp_err_t err = write ? power_i2c_write_reg(&bus_, addr_, reg, data, size, kI2cTimeoutMs)
                               : power_i2c_write_read(&bus_, addr_, reg, data, size, kI2cTimeoutMs);
    if (err != ESP_OK) {
        if (++consecutive_err_ >= 5) {
            ready_ = false;
            battery_snapshot_.store(0, std::memory_order_release);
        }
        return ReportError(write ? "write" : "read", err, reg);
    }
    consecutive_err_ = 0;
    return true;
}

bool BatteryGauge::ReadU16(uint8_t reg, uint16_t* out) {
    uint8_t buf[2] = {0};
    if (!TransferRegister(reg, buf, sizeof(buf))) {
        return false;
    }
    #ifdef BOARD_CX2271_SENSE_MILLIOHM
    if (addr_ == 0x18) {
        *out = (static_cast<uint16_t>(buf[0]) << 8) | buf[1];
        return true;
    }
    #endif
    *out = static_cast<uint16_t>(buf[0]) | (static_cast<uint16_t>(buf[1]) << 8);
    return true;
}

float BatteryGauge::FilterPush(float sample) {
    if (!filter_primed_) {
        for (int i = 0; i < kFilterSize; ++i) {
            filter_buf_[i] = sample;
        }
        filter_sum_ = sample * kFilterSize;
        filter_idx_ = 0;
        filter_primed_ = true;
        return sample;
    }
    filter_sum_ -= filter_buf_[filter_idx_];
    filter_buf_[filter_idx_] = sample;
    filter_sum_ += sample;
    filter_idx_ = (filter_idx_ + 1) % kFilterSize;
    return filter_sum_ / kFilterSize;
}

extern "C" signed int battery_get_bat_voltage(void) {
    uint16_t mv = 0;
    if (!BatteryGauge::GetInstance().ReadVoltageMv(mv)) {
        return 0;
    }
    return static_cast<signed int>(mv);
}

extern "C" signed int battery_get_bat_current(void) {
    int16_t ma = 0;
    if (!BatteryGauge::GetInstance().ReadCurrentMa(ma)) {
        return 0;
    }
    return static_cast<signed int>(ma) * 10000;
}
