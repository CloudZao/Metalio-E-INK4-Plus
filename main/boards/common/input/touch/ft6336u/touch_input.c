/**
 * @file touch_input.c
 * @brief FT6336U：GPIO INT 下降沿唤醒 feed；按下期间 10ms 续采
 */

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include "infra/tasks/task_create.h"
#include "boards/common/input/input.h"
#include "boards/common/display/epdiy/epdiy.h"
#include "touch_input.h"
#include "config.h"
#include "boards/common/display/epdiy/panel/epd_board_adapter.h"
#include "boards/common/bus/i2c/shared_i2c_bus.h"

#define TAG "touch_input"

#define FT_REG_TD_STATUS 0x02
#define FT_REG_CHIP_ID 0xA3
#define FT_REG_FW_VER 0xA6
#define FT_REG_INT_MODE 0xA4
#define FT_CHIP_ID_6336 0x64

#define FT_EVENT_DOWN 0
#define FT_EVENT_UP 1
#define FT_EVENT_CONTACT 2

#define EPDIY_I2C_PORT I2C_NUM_1
#define I2C1_LOCK_MS 50
#define TOUCH_FEED_MS 10
#define TOUCH_FEED_PRIO 5
#define TOUCH_FEED_STACK 4096

#define TOUCH_EVENT_CAPACITY 32 // 最多保存 16 组无移动点击，不动态分配

typedef struct {
    touch_input_point_t point; // 该事件坐标、起点和早震状态
    bool pressed; // 按下或移动为 true，抬起为 false
    bool initial; // 按下边沿不得与移动合并
} touch_input_event_t;

static bool s_ok = false;
static SemaphoreHandle_t s_irq_sem = NULL;
static TaskHandle_t s_feed_task = NULL;
static touch_input_sample_cb_t s_sample_cb = NULL;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static touch_input_point_t s_ui_pt = {};
static bool s_ui_pressed = false;      // 芯片侧：屏内仍按着
static touch_input_event_t s_events[TOUCH_EVENT_CAPACITY];
static unsigned s_event_head, s_event_count;
static touch_input_point_t s_read_point;
static bool s_read_pressed, s_drop_until_release;
static uint32_t s_event_overflows;
static int64_t s_overflow_log_us;
static bool s_ui_suppress = false;
static volatile int s_feed_pause_depth = 0; // 待机及刷屏嵌套暂停
static bool s_finger_down = false;
static uint32_t s_samples, s_read_errors, s_irq_count;
static int s_last_read_error;
static int s_last_raw_x, s_last_raw_y;
static int64_t s_error_log_us; // 读失败日志限频

