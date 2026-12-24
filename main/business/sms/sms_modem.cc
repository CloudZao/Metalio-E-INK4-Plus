#include <algorithm>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <vector>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "boards/common/board/dual_network_board.h"
#include "boards/common/board/nt26_board.h"
#include "business/network/network_settings.h"
#include "business/telephony/phone_call.h"
#include "infra/tasks/task_create.h"
#include "sms_codec.h"
#include "sms_modem.h"
#include "sms_store.h"
#include "sysmgmt/power/policy/power_policy.h"

static constexpr const char* kTag = "SmsModem";
static constexpr unsigned kStackBytes = 12288;
static constexpr uint32_t kAtShortMs = 3000;
static constexpr uint32_t kSendTimeoutMs = 60000;
static constexpr uint32_t kSyncTimeoutMs = 20000;

struct SmsSendRequest {
    std::string number;
    std::string body; // 已截断的 UCS2 载荷
    bool truncated = false; // 是否超出单条上限
};

static std::mutex s_mutex;
static SmsModemSnapshot s_snapshot;
static std::optional<SmsSendRequest> s_send;
static bool s_running = false;
static bool s_sync = false;
static bool s_notify = false;
static SmsSendResult s_last_sync = SmsSendResult::Ok;
static SmsIncomingUiNotify s_incoming_ui_notify = nullptr;

static bool StartWorkerLocked();

static Nt26Board* CellularBoard() {
    auto& board = Board::GetInstance();
    auto* dual = dynamic_cast<DualNetworkBoard*>(&board);
    return dynamic_cast<Nt26Board*>(dual ? &dual->GetCurrentBoard() : &board);
}

static bool AtRejected(const std::string& response) {
    return response.find("+CMS ERROR:") != std::string::npos ||
           response.find("+CME ERROR:") != std::string::npos ||
           response.find("\r\nERROR\r\n") != std::string::npos || response == "ERROR\r\n";
}

static int ParseAtErrorCode(const std::string& response) {
    for (const char* marker : {"+CMS ERROR:", "+CME ERROR:"}) {
        const size_t pos = response.find(marker);
        int code = -1;
        if (pos != std::string::npos && std::sscanf(response.c_str() + pos + 11, "%d", &code) == 1) {
            return code;
        }
    }
    return -1;
}

static bool RunAt(Nt26Board* board, const std::string& command, std::string& response,
                  const char* stage, uint32_t timeout_ms = kAtShortMs) {
    response.clear();
    const esp_err_t error = board->SendAtCommandCollectUntil(command, response, timeout_ms, "OK");
    const bool ok = error == ESP_OK && !AtRejected(response);
    static int64_t last_warning_us = -30000000;
    static const char* last_stage = nullptr;
    static esp_err_t last_error = ESP_OK;
    static int last_at_error = -1;
    const int64_t now = esp_timer_get_time();
    const int at_error = ParseAtErrorCode(response);
    if (!ok && (stage != last_stage || error != last_error || at_error != last_at_error ||
                now - last_warning_us >= 30000000)) {
        last_warning_us = now;
        last_stage = stage;
        last_error = error;
        last_at_error = at_error;
        ESP_LOGW(kTag, "operation=at stage=%s code=%d at_err=%d", stage, int(error), at_error);
    }
    ESP_LOGD(kTag, "operation=at stage=%s code=%d at_err=%d response_bytes=%u", stage,
             int(error), at_error, unsigned(response.size()));
    return ok;
}

struct SmsCharsetRestore {
    Nt26Board* board; // 模组由当前网络会话保护
    ~SmsCharsetRestore() {
        try {
            std::string response;
            if (!RunAt(board, "AT+CSCS=\"IRA\"", response, "restore_idle_charset")) {
                ESP_LOGE(kTag, "operation=restore_charset result=failed");
            }
        } catch (const std::bad_alloc&) {
            ESP_LOGE(kTag, "operation=restore_charset result=no_memory");
        }
    }
};

static bool PrepareSms(Nt26Board* board, std::string& response) {
    if (!RunAt(board, "AT+CMGF=1", response, "text_mode")) {
        return false;
    }
    if (!RunAt(board, "AT+CPMS=\"SM\",\"SM\",\"SM\"", response, "storage_sim") &&
        !RunAt(board, "AT+CPMS=\"ME\",\"ME\",\"ME\"", response, "storage_modem")) {
        return false;
    }
    return RunAt(board, "AT+CNMI=2,1,0,0,0", response, "incoming_indication");
}

