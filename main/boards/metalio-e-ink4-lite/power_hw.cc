#include <stdio.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <driver/gpio.h>
#include <driver/uart.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_check.h>
#include <esp_lcd_touch_cst816s.h>
#include <esp_log.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <iot_button.h>
#include <hal/gpio_ll.h>
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/audio/bluetooth/simple_uart.hpp"
#include "boards/common/bluetooth/ble_page_turner.h"
#include "boards/common/bus/i2c/peripheral_i2c_bus.h"
#include "boards/common/input/input.h"
#include "boards/common/input/touch/cst816s/touch_input.h"
#include "boards/common/io/IOExpander.hpp"
#include "boards/common/io/uart_gpio/uart_gpio.h"
#include "boards/common/power/power_hw.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "boards/common/storage/sd_access.h"
#include "config.h"
#include "infra/storage/key_bindings.h"
#include "lite_power.h"

static const char* TAG = "PowerHw";

enum class PeripheralSupply { On, Off, Unknown };

static std::mutex s_peripheral_mutex;
static esp_lcd_panel_handle_t s_panel = nullptr;
static PeripheralSupply s_supply = PeripheralSupply::On;
static void (*s_after_touch_wake)() = nullptr;
static bool s_panel_needs_init = false;
static bool s_touch_held = false;
static bool s_sd_parked = false;
static bool s_sd_restore_needed = false;
static bool s_standby_rails_prepared = false;
static std::atomic<uint32_t> s_key_wake_latch{0};

static std::atomic<bool> s_mode4_ack{false};
static std::atomic<bool> s_bt_chip_sleeping{false};
static bool s_wake_sent = false;
static bool s_wake_retried = false;
static std::atomic<int> s_pa_level{-1}; // 模式切换后原电平失效

static adc_oneshot_unit_handle_t s_charge_adc = nullptr;
static adc_channel_t s_charge_channel;

static bool VolumeWakeEnabled() {
    return KeyBindingsNeedsWake(BindingKey::VolumeUp) || KeyBindingsNeedsWake(BindingKey::VolumeDown);
}

void LiteChargeInit() {
    adc_unit_t unit;
    ESP_RETURN_VOID_ON_ERROR(adc_oneshot_io_to_channel(BOARD_CHARGE_STAT_GPIO, &unit, &s_charge_channel), TAG,
                             "charge ADC GPIO mapping");
    gpio_config_t done = {
        .pin_bit_mask = 1ULL << BOARD_CHARGE_DONE_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, // DONE 开漏，低电平表示充满
    };
    ESP_RETURN_VOID_ON_ERROR(gpio_config(&done), TAG, "charge DONE gpio");

    adc_oneshot_unit_init_cfg_t init = {.unit_id = unit, .clk_src = ADC_RTC_CLK_SRC_DEFAULT};
    adc_oneshot_unit_handle_t adc = nullptr;
    ESP_RETURN_VOID_ON_ERROR(adc_oneshot_new_unit(&init, &adc), TAG, "charge ADC unit");
    adc_oneshot_chan_cfg_t channel = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    const esp_err_t err = adc_oneshot_config_channel(adc, s_charge_channel, &channel);
    if (err != ESP_OK) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(adc_oneshot_del_unit(adc));
        ESP_LOGE(TAG, "operation=charge_status stage=adc_config code=0x%x", static_cast<unsigned>(err));
        return;
    }
    s_charge_adc = adc;
}

LiteChargeState LiteChargeGetStatus() {
    if (!s_charge_adc) {
        return LiteChargeState::Unavailable;
    }
    if (gpio_get_level(BOARD_CHARGE_DONE_GPIO) == 0) {
        return LiteChargeState::Full;
    }
    int raw = 0;
    static bool read_failed = false;
    const esp_err_t err = adc_oneshot_read(s_charge_adc, s_charge_channel, &raw);
    if (err != ESP_OK && !read_failed) {
        ESP_LOGW(TAG, "operation=charge_status stage=adc_read code=0x%x", static_cast<unsigned>(err));
    }
    read_failed = err != ESP_OK;
    if (read_failed) {
        return LiteChargeState::Unavailable;
    }
    // 按 12 位 ADC 和 3.3 V 满量程估算电阻网络电压。
    const int mv = raw * 3300 / 4095;
    return mv > BOARD_CHARGE_USB_ABSENT_MAX_MV ? LiteChargeState::Charging : LiteChargeState::Discharging;
}

