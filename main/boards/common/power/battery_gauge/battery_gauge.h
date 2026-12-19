#ifndef BATTERY_GAUGE_H
#define BATTERY_GAUGE_H

#include <atomic>
#include <cstdint>
#include <mutex>
#include "boards/common/bus/i2c/power_i2c.h"
#include "config.h"
#if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
#include "lite_power.h"
#endif

// 共用电量计采样和电量显示，板级配置决定可识别的芯片。
class BatteryGauge {
public:
    /** @brief 获取板级电量计的常驻实例 */
    static BatteryGauge& GetInstance() {
        static BatteryGauge instance;
        return instance;
    }

    /**
     * @brief 绑定板级 I²C 总线，后台识别并初始化电量计
     * @note 探测或初始化失败时暂不显示电量，后续采样限频重试
     */
    void Begin(const power_i2c_t* bus);

    /** @brief 待机或关机期间暂停新的探测，已启动的配置继续收尾 */
    void SetInitializationPaused(bool paused) {
        initialization_paused_ = paused;
    }

    /** @brief 后台初始化尚未结束时，待机和正常关机需等待硬件收尾 */
    bool IsInitializing() const {
        return initializing_;
    }

    /** @brief 是否已探测成功 */
    bool IsReady() const {
        return ready_;
    }

    /** @brief 返回已识别的芯片型号，尚未识别时返回空指针 */
    const char* GetModelName() const {
        return model_name_.load(std::memory_order_relaxed);
    }

    /** @brief 为充电控制读取同一轮电压和电流，任一无效或初始化中返回 false */
    bool ReadVoltageAndCurrent(uint16_t& mv, int16_t& ma);

    struct Sample {
        bool chip_soc = false;
        uint16_t mv = 0;
        int16_t ma = 0;
        uint16_t percent = 0; // 芯片或 AT 应答的原始 SOC
        uint16_t design_mah = 0;
        uint16_t full_mah = 0;
        uint16_t remaining_mah = 0;
        #if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
        LiteChargeState charge = LiteChargeState::Unavailable;
        #endif
    };

    /**
     * @brief 电量与充放电状态（对齐 Board::GetBatteryLevel）
     * @param level 0..100，按实际启用的算法计算
     * @param charging 电流 > +5mA 且 level < 100；Lite 根据供电和 DONE 信号判断
     * @param discharging 电流 < -5mA；Lite 根据供电状态判断
     * @param sample 可选的同次采样，电量无效时仍可查看模式和有效电压
     * @return 采样尚未就绪或读取失败时返回 false
     */
    bool GetBatteryLevel(int& level, bool& charging, bool& discharging, Sample* sample = nullptr);

    #if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
    /** @brief 读取最近一次电池测试数据，不触发串口查询或 ADC 采样。 */
    Sample GetCachedSample();
    #endif

    /** @brief 返回后台最近一次采样结果，不等待 I²C 或采样锁；未就绪时返回 false。 */
    bool GetCachedBatteryLevel(int& level, bool& charging, bool& discharging) const;

    /** @brief 按充放电状态换算瞬时电量，未做滤波、阶梯和满电确认 */
    static float VoltageToPercent(uint16_t mv, bool charging);

    /** @brief 唤醒时同步芯片电量，软件模式等待负载稳定后重新校准 */
    void ResumeFromStandby();

private:
    BatteryGauge() = default;
    BatteryGauge(const BatteryGauge&) = delete;
    BatteryGauge& operator=(const BatteryGauge&) = delete;

    #if BOARD_BATTERY_USE_CHIP_SOC
    bool WriteWord(uint8_t reg, uint16_t value);
    bool WaitOperationStatus(uint16_t mask, uint16_t expected, uint16_t& status);
    bool UpdateDataWord(uint16_t address, uint16_t value);
    bool ConfigureBq27220();
    bool SampleBq27220();
    #endif

    void ResetDisplay();
    void PublishLevel(int level, bool charging, bool discharging);
    bool SampleLevel(int32_t initial_mv = 0);
    bool ReadU16(uint8_t reg, uint16_t* out);
    bool InitializeGauge();
    bool EnsureReady();
    bool ReadSample(bool voltage, int32_t& sample);
    bool ReadVoltageAndCurrentLocked(uint16_t& mv, int16_t& ma, int32_t voltage = 0);
    bool TransferRegister(uint8_t reg, uint8_t* data, size_t size, bool write = false);
    bool ReportError(const char* stage, int code, uint8_t reg = 0);
    float FilterPush(float sample);

    static constexpr int kFilterSize = 60;
    static constexpr int kSocStepPct = BOARD_BATTERY_STEP_PERCENT;
    static constexpr int64_t kRetryDelayUs = 10LL * 1000 * 1000;
    static constexpr int64_t kStartupDelayUs = 3LL * 1000 * 1000;
    static constexpr int64_t kSamplePeriodUs = 1000LL * 1000;
    static constexpr int64_t kSocStepUs = 30LL * 1000 * 1000;
    static constexpr int64_t kFullHoldUs = 30LL * 1000 * 1000;
    static constexpr uint16_t kBatteryEmptyMv = 3300;
    static_assert(BOARD_BATTERY_FULL_MV > kBatteryEmptyMv && BOARD_BATTERY_FULL_MV <= UINT16_MAX);
    static constexpr uint16_t kFullConfirmMv = BOARD_BATTERY_FULL_MV;
    #if !CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
    static_assert(BOARD_BATTERY_FULL_EXIT_MV > 0 && BOARD_BATTERY_FULL_EXIT_MV < BOARD_BATTERY_FULL_MV);
    static constexpr uint16_t kFullExitMv = BOARD_BATTERY_FULL_EXIT_MV;
    #endif
    #ifdef BOARD_CX2271_SENSE_MILLIOHM
    static_assert(BOARD_CX2271_SENSE_MILLIOHM > 0, "CX2271 sense resistance must be positive");
    #endif

    Sample sample_{};
    #if CONFIG_BOARD_TYPE_METALIO_E_INK4_LITE
    int64_t voltage_valid_until_us_ = 0;
    #endif
    power_i2c_t bus_{};
    #if BOARD_BATTERY_USE_CHIP_SOC
    bool deferred_config_ = false; // 欠压启动时推迟芯片配置
    #endif
    std::atomic<bool> initialization_paused_{false};
    std::atomic<bool> initializing_{false};
    uint8_t addr_ = 0x55;
    std::atomic<bool> ready_{false};
    std::atomic<const char*> model_name_{nullptr}; // 仅发布已识别型号，界面读取无需等待采样锁
    std::mutex mutex_; // 串行化初始化、采样及显示状态，锁顺序为状态锁 → I²C
    int64_t retry_at_us_ = 0;
    int64_t next_error_us_ = 0; // 连续故障按时间限频，避免多调用方重复输出

    int consecutive_err_ = 0;

    float filter_buf_[kFilterSize] = {0};
    int filter_idx_ = 0;
    float filter_sum_ = 0.0f;
    bool filter_primed_ = false;

    int displayed_soc_ = -1;
    std::atomic<uint32_t> battery_snapshot_{0};  // 有效位、电量、充放电状态的原子快照
    int64_t last_sample_us_ = 0;
    int64_t last_filter_us_ = 0;
    int64_t sample_ready_at_us_ = kStartupDelayUs;
    int64_t last_soc_step_us_ = 0;
    int64_t full_above_since_us_ = 0;
    bool full_confirmed_ = false;  // 唤醒后按电压或 Lite 的 DONE 信号校验满电状态
    int last_charge_dir_ = 0;
};

#endif  // BATTERY_GAUGE_H