static bool SendAttempt(Nt26Board* board, const std::string& command, const std::string* payload,
                        std::string& response, const char* stage) {
    bool ok;
    if (payload) {
        std::string data = *payload + '\x1A';
        response.clear();
        const esp_err_t error = board->SendAtCommandWithPayload(command, ">",
            reinterpret_cast<const uint8_t*>(data.data()), data.size(), response, kSendTimeoutMs, "OK");
        ok = error == ESP_OK && !AtRejected(response);
    } else {
        ok = RunAt(board, command, response, stage, kSendTimeoutMs);
    }
    const bool acknowledged = response.find("+CMGS:") != std::string::npos ||
                              response.find("\r\nOK\r\n") != std::string::npos || response == "OK\r\n";
    ESP_LOGD(kTag, "operation=send stage=%s result=%d at_err=%d", stage, ok && acknowledged,
             ParseAtErrorCode(response));
    return ok && acknowledged;
}

static SmsSendResult SendSms(Nt26Board* board, const SmsSendRequest& request, bool& truncated) {
    std::string response;
    if (!RunAt(board, "AT+CSCS=\"UCS2\"", response, "charset") ||
        !RunAt(board, "AT+CSMP=17,167,0,8", response, "ucs2_parameters")) {
        return SmsSendResult::Failed;
    }
    const std::string number = SmsUtf8ToUcs2Hex(request.number, 20);
    const std::string& body = request.body;
    truncated = request.truncated;
    std::string sent_text;
    if (!SmsDecodeUcs2(body, sent_text) || sent_text.empty()) {
        return SmsSendResult::EmptyText;
    }
    const char* stage = "ecsmssend_ucs2";
    bool sent = SendAttempt(board, "AT+ECSMSSEND=1,\"" + number + "\",,\"" + body + "\"",
                            nullptr, response, "ecsmssend_ucs2");
    // 仅对明确失败的发送尝试备用命令，超时无应答时不重发，避免重复计费。
    if (!sent && AtRejected(response)) {
        const bool ascii = std::all_of(sent_text.begin(), sent_text.end(), [](unsigned char c) {
            return c >= 0x20 && c < 0x7F && c != '"' && c != '\\';
        });
        if (ascii && RunAt(board, "AT+CSCS=\"IRA\"", response, "ira_charset") &&
            RunAt(board, "AT+CSMP=17,167,0,0", response, "ira_parameters")) {
            stage = "ecsmssend_ira";
            sent = SendAttempt(board, "AT+ECSMSSEND=1,\"" + request.number + "\",,\"" + sent_text + "\"",
                               nullptr, response, "ecsmssend_ira");
        }
        if (!sent && AtRejected(response) &&
            RunAt(board, "AT+CSCS=\"UCS2\"", response, "restore_charset") &&
            RunAt(board, "AT+CSMP=17,167,0,8", response, "restore_parameters")) {
            stage = "cmgs_ucs2";
            sent = SendAttempt(board, "AT+CMGS=\"" + number + "\"", &body, response, "cmgs_ucs2");
        }
    }
    if (!sent) {
        ESP_LOGE(kTag, "operation=send stage=%s at_err=%d response_bytes=%u", stage,
                 ParseAtErrorCode(response), unsigned(response.size()));
        return SmsSendResult::Failed;
    }
    SmsMessage message;
    message.direction = SmsDirection::Outgoing;
    message.number = request.number;
    message.text = std::move(sent_text);
    message.time_epoch = std::time(nullptr);
    if (!SmsStoreAppend(message)) {
        return SmsSendResult::StoreFailed;
    }
    return SmsSendResult::Ok;
}

