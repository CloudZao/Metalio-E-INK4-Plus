#include <algorithm>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "battery_gauge.h"
#include "boards/common/power/cx25601n/cx25601n.h"
#include "infra/storage/settings.h"
#include "infra/tasks/task_create.h"
#if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#endif

#define TAG "BatteryGauge"

static constexpr uint8_t kRegVoltage = 0x08;
static constexpr uint8_t kRegCurrent = 0x0C;
static constexpr int kI2cTimeoutMs = 200;  // 含时钟拉伸
static constexpr int kProbeTimeoutMs = 100;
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

void BatteryGauge::Begin(const power_i2c_t* bus) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!bus || !bus->device) {
        ESP_LOGE(TAG, "operation=init stage=bus result=invalid");
        return;
    }
    bus_ = *bus;
    EnsureReady();
}

bool BatteryGauge::EnsureReady() {
    #ifdef BOARD_CX2271_SENSE_MILLIOHM
    if (ready_ && addr_ == 0x18) {
        uint8_t state = 0;
        if (!TransferRegister(0x09, &state, 1)) {
            return false;
        }
        if (!Cx2271CanSample(state)) {
            ready_ = false;
        }
    }
    #endif
    if (ready_) {
        return true;
    }
    if (!bus_.device || initializing_ || esp_timer_get_time() < retry_at_us_) {
        return false;
    }
    // 先登记在途任务再检查暂停，避免待机检查与任务创建交错时漏等。
    initializing_ = true;
    if (initialization_paused_) {
        initializing_ = false;
        return false;
    }
    battery_snapshot_.store(0);
    const auto worker = [](void* arg) {
        auto& gauge = *static_cast<BatteryGauge*>(arg);
        {
            std::lock_guard<std::mutex> lock(gauge.mutex_);
            if (!gauge.InitializeGauge()) {
                gauge.retry_at_us_ = esp_timer_get_time() + kRetryDelayUs;
            }
            gauge.initializing_ = false;
        }
        vTaskDelete(nullptr);
    };
    if (FirmwareCreateTask(worker, "gauge_init", 4096, this, 2, nullptr, tskNO_AFFINITY, 0) != pdPASS) {
        retry_at_us_ = esp_timer_get_time() + kRetryDelayUs;
        initializing_ = false;
    }
    return false;
}

