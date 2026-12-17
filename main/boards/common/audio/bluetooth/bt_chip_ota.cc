#include "bt_chip_ota.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <sys/stat.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/stream_buffer.h>
#include <freertos/task.h>
#include "simple_uart.hpp"

static constexpr const char* TAG = "BtChipOta";
static constexpr const char* TAG_LINK = "OtaLink";  // 每条收发消息一行，便于对照协议

static constexpr size_t kHeaderSize = 32;          // OTA 包头长度
static constexpr size_t kPartitionNameSize = 16;   // 0x03 载荷开头的目标分区名字段
static constexpr size_t kRequestPayloadMax = kPartitionNameSize + kHeaderSize;
static constexpr const char* kAppPartition = "app_a";  // 芯片按当前运行分区改写另一个 app 分区
// true：按 Wiki 发 0x03（Length=0x20，载荷为 32 字节包头）
// false：按 V1.11 串口拼帧逻辑发（Length=0x30，16 字节分区名 + 32 字节包头）
// 实测 V1.11 静默丢弃 Length=0x20 的 0x03，只接受 0x30
static constexpr bool kRequestWikiFormat = false;
static constexpr bool kTrace = false;              // true 时逐帧打印收发字节，仅联调用
static constexpr size_t kTraceHexMax = 56;         // 单行最多打印的字节数
static constexpr size_t kMaxData = 512;            // V1.11 串口拼帧允许的 0x05 数据上限
static constexpr size_t kMaxReplyPayload = 32;     // 芯片应答载荷上限，超出视为失步
static constexpr size_t kRxBufferSize = 2048;      // 原始接收缓冲
static constexpr size_t kValidateChunk = 4096;     // 整包校验的分块大小
static constexpr int kEnterTimeoutMs = 2000;       // AT+OTA=1 应答等待
static constexpr int kReplyTimeoutMs = 3000;       // 0x02 应答等待
static constexpr int kRequestTimeoutMs = 10000;    // 0x04 应答等待，芯片可能先擦除 Flash
static constexpr int kPageTimeoutMs = 10000;       // 完整分段的 0x0C 等待，含芯片写 Flash 与擦除重试
static constexpr int kTxDoneTimeoutMs = 200;       // 单帧发送完成等待，115200 下 520 字节约 45 ms
static constexpr int kProbeTimeoutMs = 1000;       // 失败后探测芯片是否仍在 OTA 模式
static constexpr int kTailPageTimeoutMs = 1000;    // 末尾不足一段时的 0x0C 等待
static constexpr int kVerifyTimeoutMs = 20000;     // 0x08 等待，芯片需回读整包计算 CRC
static constexpr int kQueryAttempts = 5;           // 0x01 最多发送次数
static constexpr int kRequestAttempts = 3;         // 0x03 最多发送次数
static constexpr int kPageRetries = 3;             // 同一分段最多重传次数

enum : uint8_t {
    kCmdQuery = 0x01,
    kCmdInfo = 0x02,
    kCmdRequest = 0x03,
    kCmdAccept = 0x04,
    kCmdData = 0x05,
    kCmdEnd = 0x07,
    kCmdResult = 0x08,
    kCmdReboot = 0x0B,
    kCmdPageCrc = 0x0C,
    kCmdPageAck = 0x0D,
};

struct Frame {
    uint8_t cmd = 0;
    uint8_t seq = 0;
    uint16_t len = 0;
    uint8_t payload[kMaxReplyPayload] = {};
};

static StreamBufferHandle_t s_rx = nullptr;   // 原始接收字节，创建后不释放，避免与接收任务竞争
static uint8_t s_tx[4 + 4 + kMaxData];        // 发送帧缓冲，同一时间只有一次升级
static uint8_t s_data[4 + kMaxData];          // 0x05 载荷：Addr + Data
static uint32_t s_discarded = 0;              // 重新对齐时丢弃的字节数，用于诊断
static uint8_t s_discard_log[64];             // 最早丢弃的字节，失败时打印
static size_t s_discard_log_len = 0;

