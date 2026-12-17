#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include <driver/uart.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "infra/tasks/task_create.h"

/**
 * @brief 简易 UART 单例（BT AT；对齐 397 SimpleUart，适配 IDF 6.1）
 */
class SimpleUart {
public:
    /** @brief 获取蓝牙串口实例 */
    static SimpleUart& getInstance() {
        static SimpleUart instance;
        return instance;
    }

    SimpleUart(const SimpleUart&) = delete;
    SimpleUart& operator=(const SimpleUart&) = delete;

    /** @brief 初始化串口驱动和接收任务，失败时释放已申请资源 */
    bool begin(int txPin, int rxPin, int baudRate, uart_port_t uartNum = UART_NUM_1, bool shortReplies = false) {
        if (m_initialized) {
            return false;
        }

        m_uartNum = uartNum;
        m_shortReplies = shortReplies;
        m_txPin = txPin;
        m_rxPin = rxPin;
        m_baudRate = baudRate;

        uart_config_t uartConfig = {};
        uartConfig.baud_rate = m_baudRate;
        uartConfig.data_bits = UART_DATA_8_BITS;
        uartConfig.parity = UART_PARITY_DISABLE;
        uartConfig.stop_bits = UART_STOP_BITS_1;
        uartConfig.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
        uartConfig.rx_flow_ctrl_thresh = 0;
        uartConfig.rx_glitch_filt_thresh = 0;
        uartConfig.source_clk = UART_SCLK_DEFAULT;
        uartConfig.flags.allow_pd = 0;

        esp_err_t result = uart_driver_install(m_uartNum, RX_BUFFER_SIZE, TX_BUFFER_SIZE, 10, &m_uartQueue, 0);
        if (result != ESP_OK) {
            ESP_LOGE("SimpleUart", "operation=initialize stage=driver_install code=%d", static_cast<int>(result));
            return false;
        }
        result = uart_param_config(m_uartNum, &uartConfig);
        if (result != ESP_OK) {
            ESP_LOGE("SimpleUart", "operation=initialize stage=parameters code=%d", static_cast<int>(result));
            uart_driver_delete(m_uartNum);
            m_uartQueue = nullptr;
            return false;
        }
        result = uart_set_pin(m_uartNum, m_txPin, m_rxPin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
        if (result != ESP_OK) {
            ESP_LOGE("SimpleUart", "operation=initialize stage=pins code=%d", static_cast<int>(result));
            uart_driver_delete(m_uartNum);
            m_uartQueue = nullptr;
            return false;
        }

        if (FirmwareCreateTask(uartReceiveTask, "uart_rx_task", 4096, this, 10, &m_rxTaskHandle, tskNO_AFFINITY, 0) != pdPASS) {
            ESP_LOGE("SimpleUart", "operation=initialize stage=receive_task result=no_memory");
            uart_driver_delete(m_uartNum);
            m_uartQueue = nullptr;
            m_rxTaskHandle = nullptr;
            return false;
        }
        m_initialized = true;
        return true;
    }

    /** @brief 设置可替换的页面数据回调，传入空回调可取消 */
    void registerCallback(std::function<void(const std::vector<uint8_t>&)> callback) {
        std::lock_guard<std::mutex> lock(m_callbackMutex);
        m_callback = callback;
    }

    /** @brief 注册二进制帧过滤器，剩余数据交给蓝牙协议和页面。 */
    void registerReceiveFilter(void (*filter)(std::vector<uint8_t>&)) {
        std::lock_guard<std::mutex> lock(m_callbackMutex);
        m_filter = filter;
    }

    /** @brief 设置独立于页面回调的协议应答观察者，由串口接收任务调用 */
    void registerObserver(std::function<void(const std::vector<uint8_t>&)> observer) {
        std::lock_guard<std::mutex> lock(m_callbackMutex);
        m_observer = observer;
    }

    /** @brief 设置独占的原始字节接收者；设置期间不调用页面回调和协议观察者，传入空回调恢复 */
    void setRawSink(std::function<void(const uint8_t*, size_t)> sink) {
        std::lock_guard<std::mutex> lock(m_callbackMutex);
        m_rawSink = std::move(sink);
    }

    /** @brief 发送指定字节数的数据，返回是否完整写入串口 */
    bool sendData(const uint8_t* data, size_t length) {
        std::lock_guard<std::recursive_timed_mutex> lock(m_commandMutex);
        if (!m_initialized) {
            return false;
        }
        return uart_write_bytes(m_uartNum, reinterpret_cast<const char*>(data), length) == static_cast<int>(length);
    }

    /** @brief 等待已写入的数据从硬件发送完毕 */
    bool waitTxDone(int timeout_ms) {
        if (!m_initialized) {
            return false;
        }
        return uart_wait_tx_done(m_uartNum, pdMS_TO_TICKS(timeout_ms)) == ESP_OK;
    }

    /** @brief 发送字符串内容 */
    bool sendString(const std::string& data) {
        return sendData(reinterpret_cast<const uint8_t*>(data.c_str()), data.length());
    }

    /** @brief 发送以空字符结尾的字符串 */
    bool sendString(const char* data) {
        if (data == nullptr) {
            return false;
        }
        return sendData(reinterpret_cast<const uint8_t*>(data), strlen(data));
    }

    /** @brief 查询串口驱动和接收任务是否已初始化 */
    bool isInitialized() const {
        return m_initialized;
    }

    /** @brief 获取多指令事务与共享电源复位使用的串口互斥锁 */
    std::recursive_timed_mutex& commandMutex() {
        return m_commandMutex;
    }

private:
    SimpleUart() = default;

    ~SimpleUart() {
        if (m_rxTaskHandle != nullptr) {
            vTaskDelete(m_rxTaskHandle);
            m_rxTaskHandle = nullptr;
        }
        if (m_initialized) {
            uart_driver_delete(m_uartNum);
            m_initialized = false;
        }
    }

    static void uartReceiveTask(void* arg) {
        auto* uart = static_cast<SimpleUart*>(arg);
        uint8_t buffer[RX_BUFFER_SIZE];
        uint32_t allocation_failures = 0;
        uint32_t callback_failures = 0;
        while (true) {
            // 短应答只阻塞等待首字节，再读取已经到达的剩余数据。
            const size_t requested = uart->m_shortReplies ? 1 : RX_BUFFER_SIZE - 1;
            int length = uart_read_bytes(uart->m_uartNum, buffer, requested, pdMS_TO_TICKS(100));
            if (length > 0 && uart->m_shortReplies) {
                const int available = uart_read_bytes(uart->m_uartNum, buffer + length, RX_BUFFER_SIZE - length, 0);
                if (available > 0) {
                    length += available;
                }
            }
            if (length > 0) {
                try {
                    std::function<void(const uint8_t*, size_t)> raw_sink;
                    std::function<void(const std::vector<uint8_t>&)> callback;
                    void (*filter)(std::vector<uint8_t>&);
                    std::function<void(const std::vector<uint8_t>&)> observer;
                    {
                        std::lock_guard<std::mutex> lock(uart->m_callbackMutex);
                        raw_sink = uart->m_rawSink;
                        callback = uart->m_callback;
                        observer = uart->m_observer;
                        filter = uart->m_filter;
                    }
                    if (raw_sink) {
                        raw_sink(buffer, size_t(length));
                        continue;
                    }
                    std::vector<uint8_t> data(buffer, buffer + length);
                    if (filter) {
                        filter(data);
                        if (data.empty()) {
                            continue;
                        }
                    }
                    if (observer) {
                        observer(data);
                    }
                    if (callback) {
                        callback(data);
                    }
                } catch (const std::bad_alloc&) {
                    ++allocation_failures;
                    if (allocation_failures == 1 || allocation_failures % 64 == 0) {
                        ESP_LOGE("SimpleUart", "operation=receive result=no_memory bytes=%d discarded=%lu", length,
                                 static_cast<unsigned long>(allocation_failures));
                    }
                } catch (...) {
                    ++callback_failures;
                    if (callback_failures == 1 || callback_failures % 64 == 0) {
                        ESP_LOGE("SimpleUart", "operation=receive result=callback_exception bytes=%d discarded=%lu",
                                 length, static_cast<unsigned long>(callback_failures));
                    }
                }
            }
        }
    }

    static constexpr size_t RX_BUFFER_SIZE = 1024;
    static constexpr size_t TX_BUFFER_SIZE = 1024;

    uart_port_t m_uartNum = UART_NUM_1;
    int m_txPin = 0;
    int m_rxPin = 0;
    int m_baudRate = 115200;
    bool m_initialized = false;
    bool m_shortReplies = false;
    TaskHandle_t m_rxTaskHandle = nullptr;
    QueueHandle_t m_uartQueue = nullptr;
    std::function<void(const std::vector<uint8_t>&)> m_callback;  // 页面可替换的数据回调
    std::function<void(const std::vector<uint8_t>&)> m_observer;  // 持续处理协议应答的观察者
    std::function<void(const uint8_t*, size_t)> m_rawSink;        // 设置期间独占全部接收字节
    void (*m_filter)(std::vector<uint8_t>&) = nullptr;
    std::mutex m_callbackMutex;                                   // 保护回调注册与接收任务快照
    std::recursive_timed_mutex m_commandMutex;                    // 保证存储事务期间不插入其他命令或复位
};