bool BatteryGauge::InitializeGauge() {
    model_name_.store(nullptr);
    sample_ = {};
    #ifdef BOARD_CX2271_SENSE_MILLIOHM
    Settings settings("battery", true);
    const int cached = settings.GetInt("gauge", -1);
    bool cache_model = !settings.ReadFailed();
    if (cached == -1 && cache_model) {
        // SD 卡手动请求和恢复出厂共用此路径，旧标记不能跳过配置。
        Settings bq("bq27220", true);
        cache_model = bq.EraseKey("config_ver") && bq.EraseKey("fcc_init") && bq.Commit();
        if (!cache_model) {
            ESP_LOGW(TAG, "operation=reset_config result=failed model=pending");
        }
    }
    addr_ = cached == 1 ? 0x18 : 0x55;
    #endif
    esp_err_t err = power_i2c_probe(&bus_, addr_, kProbeTimeoutMs);
    #ifdef BOARD_CX2271_SENSE_MILLIOHM
    if (err == ESP_ERR_NOT_FOUND) {
        addr_ = addr_ == 0x55 ? 0x18 : 0x55;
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
    const bool cx2271 = addr_ == 0x18;
    uint8_t state = 0;
    if (cx2271) {
        uint8_t id = 0;
        if (!TransferRegister(0x00, &id, 1)) {
            return false;
        }
        // 先确认 CX2271 身份，禁止仅凭地址 ACK 写唤醒命令。
        if (id != 0x01) {
            return ReportError("identity", id);
        }
        model_name_.store("CX2271", std::memory_order_relaxed);
        if (!TransferRegister(0x09, &state, 1)) {
            return false;
        }
        if (state == 0x02) {
            // V0.0.11：先解锁，再按顺序退出 shutdown 并启动计量。
            uint8_t commands[][2] = {{0x90, 0x00}, {0x91, 0x55}, {0x08, 0x26}, {0x08, 0x06}};
            for (auto& command : commands) {
                if (!TransferRegister(command[0], &command[1], 1, true)) {
                    return false;
                }
            }
        } else if (!Cx2271CanSample(state)) {
            return ReportError("state", state, 0x09);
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
        // 首次状态可采样时直接读取电压，唤醒后或重试时才复查状态。
        if (cx2271 && (state == 0x02 || i > 0)) {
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
            break;
        }
    }
    if (!mv) {
        return false;
    }
    #if BOARD_BATTERY_USE_CHIP_SOC
    // 欠压时让保护任务尽快读取电压和电流，充电恢复后再配置。
    deferred_config_ = addr_ == 0x55 && mv <= CX25601N_UV_SHUTDOWN_MV;
    if (addr_ == 0x55 && !deferred_config_) {
        sample_.chip_soc = ConfigureBq27220();
        if (!sample_.chip_soc) {
            // 配置耗时较长，回退到电压换算时重新采样。
            mv = 0;
            ESP_LOGW(TAG, "operation=soc_config result=failed fallback=voltage");
        }
    }
    #endif
    ResetDisplay();
    full_confirmed_ = false;
    next_error_us_ = 0;
    ready_ = true;
    SampleLevel(mv);
    if (!ready_) {
        return false;
    }
    #ifdef BOARD_CX2271_SENSE_MILLIOHM
    // 欠压暂缓或配置失败时保留重新探测请求，电压采样仍可用。
    const int model = cx2271 ? 1 : 0;
    if (cache_model && cached != model && (cx2271 || !BOARD_BATTERY_USE_CHIP_SOC || sample_.chip_soc) &&
        (!settings.SetInt("gauge", model) || !settings.Commit())) {
        ESP_LOGW(TAG, "operation=cache_model result=failed");
    }
    #endif
    ESP_LOGI(TAG, "online addr=0x%02x voltage=%u mV", addr_, static_cast<unsigned>(mv ? mv : sample_.mv));
    return true;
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

bool BatteryGauge::ReadVoltageAndCurrent(uint16_t& mv, int16_t& ma) {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    return lock && EnsureReady() && ReadVoltageAndCurrentLocked(mv, ma);
}

bool BatteryGauge::ReadVoltageAndCurrentLocked(uint16_t& mv, int16_t& ma, int32_t voltage) {
    int32_t current = 0;
    if ((!voltage && !ReadSample(true, voltage)) || !ReadSample(false, current)) {
        return false;
    }
    mv = static_cast<uint16_t>(voltage);
    ma = static_cast<int16_t>(current);
    return true;
}

void BatteryGauge::PublishLevel(int level, bool charging, bool discharging) {
    battery_snapshot_.store(
        0x100u | static_cast<uint32_t>(level) | (charging ? 0x200u : 0) | (discharging ? 0x400u : 0),
        std::memory_order_release);
}

bool BatteryGauge::GetBatteryLevel(int& level, bool& charging, bool& discharging, Sample* sample) {
    #if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
    std::lock_guard<std::mutex> lock(mutex_);
    const bool valid = SampleLevel();
    const bool have_sample = true;
    #else
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock) {
        if (sample) {
            *sample = {};
        }
        return false;
    }
    const bool valid = EnsureReady() && SampleLevel();
    const bool have_sample = ready_;
    #endif
    if (!valid) {
        battery_snapshot_.store(0, std::memory_order_release);
    }
    if (sample) {
        *sample = have_sample ? sample_ : Sample{};
    }
    return GetCachedBatteryLevel(level, charging, discharging);
}

bool BatteryGauge::SampleLevel(int32_t initial_mv) {
    #if BOARD_BATTERY_USE_CHIP_SOC
    if (sample_.chip_soc) {
        return SampleBq27220();
    }
    #endif
    #if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
    (void)initial_mv;
    voltage_valid_until_us_ = BluetoothAudio_PollBattery(sample_.percent, sample_.mv);
    sample_.charge = LiteChargeGetStatus();
    if (!sample_.mv || sample_.charge == LiteChargeState::Unavailable) {
        full_above_since_us_ = 0;
        return false;
    }
    const bool full_signal = sample_.charge == LiteChargeState::Full;
    const bool exit_full = !full_signal;
    const int charge_dir = sample_.charge == LiteChargeState::Discharging ? -1 : 1;
    const bool charging = sample_.charge == LiteChargeState::Charging;
    #else
    sample_.mv = 0;
    if (!ReadVoltageAndCurrentLocked(sample_.mv, sample_.ma, initial_mv)) {
        full_above_since_us_ = 0;
        return false;
    }
    #if BOARD_BATTERY_USE_CHIP_SOC
    if (deferred_config_ && sample_.mv > kBatteryEmptyMv) {
        ready_ = false;
        return false;
    }
    #endif
    const bool full_signal = sample_.mv >= kFullConfirmMv;
    const bool exit_full = sample_.mv < kFullExitMv;
    const bool charging = sample_.ma > 5;
    const int charge_dir = charging ? 1 : (sample_.ma < -5 ? -1 : 0);
    #endif
    const int64_t now = esp_timer_get_time();
    if (now < sample_ready_at_us_) {
        return false;
    }
    if (last_sample_us_ != 0 && now - last_sample_us_ > 2 * kSamplePeriodUs) {
        full_above_since_us_ = 0;
    }
    last_sample_us_ = now;
    // 切换充放电方向时重新计时，切换曲线时清空旧滤波值。
    if (charge_dir != last_charge_dir_) {
        if ((charge_dir > 0) != (last_charge_dir_ > 0)) {
            filter_primed_ = false;
        }
        last_charge_dir_ = charge_dir;
        last_soc_step_us_ = now;
    }
    float smoothed;
    if (!filter_primed_ || now - last_filter_us_ >= kSamplePeriodUs) {
        // Lite 无电流测量，始终按放电曲线换算。
        smoothed = FilterPush(VoltageToPercent(sample_.mv, sample_.ma > 5));
        last_filter_us_ = now;
    } else {
        smoothed = filter_sum_ / kFilterSize;
    }

    if (!full_signal) {
        full_above_since_us_ = 0;
    } else if (!full_above_since_us_) {
        full_above_since_us_ = now;
    } else if (now - full_above_since_us_ >= kFullHoldUs) {
        full_confirmed_ = true;
    }
    if (exit_full) {
        full_confirmed_ = false;
    }

    // 未确认满电时保留最后一档，尾充结束后仍允许步进到 100%。
    const int stepped = static_cast<int>(smoothed) / kSocStepPct * kSocStepPct;
    const int target = full_confirmed_ ? 100 : std::clamp(stepped, 0, 100 - kSocStepPct);
    if (displayed_soc_ < 0) {
        displayed_soc_ = target;
        last_soc_step_us_ = now;
    } else if (now - last_soc_step_us_ >= kSocStepUs) {
        const bool increasing = charge_dir > 0 || full_confirmed_;
        if (increasing ? target > displayed_soc_ : target < displayed_soc_) {
            displayed_soc_ += increasing ? kSocStepPct : -kSocStepPct;
            last_soc_step_us_ = now;
        }
    }
    PublishLevel(displayed_soc_, charging && displayed_soc_ < 100, charge_dir < 0);
    return true;
}

#if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
BatteryGauge::Sample BatteryGauge::GetCachedSample() {
    std::lock_guard<std::mutex> lock(mutex_);
    // 串口应答过期不影响独立采集的供电状态。
    return esp_timer_get_time() <= voltage_valid_until_us_ ? sample_ : Sample{.charge = sample_.charge};
}
#endif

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
    // 取消待机时，后台配置可能尚未完成，由初始化任务发布首次采样。
    if (initializing_) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ResetDisplay();
    #if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
    sample_ = {};
    #endif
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
        next_error_us_ = now + kRetryDelayUs;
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