void LitePowerOnUartData(const std::vector<uint8_t>& data) {
    // 串口接收任务可能分包交付同一行。
    static constexpr char ack[] = "SET MODE 4";
    static size_t matched = 0;
    for (uint8_t ch : data) {
        matched = ch == ack[matched] ? matched + 1 : size_t(ch == ack[0]);
        if (matched == sizeof(ack) - 1) {
            s_mode4_ack.store(true);
            matched = 0;
        }
    }
}

struct LitePeripheralPin {
    gpio_num_t pin;
    gpio_io_config_t saved;
};

static LitePeripheralPin s_comm_pins[] = {
    {BT_AUDIO_TX_PIN, {}}, {BT_AUDIO_RX_PIN, {}}, {AUDIO_I2S_SPK_GPIO_DOUT, {}},
    {AUDIO_I2S_MIC_GPIO_WS, {}}, {AUDIO_I2S_MIC_GPIO_DIN, {}}, {BT_CHIP_WAKE_GPIO, {}},
};

static LitePeripheralPin s_panel_pins[] = {
    {EPD_PIN_CS, {}}, {EPD_PIN_DC, {}}, {EPD_PIN_MOSI, {}}, {EPD_PIN_SCLK, {}},
};
static bool s_panel_pins_parked = false;

template<size_t N>
static esp_err_t SetPeripheralPinsParked(bool park, LitePeripheralPin (&pins)[N]) {
    for (auto& [pin, saved] : pins) {
        if (park) {
            ESP_RETURN_ON_ERROR(gpio_output_disable(pin), TAG, "park peripheral IO");
            ESP_RETURN_ON_ERROR(gpio_set_pull_mode(pin, GPIO_FLOATING), TAG, "float peripheral IO");
        } else {
            // 仅恢复输出使能，保留 UART 和 I2S 的 GPIO 矩阵路由。
            if (saved.oe) {
                gpio_ll_output_enable(&GPIO, pin);
            }
            gpio_ll_set_output_enable_ctrl(&GPIO, pin, saved.oe_ctrl_by_periph, saved.oe_inv);
            const auto pull = saved.pu ? (saved.pd ? GPIO_PULLUP_PULLDOWN : GPIO_PULLUP_ONLY)
                                       : (saved.pd ? GPIO_PULLDOWN_ONLY : GPIO_FLOATING);
            ESP_RETURN_ON_ERROR(gpio_set_pull_mode(pin, pull), TAG, "restore peripheral IO");
        }
    }
    return ESP_OK;
}