static uint16_t Get16(const uint8_t* p) {
    return uint16_t(p[0] | (p[1] << 8));
}

static uint32_t Get32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

static void Put16(uint8_t* p, uint16_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
}

static void Put32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

/** @brief CRC-16/CCITT-FALSE，与芯片 _app_ota_cal_crc 一致 */
static uint16_t Crc16(const uint8_t* data, size_t size, uint16_t crc) {
    for (size_t i = 0; i < size; ++i) {
        crc = uint16_t((crc >> 8) | (crc << 8));
        crc ^= data[i];
        crc ^= uint16_t((crc & 0xFF) >> 4);
        crc ^= uint16_t(crc << 12);
        crc ^= uint16_t((crc & 0xFF) << 5);
    }
    return crc;
}

static void ParseHeader(const uint8_t* h, BtChipOtaHeader* out) {
    out->vid = Get16(h + 0);
    out->pid = Get16(h + 2);
    out->device_class = Get16(h + 4);
    out->mcu_ver = Get16(h + 6);
    out->flag = Get16(h + 8);
    out->crc = Get16(h + 10);
    out->len = Get32(h + 12);
    out->addr1 = Get32(h + 16);
    out->addr2 = Get32(h + 20);
    out->ota_ver = Get32(h + 24);
}

const char* BtChipOta_ErrorName(BtChipOtaError error) {
    switch (error) {
        case BtChipOtaError::None: return "none";
        case BtChipOtaError::File: return "file";
        case BtChipOtaError::Enter: return "enter";
        case BtChipOtaError::Query: return "query";
        case BtChipOtaError::Request: return "request";
        case BtChipOtaError::Rejected: return "rejected";
        case BtChipOtaError::Data: return "data";
        case BtChipOtaError::PageCheck: return "page_check";
        case BtChipOtaError::Verify: return "verify";
    }
    return "unknown";
}

using FilePtr = std::unique_ptr<FILE, int (*)(FILE*)>;

static FilePtr OpenFile(const char* path) {
    return FilePtr(path != nullptr ? fopen(path, "rb") : nullptr, fclose);
}

/** @brief 读取头部并检查长度，不计算 CRC */
static bool ReadHeader(FILE* file, const char* path, uint8_t* raw, BtChipOtaHeader* header) {
    struct stat st{};
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    if (fread(raw, 1, kHeaderSize, file) != kHeaderSize) {
        return false;
    }
    ParseHeader(raw, header);
    if (header->len == 0 || uint64_t(header->len) + kHeaderSize != uint64_t(st.st_size)) {
        ESP_LOGW(TAG, "operation=validate result=length_mismatch len=%lu size=%ld", (unsigned long)header->len,
                 (long)st.st_size);
        return false;
    }
    return true;
}

bool BtChipOta_ValidateFile(const char* path, BtChipOtaHeader* header) {
    FilePtr file = OpenFile(path);
    if (!file) {
        return false;
    }
    uint8_t raw[kHeaderSize];
    BtChipOtaHeader parsed;
    if (!ReadHeader(file.get(), path, raw, &parsed)) {
        return false;
    }
    std::unique_ptr<uint8_t[]> chunk(new (std::nothrow) uint8_t[kValidateChunk]);
    if (!chunk) {
        ESP_LOGE(TAG, "operation=validate result=no_memory");
        return false;
    }
    uint16_t crc = 0xFFFF;
    size_t remaining = parsed.len;
    while (remaining > 0) {
        const size_t n = remaining < kValidateChunk ? remaining : kValidateChunk;
        if (fread(chunk.get(), 1, n, file.get()) != n) {
            ESP_LOGW(TAG, "operation=validate result=read_failed");
            return false;
        }
        crc = Crc16(chunk.get(), n, crc);
        remaining -= n;
    }
    if (crc != parsed.crc) {
        ESP_LOGW(TAG, "operation=validate result=crc_mismatch header=0x%04x calc=0x%04x", parsed.crc, crc);
        return false;
    }
    ESP_LOGI(TAG, "package vid=0x%04x pid=0x%04x class=0x%04x mcu_ver=0x%04x len=%lu crc=0x%04x", parsed.vid,
             parsed.pid, parsed.device_class, parsed.mcu_ver, (unsigned long)parsed.len, parsed.crc);
    if (header != nullptr) {
        *header = parsed;
    }
    return true;
}