static SmsSendResult SyncInbox(Nt26Board* board, bool notify) {
    std::string response;
    if (!RunAt(board, "AT+CSCS=\"IRA\"", response, "list_charset") ||
        !RunAt(board, "AT+CMGL=\"ALL\"", response, "list", kSyncTimeoutMs)) {
        return SmsSendResult::Failed;
    }
    std::string item;
    // 列表只取索引，再以明确的 UCS2 编码读取，避免将纯数字正文误判为十六进制。
    if (!RunAt(board, "AT+CSCS=\"UCS2\"", item, "read_charset")) {
        return SmsSendResult::Failed;
    }
    size_t pos = 0;
    bool ok = true;
    unsigned bad_header = 0, bad_fields = 0, bad_number = 0, bad_text = 0;
    SmsMessage latest;
    while ((pos = response.find("+CMGL:", pos)) != std::string::npos) {
        const size_t header_end = response.find('\n', pos);
        if (header_end == std::string::npos) {
            ok = false;
            ++bad_header;
            break;
        }
        int index = -1;
        if (std::sscanf(response.c_str() + pos, "+CMGL: %d,", &index) != 1 || index < 0) {
            ok = false;
            ++bad_header;
            pos = header_end + 1;
            continue;
        }
        const bool unread = response.find("\"REC UNREAD\"", pos) < header_end;
        const bool incoming = unread || response.find("\"REC READ\"", pos) < header_end;
        pos = header_end + 1;
        if (!incoming) {
            continue;
        }
        if (!RunAt(board, "AT+CMGR=" + std::to_string(index), item, "read")) {
            ok = false;
            continue;
        }
        const size_t header_start = item.find("+CMGR:");
        const size_t item_header_end = item.find('\n', header_start);
        if (header_start == std::string::npos || item_header_end == std::string::npos) {
            ok = false;
            ++bad_header;
            continue;
        }
        const std::string header = item.substr(header_start, item_header_end - header_start);
        std::vector<std::string> fields;
        size_t quote = 0;
        while ((quote = header.find('"', quote)) != std::string::npos) {
            const size_t end = header.find('"', quote + 1);
            if (end == std::string::npos) {
                break;
            }
            fields.push_back(header.substr(quote + 1, end - quote - 1));
            quote = end + 1;
        }
        const size_t body_start = item.find_first_not_of("\r\n", item_header_end + 1);
        const size_t body_end = item.find('\n', body_start);
        // alpha 字段可省略；必须保留状态、号码和时间三个带引号字段。
        if (body_start == std::string::npos || body_end == std::string::npos || fields.size() < 3) {
            ok = false;
            ++bad_fields;
            continue;
        }
        std::string hex = item.substr(body_start, body_end - body_start);
        if (!hex.empty() && hex.back() == '\r') {
            hex.pop_back();
        }
        if (hex.size() >= 2 && hex.front() == '"' && hex.back() == '"') {
            hex = hex.substr(1, hex.size() - 2);
        }
        SmsMessage message;
        SmsDecodeUcs2(fields[1], message.number);
        if (!PhoneNumberValid(message.number.c_str()) && PhoneNumberValid(fields[1].c_str())) {
            message.number = fields[1];
        }
        if (message.number.empty()) {
            ok = false;
            ++bad_number;
            continue;
        }
        if (!SmsDecodeUcs2(hex, message.text) || message.text.empty()) {
            ok = false;
            ++bad_text;
            continue;
        }
        message.read = !unread;
        message.receipt = std::to_string(index) + ":" + fields.back();
        message.time_epoch = std::time(nullptr);
        if (!SmsStoreAppend(message)) {
            ok = false;
            continue;
        }
        if (notify && !message.read) {
            latest = message;
        }
        std::string deleted;
        if (!RunAt(board, "AT+CMGD=" + std::to_string(index), deleted, "delete")) {
            ok = false;
        }
    }
    static int64_t last_parse_warning = -30000000;
    const int64_t now = esp_timer_get_time();
    const unsigned invalid = bad_header + bad_fields + bad_number + bad_text;
    if (invalid && now - last_parse_warning >= 30000000) {
        last_parse_warning = now;
        ESP_LOGE(kTag, "operation=sync stage=parse invalid=%u header=%u fields=%u number=%u text=%u response_bytes=%u",
                 invalid, bad_header, bad_fields, bad_number, bad_text, unsigned(response.size()));
    }
    SmsIncomingUiNotify callback;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        callback = s_incoming_ui_notify;
    }
    if (!latest.number.empty() && callback) {
        callback(latest.number.c_str(), latest.text.c_str());
    }
    return ok ? SmsSendResult::Ok : SmsSendResult::Failed;
}