static esp_err_t SleepBtChipLocked() {
    if (VolumeWakeEnabled()) {
        ESP_LOGI(TAG, "Bluetooth chip stays active for volume keys");
        return ESP_OK;
    }
    auto& uart = SimpleUart::getInstance();
    std::unique_lock<std::recursive_timed_mutex> transaction(uart.commandMutex(), std::defer_lock);
    if (!transaction.try_lock_for(std::chrono::milliseconds(100))) {
        ESP_LOGW(TAG, "Bluetooth chip sleep skipped: UART busy");
        return ESP_OK;
    }
    for (auto& [pin, saved] : s_comm_pins) {
        ESP_RETURN_ON_ERROR(gpio_get_io_config(pin, &saved), TAG, "save peripheral IO");
    }
    s_mode4_ack.store(false);
    if (!uart.sendString("AT+MODE=4\r")) {
        ESP_LOGW(TAG, "Bluetooth chip sleep command failed");
        return ESP_OK;
    }
    for (int i = 0; i < 50 && !s_mode4_ack.load(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!s_mode4_ack.load()) {
        // 兼容未实现模式 4 的固件，仍能响应时不得驱动正在输出时钟的 BCLK。
        if (IOExpander::getInstance().setLevel(IOExpander::Pin::SCREEN_SOCKET_PWR, false) == ESP_OK) {
            ESP_LOGW(TAG, "Bluetooth chip mode 4 unconfirmed, UART active");
            return ESP_OK;
        }
        ESP_LOGW(TAG, "Bluetooth chip mode 4 reply lost, UART offline");
    }
    UartGpioPause();
    BluetoothAudio_OnPowerOff();
    s_bt_chip_sleeping.store(true);
    ESP_RETURN_ON_ERROR(SetPeripheralPinsParked(true, s_comm_pins), TAG, "park Bluetooth chip");
    ESP_LOGI(TAG, "Bluetooth chip parked mode4_ack=%d", int(s_mode4_ack.load()));
    return ESP_OK;
}

esp_err_t LitePulseBtChipWake() {
    // BCLK 在蓝牙芯片运行时是时钟输出，检测到活动时不能拉低。
    ESP_RETURN_ON_ERROR(gpio_set_direction(BT_CHIP_WAKE_GPIO, GPIO_MODE_INPUT), TAG, "sample BCLK");
    const int initial = gpio_get_level(BT_CHIP_WAKE_GPIO);
    for (int i = 0; i < 512; ++i) {
        if (gpio_get_level(BT_CHIP_WAKE_GPIO) != initial) {
            ESP_LOGI(TAG, "Bluetooth BCLK active, skipping wake pulse");
            return ESP_OK;
        }
    }
    ESP_RETURN_ON_ERROR(gpio_set_level(BT_CHIP_WAKE_GPIO, 0), TAG, "preset Bluetooth chip wake");
    ESP_RETURN_ON_ERROR(gpio_od_enable(BT_CHIP_WAKE_GPIO), TAG, "Bluetooth chip open drain");
    ESP_RETURN_ON_ERROR(gpio_output_enable(BT_CHIP_WAKE_GPIO), TAG, "assert Bluetooth chip wake");
    vTaskDelay(pdMS_TO_TICKS(700) + 1);
    const int asserted = gpio_get_level(BT_CHIP_WAKE_GPIO);
    ESP_RETURN_ON_ERROR(gpio_output_disable(BT_CHIP_WAKE_GPIO), TAG, "release Bluetooth chip wake");
    ESP_RETURN_ON_ERROR(gpio_od_disable(BT_CHIP_WAKE_GPIO), TAG, "restore BCLK input");
    ESP_LOGI(TAG, "Bluetooth wake BCLK before=%d low=%d released=%d", initial, asserted,
             gpio_get_level(BT_CHIP_WAKE_GPIO));
    return ESP_OK;
}

static esp_err_t WakeBtChip(std::unique_lock<std::mutex>& lock) {
    if (!s_bt_chip_sleeping.load()) {
        return ESP_OK;
    }
    if (!s_wake_sent) {
        ESP_RETURN_ON_ERROR(LitePulseBtChipWake(), TAG, "wake Bluetooth chip");
        ESP_RETURN_ON_ERROR(SetPeripheralPinsParked(false, s_comm_pins), TAG, "restore Bluetooth chip");
        ESP_RETURN_ON_ERROR(uart_set_pin(BT_AUDIO_UART_PORT, BT_AUDIO_TX_PIN, BT_AUDIO_RX_PIN,
                                         UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE), TAG, "restore Bluetooth UART");
        BluetoothAudio_OnPowerRestored();
        s_wake_sent = true;
    }
    // 模式切换会重配扩展引脚。等待期间保持 GPIO 协议暂停，避免与电源策略互相等待。
    lock.unlock();
    const bool ready = BluetoothAudio_WaitModeReady(7000);
    lock.lock();
    if (!s_bt_chip_sleeping.load()) {
        return ESP_OK;
    }
    if (!ready) {
        if (BluetoothAudio_GetState() == BluetoothAudioState::Initializing) {
            ESP_LOGW(TAG, "Bluetooth mode still pending, deferring GPIO restore");
            return ESP_ERR_TIMEOUT;
        }
    }
    const esp_err_t protocol = UartGpioResume();
    if (protocol != ESP_OK) {
        // 音频与 GPIO 均无应答时只补一次完整唤醒，避免反复切换模式。
        if (!ready && protocol == ESP_ERR_TIMEOUT && !s_wake_retried) {
            s_wake_retried = true;
            ESP_LOGW(TAG, "Bluetooth wake timeout, retrying once RX=%d", gpio_get_level(BT_AUDIO_RX_PIN));
            ESP_RETURN_ON_ERROR(SetPeripheralPinsParked(true, s_comm_pins), TAG, "park Bluetooth chip for retry");
            BluetoothAudio_OnPowerOff();
            s_wake_sent = false;
        }
        return protocol;
    }
    s_pa_level.store(-1);
    ESP_RETURN_ON_ERROR(power_hw_pa_set(false), TAG, "restore PA off");
    ESP_RETURN_ON_ERROR(IOExpander::getInstance().setLevel(IOExpander::Pin::CELL_RESET, false), TAG, "restore cellular reset");
    s_bt_chip_sleeping.store(false);
    s_wake_sent = false;
    s_wake_retried = false;
    ESP_LOGI(TAG, "Bluetooth chip awake, GPIO restored audio=%d", int(ready));
    return ESP_OK;
}

static esp_err_t RestoreSupplyLocked() {
    if (s_bt_chip_sleeping.load()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_supply == PeripheralSupply::On) {
        return ESP_OK;
    }
    // 蓝牙芯片退出模式 4 后引脚状态可能丢失，先保持触摸复位再接通共享供电。
    ESP_RETURN_ON_ERROR(LiteSetTouchReset(0), TAG, "hold touch before P10");
    // P10 恢复期间固定 CLK，待 SDMMC 接管后再输出时钟。
    ESP_RETURN_ON_ERROR(gpio_set_level(SDMMC_CLK_PIN, 0), TAG, "preset SD CLK");
    gpio_config_t clock{};
    clock.pin_bit_mask = BIT64(SDMMC_CLK_PIN);
    clock.mode = GPIO_MODE_OUTPUT;
    ESP_RETURN_ON_ERROR(gpio_config(&clock), TAG, "hold SD CLK");
    ESP_RETURN_ON_ERROR(IOExpander::getInstance().setLevel(IOExpander::Pin::SCREEN_SOCKET_PWR, true), TAG, "restore P10");
    // 卡上电后再使能上拉，避免信号线反向供电。DAT3 必须在首个命令前为高。
    gpio_config_t lines{};
    lines.pin_bit_mask = BIT64(SDMMC_CMD_PIN) | BIT64(SDMMC_D0_PIN) | BIT64(SDMMC_DAT3_PIN);
    lines.mode = GPIO_MODE_INPUT;
    lines.pull_up_en = GPIO_PULLUP_ENABLE;
    ESP_RETURN_ON_ERROR(gpio_config(&lines), TAG, "restore SD pull-ups");
    vTaskDelay(pdMS_TO_TICKS(20));
    if (s_panel_pins_parked) {
        ESP_RETURN_ON_ERROR(SetPeripheralPinsParked(false, s_panel_pins), TAG, "restore panel IO");
        s_panel_pins_parked = false;
    }
    s_supply = PeripheralSupply::On;
    ESP_LOGI(TAG, "P10 on");
    return ESP_OK;
}

static esp_err_t RecoverTouchBus() {
    // RTC、加速度计与触摸共用总线。复位主机时保留已注册的设备句柄。
    if (!PeripheralI2cBus_Lock(200)) {
        return ESP_ERR_TIMEOUT;
    }
    i2c_master_bus_handle_t bus = nullptr;
    esp_err_t err = i2c_master_get_bus_handle(PeripheralI2cBus_PowerBus()->port, &bus);
    if (err == ESP_OK) {
        err = i2c_master_bus_reset(bus);
    }
    if (err == ESP_OK) {
        err = i2c_master_probe(bus, ESP_LCD_TOUCH_IO_I2C_CST816S_ADDRESS, 100);
    }
    PeripheralI2cBus_Unlock();
    if (err != ESP_OK) {
        return err;
    }
    // 与冷启动一致，验证寄存器读事务。部分屏幕返回 ID 0，不按数值筛选。
    constexpr uint8_t kChipIdReg = 0xA7;
    uint8_t id = 0;
    err = power_i2c_write_read(PeripheralI2cBus_PowerBus(), ESP_LCD_TOUCH_IO_I2C_CST816S_ADDRESS,
                               kChipIdReg, &id, sizeof(id), 100);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "CST816S wake OK id=%u", unsigned(id));
    }
    return err;
}