static const char* CmdName(uint8_t cmd) {
    switch (cmd) {
        case kCmdQuery: return "查询设备信息";
        case kCmdInfo: return "上报设备信息";
        case kCmdRequest: return "升级请求    ";
        case kCmdAccept: return "升级应答    ";
        case kCmdData: return "升级数据    ";
        case kCmdEnd: return "数据发送完成";
        case kCmdResult: return "整包校验结果";
        case kCmdReboot: return "通知重启    ";
        case kCmdPageCrc: return "分段CRC     ";
        case kCmdPageAck: return "分段CRC确认 ";
    }
    return "未知指令    ";
}

static void FormatHex(char* out, size_t capacity, const uint8_t* data, size_t size) {
    size_t pos = 0;
    out[0] = '\0';
    for (size_t i = 0; i < size && pos + 4 < capacity; ++i) {
        pos += snprintf(out + pos, capacity - pos, i == 0 ? "%02x" : " %02x", data[i]);
    }
}

/** @brief 一帧一行：方向、指令、seq、长度、原始字节；0x05 只打印帧头和地址 */
static void TraceFrame(bool tx, const uint8_t* frame, size_t total) {
    if (!kTrace || total < 4) {
        return;
    }
    const char* direction = tx ? "ESP32 --> 芯片" : "芯片 --> ESP32";
    const uint8_t cmd = frame[0];
    const unsigned len = Get16(frame + 2);
    char hex[kTraceHexMax * 3 + 1];
    if (cmd == kCmdData && total >= 8) {
        FormatHex(hex, sizeof(hex), frame, 8);
        ESP_LOGI(TAG_LINK, "%s | 0x%02x %s | seq=%3u len=%3u | addr=0x%06lx | %s ...", direction, cmd,
                 CmdName(cmd), frame[1], len, (unsigned long)Get32(frame + 4), hex);
        return;
    }
    FormatHex(hex, sizeof(hex), frame, total < kTraceHexMax ? total : kTraceHexMax);
    ESP_LOGI(TAG_LINK, "%s | 0x%02x %s | seq=%3u len=%3u | %s", direction, cmd, CmdName(cmd), frame[1], len, hex);
}

/** @brief 文本消息一行，回车换行显示为转义字符 */
static void TraceText(bool tx, const char* text, size_t size) {
    if (!kTrace) {
        return;
    }
    char shown[96];
    size_t pos = 0;
    for (size_t i = 0; i < size && pos + 3 < sizeof(shown); ++i) {
        const char c = text[i];
        if (c == '\r' || c == '\n') {
            shown[pos++] = '\\';
            shown[pos++] = c == '\r' ? 'r' : 'n';
        } else if (c >= 32 && c < 127) {
            shown[pos++] = c;
        } else {
            shown[pos++] = '.';
        }
    }
    shown[pos] = '\0';
    ESP_LOGI(TAG_LINK, "%s | 文本 | \"%s\"", tx ? "ESP32 --> 芯片" : "芯片 --> ESP32", shown);
}

/** @brief 按毫秒延时并向上取整到系统节拍，至少一个节拍 */
static void DelayAtLeastMs(int ms) {
    TickType_t ticks = (TickType_t(ms) + portTICK_PERIOD_MS - 1) / portTICK_PERIOD_MS;
    vTaskDelay(ticks > 0 ? ticks : 1);
}

