#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <vector>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include "uart_gpio.h"
#include "boards/common/io/IOExpander.hpp"
#include "boards/common/audio/bluetooth/simple_uart.hpp"
#include "infra/tasks/task_create.h"

static constexpr const char* TAG = "UartGpio";
static constexpr unsigned kTimeoutMs = 100;
static uint8_t s_address = 0;
static std::atomic<TaskHandle_t> s_input_task{nullptr};
static SemaphoreHandle_t s_reply_ready = nullptr;
static std::mutex s_reply_mutex;
static uint8_t s_sequence = 0;
static uint8_t s_expected_sequence = 0;
static uint8_t s_expected_command = 0;
static uint8_t s_reply[8]{};
static size_t s_reply_size = 0;
static esp_err_t s_reply_result = ESP_FAIL;
static bool s_waiting = false;
static uint32_t s_inputs = 0;
static std::mutex s_sample_mutex;
static std::atomic<bool> s_paused{false};
static std::atomic<uint32_t> s_valid{0};
static std::atomic<uint32_t> s_levels{0};
static std::atomic<TickType_t> s_sample_ticks[32]{};

static uint16_t UartGpioCrc(const uint8_t* data, size_t size) {
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < size; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
        }
    }
    return crc;
}

static void UartGpioOnFrame(const uint8_t* frame, size_t size) {
    const uint16_t crc = UartGpioCrc(frame + 1, size - 3);
    if (frame[1] != s_address || frame[size - 2] != (crc >> 8) || frame[size - 1] != (crc & 0xff)) {
        static unsigned errors = 0;
        if (++errors == 1 || errors % 64 == 0) {
            ESP_LOGW(TAG, "operation=receive result=invalid_frame count=%u", errors);
        }
        return;
    }
    // EVENT 仅通知采样任务，接收任务不能等待自己的串口应答。
    if (frame[3] == 0xc0 && frame[2] == 0) {
        const auto task = s_input_task.load();
        if (task && frame[4] == 0 && frame[5] == 2 && frame[6] < 32 &&
            (s_inputs & (1u << frame[6])) && frame[7] == 2) {
            xTaskNotifyGive(task);
        }
        return;
    }
    std::lock_guard<std::mutex> lock(s_reply_mutex);
    if (!s_waiting || frame[2] != s_expected_sequence ||
        (frame[3] != (s_expected_command | 0x80) && frame[3] != 0xff)) {
        return;
    }
    s_reply_size = frame[5];
    memcpy(s_reply, frame + 6, s_reply_size);
    s_reply_result = frame[4] == 0 && frame[3] != 0xff ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
    s_waiting = false;
    xSemaphoreGive(s_reply_ready);
}

// 只在唯一 UART 接收任务运行；跨数据块保留帧状态，二进制不进入 AT/页面解析器。
static void UartGpioFilter(std::vector<uint8_t>& data) {
    static uint8_t frame[16]{};
    static size_t used = 0;
    static size_t discard = 0;
    static TickType_t last_byte = 0;
    static unsigned utf8_remaining = 0;
    const TickType_t now = xTaskGetTickCount();
    if (now - last_byte > pdMS_TO_TICKS(200)) {
        used = 0;
        discard = 0;
        utf8_remaining = 0;
    }
    last_byte = now;
    size_t text_size = 0;
    for (uint8_t byte : data) {
        if (discard != 0) {
            --discard;
            continue;
        }
        if (used == 0 && (byte != 0xa5 || utf8_remaining != 0)) {
            data[text_size++] = byte;
            if (utf8_remaining != 0 && (byte & 0xc0) == 0x80) {
                --utf8_remaining;
            } else if (byte >= 0xc2 && byte <= 0xdf) {
                utf8_remaining = 1;
            } else if (byte >= 0xe0 && byte <= 0xef) {
                utf8_remaining = 2;
            } else if (byte >= 0xf0 && byte <= 0xf4) {
                utf8_remaining = 3;
            } else {
                utf8_remaining = 0;
            }
            continue;
        }
        frame[used++] = byte;
        if (used == 6 && frame[5] > 8) {
            discard = static_cast<size_t>(frame[5]) + 2;
            used = 0;
            static unsigned length_errors = 0;
            if (++length_errors == 1 || length_errors % 64 == 0) {
                ESP_LOGW(TAG, "operation=receive result=invalid_length count=%u", length_errors);
            }
        } else if (used >= 6 && used == static_cast<size_t>(frame[5]) + 8) {
            UartGpioOnFrame(frame, used);
            used = 0;
        }
    }
    data.resize(text_size);
}