static esp_err_t RestoreTouchLocked() {
    if (s_touch_held) {
        ESP_RETURN_ON_ERROR(touch_input_hw_reset_power_on(LiteSetTouchReset), TAG, "restore touch");
        s_touch_held = false;
    } else {
        ESP_RETURN_ON_ERROR(touch_input_hw_reset_pulse(LiteSetTouchReset), TAG, "wake touch");
    }
    esp_err_t err = RecoverTouchBus();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "touch wake probe code=%d SDA=%d SCL=%d, retry reset", int(err),
                 gpio_get_level(I2C_SDA_PIN), gpio_get_level(I2C_SCL_PIN));
        ESP_RETURN_ON_ERROR(touch_input_hw_reset_pulse(LiteSetTouchReset), TAG, "retry touch reset");
        err = RecoverTouchBus();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "touch wake failed code=%d SDA=%d SCL=%d", int(err),
                 gpio_get_level(I2C_SDA_PIN), gpio_get_level(I2C_SCL_PIN));
        return err;
    }
    return ESP_OK;
}

static esp_err_t RestorePanelLocked() {
    ESP_RETURN_ON_ERROR(RestoreSupplyLocked(), TAG, "panel supply");
    if (!s_panel_needs_init) {
        return ESP_OK;
    }
    // SPI 总线和 IO 句柄仍有效，控制器寄存器及波形表已随 P10 掉电。
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "reset SSD1677");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "init SSD1677");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, true), TAG, "restore SSD1677 polarity");
    vTaskDelay(pdMS_TO_TICKS(100));
    s_panel_needs_init = false;
    ESP_LOGI(TAG, "SSD1677 restored");
    return ESP_OK;
}