static esp_err_t ft_read(uint8_t reg, uint8_t* buf, size_t n) {
    if (n == 0) {
        return ESP_OK;
    }
    if (!shared_i2c_bus_lock(I2C1_LOCK_MS)) {
        return ESP_ERR_TIMEOUT;
    }
    // A pause may start while the feed task is waiting for the shared bus.
    // Recheck under the bus lock so it cannot start a read after OTA drains it.
    if (s_feed_pause_depth > 0 || InputSamplingPaused()) {
        shared_i2c_bus_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = shared_i2c_bus_transmit_receive_locked(EPDIY_I2C_PORT, TOUCH_I2C_ADDR, &reg, 1, buf, n, 50);
    shared_i2c_bus_unlock();
    return ret;
}

static esp_err_t ft_write(uint8_t reg, uint8_t val) {
    if (!shared_i2c_bus_lock(I2C1_LOCK_MS)) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t ret = shared_i2c_bus_write_reg_locked(EPDIY_I2C_PORT, TOUCH_I2C_ADDR, reg, &val, 1, 50);
    shared_i2c_bus_unlock();
    return ret;
}

static void map_to_logical(int raw_x, int raw_y, int* lx, int* ly) {
    int x = raw_x;
    int y = raw_y;
    if (raw_y >= DISPLAY_WIDTH && raw_x < DISPLAY_WIDTH) {
        x = raw_x;
        y = raw_y;
    } else if (raw_x >= DISPLAY_WIDTH) {
        x = DISPLAY_WIDTH - 1 - raw_y;
        y = raw_x;
    }
    if (x < 0) {
        x = 0;
    } else if (x >= DISPLAY_WIDTH) {
        x = DISPLAY_WIDTH - 1;
    }
    if (y < 0) {
        y = 0;
    } else if (y >= DISPLAY_HEIGHT) {
        y = DISPLAY_HEIGHT - 1;
    }
    *lx = x;
    *ly = y;
}

static void IRAM_ATTR touch_isr(void* /*arg*/) {
    ++s_irq_count;
    if (s_feed_pause_depth > 0) {
        return;
    }
    BaseType_t hp = pdFALSE;
    if (s_irq_sem != NULL) {
        xSemaphoreGiveFromISR(s_irq_sem, &hp);
    }
    if (hp == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

// 只清 UI 事件，保留触摸采样任务的物理按压状态。
static void clear_ui_press_locked(void) {
    s_event_head = 0;
    s_event_count = 0;
    s_ui_pressed = false;
    s_read_pressed = false;
    s_read_point.context = 0;
}

static void publish_ui(bool pressed, int lx, int ly, int raw_x, int raw_y, uint32_t context) {
    bool overflow = false, report = false;
    uint32_t overflow_count = 0;
    portENTER_CRITICAL(&s_mux);
    if (s_ui_suppress) {
        clear_ui_press_locked();
        if (!pressed) {
            s_drop_until_release = false;
        }
    } else if (s_drop_until_release) {
        s_ui_pressed = pressed;
        if (!pressed) {
            s_drop_until_release = false;
        }
    } else {
        const bool initial = pressed && !s_ui_pressed;
        const bool changed = pressed != s_ui_pressed;
        const bool moved = pressed && (lx != s_ui_pt.x || ly != s_ui_pt.y);
        if (pressed) {
            s_ui_pt.x = lx;
            s_ui_pt.y = ly;
            s_ui_pt.raw_x = raw_x;
            s_ui_pt.raw_y = raw_y;
            s_ui_pt.context = context;
            if (initial) {
                s_ui_pt.start_x = lx;
                s_ui_pt.start_y = ly;
            }
        }
        s_ui_pressed = pressed;
        if (changed || moved) {
            const unsigned tail = (s_event_head + s_event_count + TOUCH_EVENT_CAPACITY - 1) % TOUCH_EVENT_CAPACITY;
            if (pressed && !initial && s_event_count && s_events[tail].pressed && !s_events[tail].initial) {
                s_events[tail].point = s_ui_pt;
            } else if (s_event_count < TOUCH_EVENT_CAPACITY) {
                const unsigned index = (s_event_head + s_event_count++) % TOUCH_EVENT_CAPACITY;
                s_events[index] = (touch_input_event_t){s_ui_pt, pressed, initial};
            } else {
                clear_ui_press_locked();
                s_drop_until_release = pressed;
                overflow = true;
                overflow_count = ++s_event_overflows;
                const int64_t now = esp_timer_get_time();
                if (!s_overflow_log_us || now - s_overflow_log_us >= 2000000) {
                    s_overflow_log_us = now;
                    report = true;
                }
            }
        }
    }
    portEXIT_CRITICAL(&s_mux);
    if (overflow && s_sample_cb != NULL) {
        s_sample_cb(TouchInputSampleCancelled, 0, 0, 0, 0);
    }
    if (report) {
        ESP_LOGW(TAG, "operation=touch_queue result=overflow count=%lu; gesture cancelled",
                 (unsigned long)overflow_count);
    }
}

static void release_touch_sample(bool cancelled) {
    if (!s_finger_down) {
        if (!cancelled) {
            portENTER_CRITICAL(&s_mux);
            const bool cancelled_gesture = s_drop_until_release;
            s_drop_until_release = false;
            s_ui_pressed = false;
            portEXIT_CRITICAL(&s_mux);
            if (cancelled_gesture && s_sample_cb != NULL) {
                s_sample_cb(TouchInputSampleReleased, 0, 0, 0, 0);
            }
        }
        return;
    }
    s_finger_down = false;
    if (cancelled) {
        portENTER_CRITICAL(&s_mux);
        clear_ui_press_locked();
        s_drop_until_release = true;
        portEXIT_CRITICAL(&s_mux);
    } else {
        publish_ui(false, 0, 0, 0, 0, 0);
    }
    if (s_sample_cb != NULL) {
        s_sample_cb(cancelled ? TouchInputSampleCancelled : TouchInputSampleReleased, 0, 0, 0, 0);
    }
}

static void feed_one_sample(void) {
    uint8_t buf[6] = {0};
    esp_err_t read_result = ft_read(FT_REG_TD_STATUS, buf, sizeof(buf));
    if (read_result == ESP_ERR_INVALID_STATE) {
        return;  // Paused intentionally, not a touch-chip read failure.
    }
    ++s_samples;
    s_last_read_error = read_result;
    if (read_result != ESP_OK) {
        ++s_read_errors;
        const int64_t now = esp_timer_get_time();
        if (!s_error_log_us || now - s_error_log_us >= 2000000) {
            s_error_log_us = now;
            ESP_LOGW(TAG, "operation=sample stage=i2c result=cancelled code=%d count=%lu pressed=%d",
                     read_result, (unsigned long)s_read_errors, s_finger_down);
        }
        release_touch_sample(true);
        return;
    }
    const int n = buf[0] & 0x0F;
    if (n == 0 || n > 2) {
        release_touch_sample(n > 2);
        return;
    }

    const int ev = (buf[1] >> 6) & 0x03;
    if (ev != FT_EVENT_DOWN && ev != FT_EVENT_CONTACT) {
        release_touch_sample(ev != FT_EVENT_UP);
        return;
    }

    const int raw_x = ((buf[1] & 0x0F) << 8) | buf[2];
    const int raw_y = ((buf[3] & 0x0F) << 8) | buf[4];
    s_last_raw_x = raw_x;
    s_last_raw_y = raw_y;
    int lx = 0;
    int ly = 0;
    map_to_logical(raw_x, raw_y, &lx, &ly);

    static int s_last_lx = -1;
    static int s_last_ly = -1;
    const bool edge = !s_finger_down;
    if (edge || lx != s_last_lx || ly != s_last_ly) {
        ESP_LOGD(TAG, "touch %s raw=(%d,%d) logical=(%d,%d)", edge ? "down" : "move", raw_x, raw_y, lx, ly);
        s_last_lx = lx;
        s_last_ly = ly;
    }
    s_finger_down = true;

    uint32_t context = 0;
    if (s_sample_cb != NULL) {
        context = s_sample_cb(TouchInputSamplePressed, raw_x, raw_y, lx, ly);
    }
    // sample_cb 可能已 set_ui_suppress（盖板键）
    publish_ui(true, lx, ly, raw_x, raw_y, context);
}

static void touch_feed_task(void* /*arg*/) {
    ESP_LOGI(TAG, "touch_feed start prio=%d period=%dms (INT gpio%d)", TOUCH_FEED_PRIO, TOUCH_FEED_MS,
             (int)TOUCH_INT_PIN);
    for (;;) {
        if (s_feed_pause_depth > 0 || InputSamplingPaused()) {
            while (xSemaphoreTake(s_irq_sem, 0) == pdTRUE) {
            }
            vTaskDelay(pdMS_TO_TICKS(TOUCH_FEED_MS));
            continue;
        }
        // IRQ is a latency hint. Poll as fallback so a missed edge cannot disable input.
        const TickType_t wait = pdMS_TO_TICKS(s_finger_down ? TOUCH_FEED_MS : 20);
        xSemaphoreTake(s_irq_sem, wait);
        if (s_feed_pause_depth > 0 || InputSamplingPaused()) {
            continue;
        }
        // 合并连抖边沿
        while (xSemaphoreTake(s_irq_sem, 0) == pdTRUE) {
        }
        feed_one_sample();
        // 未读到触点但 INT 仍低时补采；按住阶段沿用周期，避免连续重复占用总线。
        if (!s_finger_down && gpio_get_level(TOUCH_INT_PIN) == 0) {
            feed_one_sample();
        }
    }
}

bool touch_input_init(void) {
    s_ok = false;
    s_finger_down = false;
    clear_ui_press_locked();
    s_drop_until_release = false;
    s_event_overflows = 0;
    s_overflow_log_us = s_error_log_us = 0;
    s_ui_suppress = false;
    s_feed_pause_depth = 0;

    if (s_irq_sem == NULL) {
        s_irq_sem = xSemaphoreCreateBinary();
        if (s_irq_sem == NULL) {
            ESP_LOGE(TAG, "irq sem create fail");
            return false;
        }
    }

    gpio_config_t io = {
        .pin_bit_mask = (1ULL << TOUCH_INT_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&io);

    epd_board_adapter_tp_reset();

    uint8_t chip = 0;
    uint8_t fw = 0;
    esp_err_t id_err = ft_read(FT_REG_CHIP_ID, &chip, 1);
    ft_read(FT_REG_FW_VER, &fw, 1);
    if (id_err != ESP_OK) {
        ESP_LOGE(TAG, "no ACK at 0x%02X INT=%d (%s)", TOUCH_I2C_ADDR, gpio_get_level(TOUCH_INT_PIN),
                 esp_err_to_name(id_err));
        return false;
    }
    // 0x00：按下期间 INT 保持低 → 下降沿起采，feed 续采至抬起
    ft_write(FT_REG_INT_MODE, 0x00);

    esp_err_t isr = gpio_install_isr_service(0);
    if (isr != ESP_OK && isr != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "gpio_install_isr_service: %s", esp_err_to_name(isr));
    }
    gpio_isr_handler_remove(TOUCH_INT_PIN);
    if (gpio_isr_handler_add(TOUCH_INT_PIN, touch_isr, NULL) != ESP_OK) {
        ESP_LOGE(TAG, "isr_handler_add GPIO%d fail", (int)TOUCH_INT_PIN);
        return false;
    }

    if (s_feed_task == NULL) {
        if (FirmwareCreateTask(touch_feed_task, "touch_feed", TOUCH_FEED_STACK, NULL, TOUCH_FEED_PRIO, &s_feed_task, tskNO_AFFINITY, 0) !=
            pdPASS) {
            ESP_LOGE(TAG, "touch_feed create fail");
            gpio_isr_handler_remove(TOUCH_INT_PIN);
            return false;
        }
    }

    // 上电 INT 已低：踢一脚避免漏首点
    if (gpio_get_level(TOUCH_INT_PIN) == 0) {
        xSemaphoreGive(s_irq_sem);
    }

    s_ok = true;
    ESP_LOGI(TAG, "ok chip=0x%02X%s fw=0x%02X INT=GPIO%d level=%d mode=irq+feed", chip,
             chip == FT_CHIP_ID_6336 ? " (FT6336)" : "", fw, (int)TOUCH_INT_PIN, gpio_get_level(TOUCH_INT_PIN));
    return true;
}

void touch_input_set_sample_cb(touch_input_sample_cb_t cb) {
    s_sample_cb = cb;
}

void touch_input_set_ui_suppress(bool suppress) {
    portENTER_CRITICAL(&s_mux);
    s_ui_suppress = suppress;
    if (suppress) {
        clear_ui_press_locked();
    }
    portEXIT_CRITICAL(&s_mux);
}

void touch_input_set_feed_paused(bool paused) {
    bool now_paused = false;
    bool edge_resume = false;
    portENTER_CRITICAL(&s_mux);
    if (paused) {
        if (s_feed_pause_depth < 100) {
            s_feed_pause_depth += 1;
        }
        // Keep sampled press/release edges while the shared bus is briefly paused.
    } else if (s_feed_pause_depth > 0) {
        s_feed_pause_depth -= 1;
        edge_resume = (s_feed_pause_depth == 0);
    }
    now_paused = (s_feed_pause_depth > 0);
    portEXIT_CRITICAL(&s_mux);
    if (edge_resume && s_irq_sem != NULL && gpio_get_level(TOUCH_INT_PIN) == 0) {
        xSemaphoreGive(s_irq_sem);
    }
    if ((paused && s_feed_pause_depth == 1) || edge_resume) {
        ESP_LOGD(TAG, "feed %s depth=%d", now_paused ? "paused" : "resumed", s_feed_pause_depth);
    }
}

bool touch_input_has_pending_edges(void) {
    if (!s_ok) {
        return false;
    }
    bool pending = false;
    portENTER_CRITICAL(&s_mux);
    pending = s_event_count != 0;
    portEXIT_CRITICAL(&s_mux);
    return pending;
}

bool touch_input_read(touch_input_point_t* out) {
    if (!s_ok) {
        return false;
    }
    portENTER_CRITICAL(&s_mux);
    if (s_event_count) {
        const touch_input_event_t* event = &s_events[s_event_head];
        s_read_point = event->point;
        s_read_pressed = event->pressed;
        s_event_head = (s_event_head + 1) % TOUCH_EVENT_CAPACITY;
        --s_event_count;
    }
    const touch_input_point_t point = s_read_point;
    const bool pressed = s_read_pressed;
    portEXIT_CRITICAL(&s_mux);
    if (out != NULL) {
        *out = point;
    }
    return pressed;
}

void touch_input_discard_pending(void) {
    portENTER_CRITICAL(&s_mux);
    const bool held = s_ui_pressed || s_drop_until_release;
    clear_ui_press_locked();
    s_drop_until_release = held;
    portEXIT_CRITICAL(&s_mux);
}

bool touch_input_ok(void) {
    return s_ok;
}

touch_input_stats_t touch_input_stats(void) {
    touch_input_stats_t stats = {
        .ok = s_ok,
        .samples = s_samples,
        .read_errors = s_read_errors,
        .irqs = s_irq_count,
        .last_error = s_last_read_error,
        .raw_x = s_last_raw_x,
        .raw_y = s_last_raw_y,
        .irq_level = gpio_get_level(TOUCH_INT_PIN),
        .pause_depth = s_feed_pause_depth,
    };
    return stats;
}