static esp_err_t UartGpioCommand(uint8_t command, const uint8_t* payload, size_t size,
                                 uint8_t* reply, size_t expected_size) {
    auto& uart = SimpleUart::getInstance();
    std::unique_lock<std::recursive_timed_mutex> transaction(uart.commandMutex(), std::defer_lock);
    if (!transaction.try_lock_for(std::chrono::milliseconds(kTimeoutMs))) {
        return ESP_ERR_TIMEOUT;
    }
    if (s_paused.load() || !s_reply_ready || !uart.isInitialized() || size > 8) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t frame[15] = {0xa5, s_address, 0, command, static_cast<uint8_t>(size)};
    if (++s_sequence == 0) {
        ++s_sequence;
    }
    frame[2] = s_sequence;
    if (size != 0) {
        memcpy(frame + 5, payload, size);
    }
    const uint16_t crc = UartGpioCrc(frame + 1, size + 4);
    frame[size + 5] = crc >> 8;
    frame[size + 6] = crc & 0xff;
    xSemaphoreTake(s_reply_ready, 0);
    {
        std::lock_guard<std::mutex> lock(s_reply_mutex);
        s_expected_sequence = s_sequence;
        s_expected_command = command;
        s_waiting = true;
    }
    const bool sent = uart.sendData(frame, size + 7);
    const bool received = sent && xSemaphoreTake(s_reply_ready, pdMS_TO_TICKS(kTimeoutMs)) == pdTRUE;
    std::lock_guard<std::mutex> lock(s_reply_mutex);
    s_waiting = false;
    if (!received) {
        return sent ? ESP_ERR_TIMEOUT : ESP_FAIL;
    }
    if (s_reply_result != ESP_OK || s_reply_size != expected_size) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (expected_size != 0) {
        memcpy(reply, s_reply, expected_size);
    }
    return ESP_OK;
}

static void UartGpioInputTask(void*) {
    s_input_task.store(xTaskGetCurrentTaskHandle());
    // 初始化已同步采样，首轮等待期间给板级上电命令留出串口。
    esp_err_t err = ESP_OK;
    while (true) {
        // 下降沿提前触发采样，松开和漏帧仍由周期采样确认。
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(err == ESP_OK ? 20 : 200));
        if (s_paused.load()) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        err = UartGpioRefreshInputs();
    }
}

static esp_err_t ConfigureInputs(uint32_t input_mask) {
    uint8_t info[3]{};
    esp_err_t err = ESP_FAIL;
    for (unsigned attempt = 0; attempt < 10; ++attempt) {
        err = UartGpioCommand(4, nullptr, 0, info, sizeof(info));
        if (err == ESP_OK) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (err != ESP_OK || info[0] != 3 || info[1] != 32) {
        ESP_LOGE(TAG, "operation=initialize stage=get_info code=%d version=%u pins=%u", int(err), info[0], info[1]);
        return err == ESP_OK ? ESP_ERR_NOT_SUPPORTED : err;
    }
    const uint8_t mode = (info[2] & 1) ? 2 : 0;
    if (!mode) {
        ESP_LOGW(TAG, "operation=initialize stage=interrupt unsupported, using polling");
    }
    for (uint8_t pin = 0; pin < 32; ++pin) {
        if (!(input_mask & (1u << pin))) {
            continue;
        }
        const uint8_t request[] = {pin, mode};
        uint8_t reply[2]{};
        err = UartGpioCommand(3, request, sizeof(request), reply, sizeof(reply));
        if (err != ESP_OK || memcmp(request, reply, sizeof(reply)) != 0) {
            ESP_LOGE(TAG, "operation=initialize stage=input pin=%u code=%d", pin, int(err));
            return err == ESP_OK ? ESP_ERR_INVALID_RESPONSE : err;
        }
    }
    return ESP_OK;
}

void UartGpioPause() {
    s_paused.store(true);
    s_valid.store(0);
}

esp_err_t UartGpioResume() {
    auto& uart = SimpleUart::getInstance();
    std::lock_guard<std::recursive_timed_mutex> lock(uart.commandMutex());
    s_paused.store(false);
    const esp_err_t err = ConfigureInputs(s_inputs);
    if (err != ESP_OK) {
        s_paused.store(true);
        return err;
    }
    if (auto task = s_input_task.load()) {
        xTaskNotifyGive(task);
    }
    return ESP_OK;
}

esp_err_t IOExpander::begin(uint8_t address, esp_err_t (*prepare)(esp_err_t probe)) {
    uint32_t output_mask = 0;
    uint32_t input_mask = 0;
    buildDirectionMasks(&output_mask, &input_mask);
    constexpr uint32_t reserved = (1u << 0) | (1u << 1) | (1u << 7) | (1u << 8);
    if (!input_mask || (output_mask & reserved)) {
        ESP_LOGE(TAG, "operation=initialize stage=pin_map result=invalid");
        return ESP_ERR_INVALID_ARG;
    }
    if (!prepare) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_reply_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    s_address = address;
    s_reply_ready = xSemaphoreCreateBinary();
    if (!s_reply_ready) {
        ESP_LOGE(TAG, "operation=initialize stage=reply_semaphore result=no_memory");
        return ESP_ERR_NO_MEM;
    }
    struct InitRollback {
        bool committed = false; // 输入任务成功创建后由常驻驱动持有资源
        ~InitRollback() {
            if (committed) {
                return;
            }
            std::lock_guard<std::mutex> lock(s_reply_mutex);
            SimpleUart::getInstance().registerReceiveFilter(nullptr);
            s_waiting = false;
            vSemaphoreDelete(s_reply_ready);
            s_reply_ready = nullptr;
            s_inputs = 0;
            s_valid.store(0);
        }
    } rollback;
    auto& uart = SimpleUart::getInstance();
    uart.registerReceiveFilter(UartGpioFilter);
    if (!uart.isInitialized()) {
        ESP_LOGE(TAG, "operation=initialize stage=uart result=failed");
        return ESP_FAIL;
    }
    uint8_t info[3]{};
    esp_err_t err = UartGpioCommand(4, nullptr, 0, info, sizeof(info));
    if (err == ESP_ERR_TIMEOUT) {
        err = UartGpioCommand(4, nullptr, 0, info, sizeof(info));
    }
    err = prepare(err);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "operation=initialize stage=prepare code=%d", int(err));
        return err;
    }
    err = ConfigureInputs(input_mask);
    if (err != ESP_OK) {
        return err;
    }
    s_inputs = input_mask;
    err = UartGpioRefreshInputs();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "operation=initialize stage=sample_inputs code=%d", int(err));
        return err;
    }
    if (FirmwareCreateTask(UartGpioInputTask, "gpio_inputs", 3072, nullptr, 5, nullptr, tskNO_AFFINITY, 0) != pdPASS) {
        ESP_LOGE(TAG, "operation=initialize stage=input_task result=no_memory");
        return ESP_ERR_NO_MEM;
    }
    rollback.committed = true;
    initialized_ = true;
    ESP_LOGI(TAG, "UART GPIO protocol V3 ready");
    return ESP_OK;
}