void LitePowerBindPanel(esp_lcd_panel_handle_t panel, void (*after_touch_wake)()) {
    s_panel = panel;
    s_after_touch_wake = after_touch_wake;
}

esp_err_t LiteSetTouchReset(int level) {
    return IOExpander::getInstance().setLevel(IOExpander::Pin::TOUCH_RST, level != 0);
}

esp_err_t LiteWakeTouch() {
    // 提前到达的按键事件不能在模式切换期间接通 P10，待机任务会继续恢复触摸。
    std::lock_guard<std::mutex> lock(s_peripheral_mutex);
    const esp_err_t err = RestoreSupplyLocked();
    if (err != ESP_OK) {
        return err;
    }
    return RestoreTouchLocked();
}

esp_err_t power_hw_pa_set(bool on) {
    if (s_pa_level.load() == int(on)) {
        return ESP_OK;
    }

    const esp_err_t err = IOExpander::getInstance().setLevel(IOExpander::Pin::PA, on);
    if (err == ESP_OK) {
        s_pa_level.store(int(on));
        ESP_LOGI(TAG, "PA %s", on ? "on" : "off");
    }
    return err;
}

// 主电源由开关机芯片保持，蓝牙芯片单独进入低功耗模式。
bool power_hw_main_rail_is_on(void) {
    return true;
}