static bool StartCapture() {
    if (s_rx == nullptr) {
        s_rx = xStreamBufferCreate(kRxBufferSize, 1);
        if (s_rx == nullptr) {
            return false;
        }
    }
    xStreamBufferReset(s_rx);
    s_discarded = 0;
    s_discard_log_len = 0;
    SimpleUart::getInstance().setRawSink([](const uint8_t* data, size_t size) {
        if (xStreamBufferSend(s_rx, data, size, 0) != size) {
            ESP_LOGW(TAG, "operation=receive result=overflow bytes=%u", unsigned(size));
        }
    });
    return true;
}

static int RemainingMs(int64_t deadline_us) {
    const int64_t left = deadline_us - esp_timer_get_time();
    return left > 0 ? int((left + 999) / 1000) : 0;
}

static bool ReadBytes(uint8_t* dst, size_t size, int64_t deadline_us) {
    size_t got = 0;
    while (got < size) {
        const int left = RemainingMs(deadline_us);
        if (left <= 0) {
            return false;
        }
        got += xStreamBufferReceive(s_rx, dst + got, size - got, pdMS_TO_TICKS(left));
    }
    return true;
}

static bool IsReplyCmd(uint8_t cmd) {
    return cmd == kCmdInfo || cmd == kCmdAccept || cmd == kCmdResult || cmd == kCmdPageCrc;
}

/** @brief 读取一帧芯片应答；头部不合法时逐字节滑动重新对齐 */
static bool ReadFrame(Frame& frame, int timeout_ms) {
    const int64_t deadline = esp_timer_get_time() + int64_t(timeout_ms) * 1000;
    uint8_t head[4];
    size_t have = 0;
    for (;;) {
        if (!ReadBytes(head + have, sizeof(head) - have, deadline)) {
            return false;
        }
        const uint16_t len = Get16(head + 2);
        if (IsReplyCmd(head[0]) && len <= kMaxReplyPayload) {
            frame.cmd = head[0];
            frame.seq = head[1];
            frame.len = len;
            break;
        }
        if (s_discard_log_len == 0) {
            ESP_LOGW(TAG_LINK, "收到无法识别的数据，重新对齐帧头");
        }
        if (s_discard_log_len < sizeof(s_discard_log)) {
            s_discard_log[s_discard_log_len++] = head[0];
        }
        memmove(head, head + 1, sizeof(head) - 1);
        have = sizeof(head) - 1;
        ++s_discarded;
    }
    if (!ReadBytes(frame.payload, frame.len, deadline)) {
        return false;
    }
    if (kTrace) {
        uint8_t raw[4 + kMaxReplyPayload];
        memcpy(raw, head, sizeof(head));
        memcpy(raw + sizeof(head), frame.payload, frame.len);
        TraceFrame(false, raw, sizeof(head) + frame.len);
    }
    return true;
}

static bool WaitReply(uint8_t cmd, Frame& frame, int timeout_ms) {
    const int64_t deadline = esp_timer_get_time() + int64_t(timeout_ms) * 1000;
    for (;;) {
        const int left = RemainingMs(deadline);
        if (left <= 0 || !ReadFrame(frame, left)) {
            return false;
        }
        if (frame.cmd == cmd) {
            return true;
        }
        ESP_LOGW(TAG, "operation=wait expected=0x%02x received=0x%02x", cmd, frame.cmd);
    }
}

static bool SendFrame(uint8_t cmd, uint8_t seq, const uint8_t* payload, size_t size) {
    if (size > sizeof(s_tx) - 4) {
        return false;
    }
    s_tx[0] = cmd;
    s_tx[1] = seq;
    Put16(s_tx + 2, uint16_t(size));
    if (size > 0) {
        memcpy(s_tx + 4, payload, size);
    }
    TraceFrame(true, s_tx, size + 4);
    return SimpleUart::getInstance().sendData(s_tx, size + 4);
}