esp_err_t IOExpander::writeOutput(uint8_t pin, bool high) {
    const uint8_t request[] = {pin, static_cast<uint8_t>(high)};
    uint8_t reply[2]{};
    auto err = UartGpioCommand(1, request, sizeof(request), reply, sizeof(reply));
    if (err == ESP_ERR_TIMEOUT) {
        // 设置同一电平可安全重发，新序号隔离迟到的应答。
        ESP_LOGW(TAG, "operation=write pin=%u result=timeout retry=1", pin);
        err = UartGpioCommand(1, request, sizeof(request), reply, sizeof(reply));
    }
    if (err == ESP_OK && memcmp(request, reply, sizeof(reply)) != 0) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "operation=write pin=%u level=%u code=%d", pin, unsigned(high), int(err));
    }
    return err;
}

esp_err_t IOExpander::readInput(uint8_t pin, uint8_t* level) {
    if (!(s_inputs & (1u << pin))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!(s_valid.load() & (1u << pin)) ||
        xTaskGetTickCount() - s_sample_ticks[pin].load() > pdMS_TO_TICKS(100)) {
        return ESP_ERR_TIMEOUT;
    }
    *level = (s_levels.load() >> pin) & 1;
    return ESP_OK;
}

esp_err_t UartGpioRefreshInputs() {
    std::lock_guard<std::mutex> lock(s_sample_mutex);
    if (s_paused.load()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t result = ESP_OK;
    for (uint8_t pin = 0; pin < 32; ++pin) {
        const uint32_t mask = 1u << pin;
        if (!(s_inputs & mask)) {
            continue;
        }
        uint8_t level = 0;
        const auto err = UartGpioCommand(2, &pin, 1, &level, 1);
        if (err != ESP_OK || level > 1) {
            s_valid.fetch_and(~mask);
            result = err == ESP_OK ? ESP_ERR_INVALID_RESPONSE : err;
            continue;
        }
        if (level) {
            s_levels.fetch_or(mask);
        } else {
            s_levels.fetch_and(~mask);
        }
        s_sample_ticks[pin].store(xTaskGetTickCount());
        s_valid.fetch_or(mask);
    }
    if (s_paused.load()) {
        s_valid.store(0);
        return ESP_ERR_INVALID_STATE;
    }
    static bool failed = false;
    if (result != ESP_OK && !failed) {
        ESP_LOGW(TAG, "operation=sample_inputs code=%d; key snapshots invalidated", int(result));
    } else if (result == ESP_OK && failed) {
        ESP_LOGI(TAG, "operation=sample_inputs result=recovered");
    }
    failed = result != ESP_OK;
    return result;
}