bool power_hw_main_rail_is_known(void) {
    return true;
}

esp_err_t power_hw_main_rail_set(bool on) {
    return on ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
}

esp_err_t power_hw_prepare_power_off() {
    std::unique_lock<std::mutex> lock(s_peripheral_mutex);
    ESP_RETURN_ON_ERROR(WakeBtChip(lock), TAG, "power off GPIO");
    ESP_RETURN_ON_ERROR(power_hw_pa_set(false), TAG, "power off PA");
    return RestorePanelLocked();
}

esp_err_t power_hw_power_off_pulse() {
    const esp_err_t high = gpio_set_level(BOARD_POWER_OFF_GPIO, 1);
    if (high != ESP_OK) {
        ESP_LOGE(TAG, "operation=power_off stage=pulse_high code=%d", int(high));
        return high;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    const esp_err_t low = gpio_set_level(BOARD_POWER_OFF_GPIO, 0);
    if (low != ESP_OK) {
        ESP_LOGE(TAG, "operation=power_off stage=pulse_low code=%d", int(low));
    }
    return low;
}

esp_err_t power_hw_light_sleep_once(uint64_t max_sleep_us) {
    if (power_hw_sleep_cancelled() || !SdAccessIsQuiescing() || !SdAccessIsIdle()) {
        return ESP_ERR_INVALID_STATE;
    }
    #if CONFIG_PM_ENABLE
    const esp_err_t buttons = iot_button_stop();
    if (buttons != ESP_OK) {
        ESP_LOGW(TAG, "sleep button pause failed: code=%d", int(buttons));
        return buttons;
    }

    struct ButtonResume {
        ~ButtonResume() {
            const auto result = iot_button_resume();
            if (result != ESP_OK) {
                ESP_LOGE(TAG, "sleep button resume failed: code=%d", int(result));
            }
        }
    } button_resume;

    if (InputHasStandbyKey()) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_RETURN_ON_ERROR(esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL), TAG, "reset wake sources");
    gpio_wakeup_disable(BOOT_BUTTON_GPIO);
    gpio_wakeup_disable(POWER_BUTTON_GPIO);
    if (KeyBindingsNeedsWake(BindingKey::Boot)) {
        ESP_RETURN_ON_ERROR(gpio_wakeup_enable(BOOT_BUTTON_GPIO, GPIO_INTR_LOW_LEVEL), TAG, "arm boot key");
    }
    if (KeyBindingsNeedsWake(BindingKey::Power)) {
        ESP_RETURN_ON_ERROR(gpio_wakeup_enable(POWER_BUTTON_GPIO, GPIO_INTR_LOW_LEVEL), TAG, "arm power key");
    }
    ESP_RETURN_ON_ERROR(esp_sleep_enable_gpio_wakeup(), TAG, "enable GPIO wake");
    if (VolumeWakeEnabled()) {
        // 无独立中断线：按原按键采样量级定时唤醒，读取电平后由策略决定继续睡眠。
        if (max_sleep_us == 0 || max_sleep_us > BOARD_STANDBY_KEY_POLL_US) {
            max_sleep_us = BOARD_STANDBY_KEY_POLL_US;
        }
    }
    if (max_sleep_us > 0) {
        ESP_RETURN_ON_ERROR(esp_sleep_enable_timer_wakeup(max_sleep_us), TAG, "arm standby timer");
    }

    fflush(stdout);
    #if defined(CONFIG_ESP_CONSOLE_UART_NUM) && (CONFIG_ESP_CONSOLE_UART_NUM >= 0)
    uart_wait_tx_idle_polling(static_cast<uart_port_t>(CONFIG_ESP_CONSOLE_UART_NUM));
    #endif
    if (!BlePageTurnerPrepareSleep()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err;
    {
        auto& uart = SimpleUart::getInstance();
        std::unique_lock<std::recursive_timed_mutex> transaction(uart.commandMutex(), std::defer_lock);
        if (!transaction.try_lock_for(std::chrono::milliseconds(100))) {
            return ESP_ERR_TIMEOUT;
        }
        err = esp_light_sleep_start();
    }

    const bool boot_low = gpio_get_level(BOOT_BUTTON_GPIO) == 0;
    const bool power_low = gpio_get_level(POWER_BUTTON_GPIO) == 0;
    uint32_t latch = (boot_low ? 1u : 0u) | (power_low ? 2u : 0u);
    if (!s_bt_chip_sleeping.load()) {
        UartGpioRefreshInputs();
        auto& io = IOExpander::getInstance();
        uint8_t level = 1;
        if (io.getLevel(IOExpander::Pin::VOLUME_UP, &level) == ESP_OK && level == 0) {
            latch |= 1u << 2;
        }
        if (io.getLevel(IOExpander::Pin::VOLUME_DOWN, &level) == ESP_OK && level == 0) {
            latch |= 1u << 3;
        }
    }
    s_key_wake_latch.store(latch);
    gpio_wakeup_disable(BOOT_BUTTON_GPIO);
    gpio_wakeup_disable(POWER_BUTTON_GPIO);
    return err;
    #else
    (void)max_sleep_us;
    ESP_LOGW(TAG, "light sleep skipped (CONFIG_PM_ENABLE off)");
    return ESP_ERR_NOT_SUPPORTED;
    #endif
}

esp_err_t power_hw_cellular_voice_route_set(bool cellular) {
    return cellular ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
}

esp_err_t power_hw_sleep_init(void) {
    return ESP_OK;
}

void power_hw_report_sleep_reset(void) {
    static bool reported = false;
    if (reported) {
        return;
    }
    reported = true;
    ESP_LOGI(TAG, "reset reason=%d", int(esp_reset_reason()));
}

esp_err_t power_hw_sd_park(void) {
    std::lock_guard<std::mutex> lock(s_peripheral_mutex);
    auto& sd = SdCardManager::GetInstance();
    if (s_sd_parked && !sd.HasCard()) {
        return ESP_OK;
    }
    if (!SdAccessIsQuiescing() || !SdAccessIsIdle()) {
        return ESP_ERR_INVALID_STATE;
    }
    s_sd_restore_needed = sd.IsMounted();
    if (s_sd_restore_needed && !sd.Unmount()) {
        ESP_LOGE(TAG, "standby SD unmount failed");
        return ESP_FAIL;
    }
    s_sd_parked = true;
    return ESP_OK;
}

esp_err_t power_hw_sd_restore(void) {
    std::lock_guard<std::mutex> lock(s_peripheral_mutex);
    if (!s_sd_parked) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(RestoreSupplyLocked(), TAG, "SD supply");
    auto& sd = SdCardManager::GetInstance();
    if (s_sd_restore_needed && !sd.IsMounted()) {
        const int cmd = gpio_get_level(SDMMC_CMD_PIN);
        const int d0 = gpio_get_level(SDMMC_D0_PIN);
        const int dat3 = gpio_get_level(SDMMC_DAT3_PIN);
        if (!sd.Mount()) {
            ESP_LOGE(TAG, "standby SD remount failed, pre-mount CMD=%d D0=%d DAT3=%d", cmd, d0, dat3);
            return ESP_FAIL;
        }
    }
    s_sd_parked = false;
    return ESP_OK;
}

esp_err_t power_hw_standby_rails_park(void) {
    const esp_err_t err = power_hw_pa_set(false);
    if (err != ESP_OK) {
        return err;
    }
    if (!s_standby_rails_prepared) {
        power_hw_network_prepare_off();
        s_standby_rails_prepared = true;
    }
    if (power_hw_sleep_cancelled()) {
        return ESP_ERR_INVALID_STATE;
    }
    std::lock_guard<std::mutex> lock(s_peripheral_mutex);
    if (s_supply == PeripheralSupply::Off) {
        return ESP_OK;
    }
    if (!s_panel || !s_sd_parked || !SdAccessIsQuiescing() || !SdAccessIsIdle() ||
        SdCardManager::GetInstance().HasCard()) {
        return ESP_ERR_INVALID_STATE;
    }
    // 屏幕已完成待机全刷，SD 已卸载。复位线保持低电平，避免掉电后反向供电。
    s_touch_held = true;
    ESP_RETURN_ON_ERROR(LiteSetTouchReset(0), TAG, "hold touch reset");
    s_panel_needs_init = true;
    ESP_RETURN_ON_ERROR(gpio_set_level(EPD_PIN_RST, 0), TAG, "hold SSD1677 reset");
    gpio_config_t sd_pins{};
    sd_pins.pin_bit_mask = BIT64(SDMMC_CLK_PIN) | BIT64(SDMMC_CMD_PIN) |
                           BIT64(SDMMC_D0_PIN) | BIT64(SDMMC_DAT3_PIN);
    sd_pins.mode = GPIO_MODE_INPUT;
    // 关电前撤销上拉并弱下拉，避免待机期间总线浮空。
    sd_pins.pull_down_en = GPIO_PULLDOWN_ENABLE;
    s_supply = PeripheralSupply::Unknown;
    ESP_RETURN_ON_ERROR(gpio_config(&sd_pins), TAG, "park SD pins");
    // 屏幕与 SD 卡共用 P10，断电前隔离 SPI 输出，避免信号线反向供电。
    for (auto& [pin, saved] : s_panel_pins) {
        ESP_RETURN_ON_ERROR(gpio_get_io_config(pin, &saved), TAG, "save panel IO");
    }
    s_panel_pins_parked = true;
    ESP_RETURN_ON_ERROR(SetPeripheralPinsParked(true, s_panel_pins), TAG, "park panel IO");
    ESP_RETURN_ON_ERROR(IOExpander::getInstance().setLevel(IOExpander::Pin::SCREEN_SOCKET_PWR, false), TAG, "cut P10");
    s_supply = PeripheralSupply::Off;
    ESP_LOGI(TAG, "P10 off");
    return SleepBtChipLocked();
}

esp_err_t power_hw_standby_rails_restore(void) {
    {
        std::unique_lock<std::mutex> lock(s_peripheral_mutex);
        const esp_err_t wake = WakeBtChip(lock);
        if (wake != ESP_OK) {
            return wake;
        }
        ESP_RETURN_ON_ERROR(RestorePanelLocked(), TAG, "standby display");
        if (s_touch_held) {
            // 触摸故障不阻塞屏幕、SD 和实体键恢复，错误由触摸恢复流程记录。
            if (RestoreTouchLocked() == ESP_OK && s_after_touch_wake) {
                s_after_touch_wake();
            }
        }
    }
    if (!s_standby_rails_prepared) {
        return ESP_OK;
    }
    s_standby_rails_prepared = false;
    power_hw_network_restored(true);
    return ESP_OK;
}

void power_hw_boot_prepare(void) {
    power_hw_report_sleep_reset();
    gpio_config_t config{};
    config.pin_bit_mask = 1ULL << BOARD_POWER_OFF_GPIO;
    config.mode = GPIO_MODE_OUTPUT;
    // 先预置空闲高电平，再启用输出，避免启动时产生关机低脉冲。
    esp_err_t result = gpio_set_level(BOARD_POWER_OFF_GPIO, 1);
    if (result == ESP_OK) {
        result = gpio_config(&config);
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "operation=boot stage=power_pulse_gpio code=%d", int(result));
    }
}

esp_err_t power_hw_bt_power_reset(void) {
    // 397没有独立蓝牙复位脚，共享电源轨不可用于单独复位。
    ESP_LOGW(TAG, "BT hardware reset unsupported on this board");
    return ESP_ERR_NOT_SUPPORTED;
}

uint32_t power_hw_take_key_wake_latch(void) {
    return s_key_wake_latch.exchange(0);
}