/** @brief 发送 AT+OTA=1，等待芯片原样回显；回 AT ERROR 或超时即失败 */
static bool EnterOtaMode() {
    static constexpr char kEnterCommand[] = "AT+OTA=1\r\n";
    TraceText(true, kEnterCommand, sizeof(kEnterCommand) - 1);
    if (!SimpleUart::getInstance().sendString(kEnterCommand)) {
        return false;
    }
    const int64_t deadline = esp_timer_get_time() + int64_t(kEnterTimeoutMs) * 1000;
    std::string text;
    uint8_t chunk[32];
    while (RemainingMs(deadline) > 0) {
        const size_t n = xStreamBufferReceive(s_rx, chunk, sizeof(chunk), pdMS_TO_TICKS(RemainingMs(deadline)));
        if (n == 0) {
            continue;
        }
        text.append(reinterpret_cast<const char*>(chunk), n);
        if (text.find("AT+OTA=1") != std::string::npos) {
            TraceText(false, text.data(), text.size());
            ESP_LOGI(TAG_LINK, "已进入 OTA 模式");
            return true;
        }
        if (text.find("AT ERROR") != std::string::npos) {
            TraceText(false, text.data(), text.size());
            ESP_LOGW(TAG, "operation=enter result=at_error");
            return false;
        }
        if (text.size() > 256) {
            text.erase(0, text.size() - 16);
        }
    }
    if (!text.empty()) {
        TraceText(false, text.data(), text.size());
    }
    ESP_LOGW(TAG, "operation=enter result=timeout");
    return false;
}

/** @brief 打印失败现场；芯片未重启时再发 0x01，区分仍在 OTA 模式还是已无响应 */
static void DumpFailure(uint8_t& seq) {
    if (s_discarded > 0) {
        ESP_LOGW(TAG_LINK, "期间丢弃无法识别的数据 %u 字节", unsigned(s_discarded));
    }
    if (kTrace) {
        char hex[64 * 3 + 1];
        if (s_discard_log_len > 0) {
            FormatHex(hex, sizeof(hex), s_discard_log, s_discard_log_len);
            ESP_LOGW(TAG_LINK, "丢弃的前 %u 字节: %s", unsigned(s_discard_log_len), hex);
            TraceText(false, reinterpret_cast<const char*>(s_discard_log), s_discard_log_len);
        }
    }
    uint8_t pending[64];
    const size_t pending_len = xStreamBufferReceive(s_rx, pending, sizeof(pending), 0);
    if (pending_len > 0) {
        ESP_LOGW(TAG_LINK, "还有 %u 字节未处理", unsigned(pending_len));
    }
    Frame frame;
    const bool alive = SendFrame(kCmdQuery, seq++, nullptr, 0) && WaitReply(kCmdInfo, frame, kProbeTimeoutMs);
    ESP_LOGW(TAG_LINK, "芯片%s", alive ? "仍在 OTA 模式" : "无响应");
}