static SmsSendResult RunJob(const std::optional<SmsSendRequest>& send, bool notify, bool& truncated) {
    PowerNeedHold awake(PowerNeed::StandbyInhibit);
    if (NetworkSettingsCurrentType() != NetworkType::CELLULAR) {
        return SmsSendResult::NeedCellular;
    }
    Nt26Board* board = CellularBoard();
    if (!board || !board->IsUserEnabled()) {
        return SmsSendResult::CellularOff;
    }
    if (PhoneCallGetSnapshot().phase != PhoneCallPhase::Idle) {
        return SmsSendResult::ModemBusy;
    }
    NetworkModemSession session;
    if (!session) {
        return SmsSendResult::ModemBusy;
    }
    std::string response;
    if (!RunAt(board, "AT+CPIN?", response, "sim") || response.find("READY") == std::string::npos) {
        return SmsSendResult::SimNotReady;
    }
    SmsCharsetRestore restore{board};
    if (!PrepareSms(board, response)) {
        return SmsSendResult::Failed;
    }
    return send ? SendSms(board, *send, truncated) : SyncInbox(board, notify);
}

static void ModemWorker(void*) {
    while (true) {
        std::optional<SmsSendRequest> send;
        bool notify = false;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (!s_send && !s_sync) {
                s_running = false;
                break;
            }
            send = std::move(s_send);
            s_send.reset();
            if (!send) {
                s_sync = false;
                notify = s_notify;
                s_notify = false;
            }
            s_snapshot.phase = send ? SmsModemPhase::Sending : SmsModemPhase::Syncing;
        }
        SmsSendResult result;
        bool truncated = false;
        try {
            result = RunJob(send, notify, truncated);
        } catch (const std::bad_alloc&) {
            ESP_LOGE(kTag, "operation=worker result=no_memory");
            result = SmsSendResult::StartFailed;
        }
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (!send && result != s_last_sync) {
                ESP_LOGD(kTag, "operation=sync result=%u", unsigned(result));
                s_last_sync = result;
            }
            if (send) {
                if (result == SmsSendResult::Ok) {
                    ESP_LOGI(kTag, "operation=send result=ok truncated=%d", truncated);
                }
                s_snapshot.last_send = result;
                s_snapshot.truncated = truncated;
                ++s_snapshot.sequence;
            }
            s_snapshot.phase = SmsModemPhase::Idle;
        }
    }
    vTaskDelete(nullptr);
}

static bool StartWorkerLocked() {
    if (s_running) {
        return true;
    }
    s_running = true;
    if (FirmwareCreateTask(ModemWorker, "sms_modem", kStackBytes, nullptr, 5, nullptr, tskNO_AFFINITY, 0) == pdPASS) {
        return true;
    }
    s_running = false;
    s_send.reset();
    s_sync = false;
    s_notify = false;
    ESP_LOGE(kTag, "operation=start stage=create_task result=no_memory");
    return false;
}

static void OnSmsIndication(const std::string&) {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_sync = true;
    s_notify = true;
    StartWorkerLocked();
}

void SmsModemInit() {
    if (auto* board = CellularBoard()) {
        board->SetSmsUrcCallback(OnSmsIndication);
    }
}

SmsSendResult SmsModemSend(const std::string& number, const std::string& text, uint32_t& completion) try {
    if (!PhoneNumberValid(number.c_str())) {
        return SmsSendResult::InvalidNumber;
    }
    if (text.empty()) {
        return SmsSendResult::EmptyText;
    }
    SmsSendRequest request;
    request.number = number;
    request.body = SmsUtf8ToUcs2Hex(text, kSmsMaxTextChars, &request.truncated);
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_send) {
        return SmsSendResult::ModemBusy;
    }
    completion = s_snapshot.sequence + (s_snapshot.phase == SmsModemPhase::Sending ? 2 : 1);
    s_send = std::move(request);
    return StartWorkerLocked() ? SmsSendResult::Ok : SmsSendResult::StartFailed;
} catch (const std::bad_alloc&) {
    ESP_LOGE(kTag, "operation=queue_send result=no_memory");
    return SmsSendResult::StartFailed;
}

bool SmsModemRequestSync() {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_sync = true;
    return StartWorkerLocked();
}

SmsModemSnapshot SmsModemGetSnapshot() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_snapshot;
}

void SmsSetIncomingUiNotify(SmsIncomingUiNotify callback) {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_incoming_ui_notify = callback;
}