static bool QueryReady(uint8_t& seq) {
    Frame frame;
    for (int attempt = 0; attempt < kQueryAttempts; ++attempt) {
        if (!SendFrame(kCmdQuery, seq++, nullptr, 0)) {
            return false;
        }
        if (!WaitReply(kCmdInfo, frame, kReplyTimeoutMs) || frame.len < 15) {
            continue;
        }
        if (frame.payload[14] != 0) {
            ESP_LOGI(TAG_LINK, "芯片已就绪");
            return true;
        }
        ESP_LOGW(TAG_LINK, "芯片未就绪，稍后重试");
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return false;
}

struct AcceptInfo {
    uint32_t addr = 0;
    uint16_t size = 0;
    uint16_t delay_ms = 0;
    uint16_t page_check = 0;
};

static BtChipOtaError RequestUpgrade(const uint8_t* raw_header, uint8_t& seq, AcceptInfo& info) {
    uint8_t request[kRequestPayloadMax] = {};
    size_t request_size = kHeaderSize;
    if (kRequestWikiFormat) {
        memcpy(request, raw_header, kHeaderSize);
    } else {
        memcpy(request, kAppPartition, strlen(kAppPartition));
        memcpy(request + kPartitionNameSize, raw_header, kHeaderSize);
        request_size = kRequestPayloadMax;
    }
    Frame frame;
    bool replied = false;
    for (int attempt = 0; attempt < kRequestAttempts && !replied; ++attempt) {
        if (!SendFrame(kCmdRequest, seq++, request, request_size)) {
            return BtChipOtaError::Request;
        }
        replied = WaitReply(kCmdAccept, frame, kRequestTimeoutMs) && frame.len >= 15;
        if (!replied) {
            ESP_LOGW(TAG_LINK, "升级请求第 %d 次无应答", attempt + 1);
        }
    }
    if (!replied) {
        return BtChipOtaError::Request;
    }
    const uint8_t* p = frame.payload;
    info.addr = Get32(p + 1);
    info.size = Get16(p + 9);
    info.delay_ms = Get16(p + 11);
    info.page_check = Get16(p + 13);
    if (p[0] != 0) {
        ESP_LOGW(TAG_LINK, "芯片拒绝升级");
        return BtChipOtaError::Rejected;
    }
    ESP_LOGI(TAG_LINK, "芯片同意升级，开始发送数据");
    return BtChipOtaError::None;
}

static BtChipOtaError SendData(FILE* file, uint32_t file_size, const AcceptInfo& info, uint8_t& seq,
                               const std::function<void(int)>& progress) {
    uint32_t addr = (info.addr >= kHeaderSize && info.addr <= file_size) ? info.addr : kHeaderSize;
    const uint32_t size = (info.size == 0 || info.size > kMaxData) ? kMaxData : info.size;
    uint32_t page_start = addr;
    uint16_t page_crc = 0xFFFF;
    uint16_t frames = 0;
    int page_retries = 0;
    int last_percent = -1;
    Frame frame;
    while (addr < file_size) {
        const uint32_t n = (file_size - addr) < size ? (file_size - addr) : size;
        if (fseek(file, long(addr), SEEK_SET) != 0 || fread(s_data + 4, 1, n, file) != n) {
            return BtChipOtaError::File;
        }
        Put32(s_data, addr);
        // 芯片逐字节读取且接收缓冲小于一帧，须整帧发完并留出 Delay 间隔再发下一帧
        if (!SendFrame(kCmdData, seq++, s_data, n + 4) || !SimpleUart::getInstance().waitTxDone(kTxDoneTimeoutMs)) {
            return BtChipOtaError::Data;
        }
        DelayAtLeastMs(info.delay_ms);
        page_crc = Crc16(s_data + 4, n, page_crc);
        ++frames;
        addr += n;
        const int percent = int(uint64_t(addr) * 100 / file_size);
        if (percent != last_percent) {
            if (percent / 10 != last_percent / 10) {
                ESP_LOGI(TAG_LINK, "数据发送进度 %d%%", percent);
            }
            last_percent = percent;
            if (progress) {
                progress(percent);
            }
        }
        if (info.page_check == 0 || (frames < info.page_check && addr < file_size)) {
            continue;
        }
        const bool tail = frames < info.page_check;
        if (!WaitReply(kCmdPageCrc, frame, tail ? kTailPageTimeoutMs : kPageTimeoutMs) || frame.len < 2) {
            if (tail) {
                break;
            }
            ESP_LOGW(TAG_LINK, "分段校验无应答，地址 0x%06lx", (unsigned long)addr);
            return BtChipOtaError::PageCheck;
        }
        const uint16_t chip_crc = Get16(frame.payload);
        const uint8_t mismatch = chip_crc == page_crc ? 0 : 1;
        if (mismatch) {
            ESP_LOGW(TAG_LINK, "分段校验不一致，重发 0x%06lx 起的分段", (unsigned long)page_start);
        }
        if (!SendFrame(kCmdPageAck, frame.seq, &mismatch, 1) || !SimpleUart::getInstance().waitTxDone(kTxDoneTimeoutMs)) {
            return BtChipOtaError::Data;
        }
        DelayAtLeastMs(info.delay_ms);
        if (mismatch) {
            ESP_LOGW(TAG, "operation=page_check result=mismatch start=0x%lx chip=0x%04x local=0x%04x retry=%d",
                     (unsigned long)page_start, chip_crc, page_crc, page_retries + 1);
            if (++page_retries > kPageRetries) {
                return BtChipOtaError::PageCheck;
            }
            addr = page_start;
        } else {
            page_start = addr;
            page_retries = 0;
        }
        frames = 0;
        page_crc = 0xFFFF;
    }
    return BtChipOtaError::None;
}

static BtChipOtaError RunSteps(FILE* file, const uint8_t* raw_header, uint32_t file_size,
                               const std::function<void(int)>& progress, uint8_t& seq) {
    ESP_LOGI(TAG_LINK, "================ 蓝牙芯片 OTA 开始 ================");
    if (!EnterOtaMode()) {
        return BtChipOtaError::Enter;
    }
    if (!QueryReady(seq)) {
        return BtChipOtaError::Query;
    }
    AcceptInfo info;
    const BtChipOtaError request = RequestUpgrade(raw_header, seq, info);
    if (request != BtChipOtaError::None) {
        return request;
    }
    const BtChipOtaError data = SendData(file, file_size, info, seq, progress);
    if (data != BtChipOtaError::None) {
        return data;
    }
    Frame frame;
    if (!SendFrame(kCmdEnd, seq++, nullptr, 0) || !WaitReply(kCmdResult, frame, kVerifyTimeoutMs) || frame.len < 1) {
        return BtChipOtaError::Verify;
    }
    if (frame.payload[0] != 0) {
        ESP_LOGW(TAG_LINK, "整包校验失败");
        return BtChipOtaError::Verify;
    }
    ESP_LOGI(TAG_LINK, "整包校验通过，通知芯片重启");
    const uint8_t foreground = 0x00;
    SendFrame(kCmdReboot, seq++, &foreground, 1);
    vTaskDelay(pdMS_TO_TICKS(200));
    if (progress) {
        progress(100);
    }
    return BtChipOtaError::None;
}

BtChipOtaError BtChipOta_Run(const char* path, const std::function<void(int)>& progress) {
    FilePtr file = OpenFile(path);
    uint8_t raw[kHeaderSize];
    BtChipOtaHeader header;
    if (!file || !ReadHeader(file.get(), path, raw, &header)) {
        return BtChipOtaError::File;
    }
    const uint32_t file_size = header.len + kHeaderSize;

    auto& uart = SimpleUart::getInstance();
    std::unique_lock<std::recursive_timed_mutex> transaction(uart.commandMutex(), std::defer_lock);
    if (!uart.isInitialized() || !transaction.try_lock_for(std::chrono::seconds(5))) {
        ESP_LOGW(TAG, "operation=run result=uart_busy");
        return BtChipOtaError::Enter;
    }
    if (!StartCapture()) {
        return BtChipOtaError::Enter;
    }
    struct CaptureScope {
        ~CaptureScope() {
            SimpleUart::getInstance().setRawSink(nullptr);
        }
    } capture;

    uint8_t seq = 0;
    const BtChipOtaError error = RunSteps(file.get(), raw, file_size, progress, seq);
    if (error == BtChipOtaError::None) {
        ESP_LOGI(TAG_LINK, "================ 蓝牙芯片 OTA 成功 ================");
        return error;
    }
    DumpFailure(seq);
    ESP_LOGE(TAG_LINK, "================ 蓝牙芯片 OTA 失败：阶段=%s ================", BtChipOta_ErrorName(error));
    return error;
}

/** @brief 收集窗口期内芯片发来的字节，最多保留前 256 字节用于判断芯片状态 */
static std::string ReceiveFor(int window_ms) {
    const int64_t deadline = esp_timer_get_time() + int64_t(window_ms) * 1000;
    uint8_t chunk[48];
    std::string received;
    while (RemainingMs(deadline) > 0) {
        const size_t n = xStreamBufferReceive(s_rx, chunk, sizeof(chunk), pdMS_TO_TICKS(RemainingMs(deadline)));
        if (n == 0) {
            continue;
        }
        if (kTrace) {
            char hex[sizeof(chunk) * 3 + 1];
            FormatHex(hex, sizeof(hex), chunk, n);
            ESP_LOGI(TAG_LINK, "芯片 --> ESP32 | %u 字节 | %s", unsigned(n), hex);
        }
        if (received.size() < 256) {
            received.append(reinterpret_cast<const char*>(chunk), n);
        }
    }
    return received;
}

/** @brief 是否包含 0x02 上报设备信息帧头（02 xx 0f 00） */
static bool HasInfoFrame(const std::string& data) {
    for (size_t i = 0; i + 4 <= data.size(); ++i) {
        if (uint8_t(data[i]) == kCmdInfo && data[i + 2] == 0x0f && data[i + 3] == 0x00) {
            return true;
        }
    }
    return false;
}

bool BtChipOta_SendAbortReboot() {
    auto& uart = SimpleUart::getInstance();
    std::unique_lock<std::recursive_timed_mutex> transaction(uart.commandMutex(), std::defer_lock);
    if (!uart.isInitialized() || !transaction.try_lock_for(std::chrono::seconds(2))) {
        return false;
    }
    if (!StartCapture()) {
        return false;
    }
    struct CaptureScope {
        ~CaptureScope() {
            SimpleUart::getInstance().setRawSink(nullptr);
        }
    } capture;

    // ESP 若在发送 0x05 途中复位，芯片会一直等这一帧剩余字节（无超时）。补满一帧长度的 0x00：
    // 先填完半帧，多余的 0 是非法帧头，芯片逐字节丢弃，后续的 0x01/0x0B 能重新对齐。
    // 分包发送，避免超出芯片 514 字节的接收缓冲。
    static constexpr size_t kFillTotal = 4 + 4 + kMaxData;
    static constexpr size_t kFillChunk = 64;
    static constexpr int kAbortRounds = 2;
    static const uint8_t kZeros[kFillChunk] = {};
    for (int round = 1; round <= kAbortRounds; ++round) {
        ESP_LOGW(TAG_LINK, "AT 无应答，尝试中止芯片 OTA（第 %d/%d 轮）", round, kAbortRounds);
        for (size_t sent = 0; sent < kFillTotal; sent += kFillChunk) {
            const size_t n = kFillTotal - sent < kFillChunk ? kFillTotal - sent : kFillChunk;
            if (!uart.sendData(kZeros, n) || !uart.waitTxDone(kTxDoneTimeoutMs)) {
                return false;
            }
            DelayAtLeastMs(10);
        }
        ReceiveFor(300);
        // 仅用于日志：收到 0x02 说明帧已对齐且芯片仍在 OTA 模式
        if (!SendFrame(kCmdQuery, 0, nullptr, 0) || !uart.waitTxDone(kTxDoneTimeoutMs)) {
            return false;
        }
        ESP_LOGI(TAG_LINK, "%s", HasInfoFrame(ReceiveFor(1000)) ? "芯片仍在 OTA 模式，帧已对齐" : "芯片未回复查询");
        // 0x0B 载荷 0x01：中止式重启，不激活半包镜像，清掉续传标志后重启回当前正常固件
        const uint8_t abort_flag = 0x01;
        if (!SendFrame(kCmdReboot, 1, &abort_flag, 1) || !uart.waitTxDone(kTxDoneTimeoutMs)) {
            return false;
        }
        if (ReceiveFor(3000).find("SET MODE") != std::string::npos) {
            ESP_LOGI(TAG_LINK, "芯片已中止 OTA 并重启回正常模式");
            return true;
        }
        ESP_LOGW(TAG_LINK, "未收到芯片重启信息");
    }
    ESP_LOGW(TAG_LINK, "%d 轮中止均未确认芯片重启", kAbortRounds);
    return true;
}
