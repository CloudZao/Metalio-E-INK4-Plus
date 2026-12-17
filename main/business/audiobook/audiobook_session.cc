#include <algorithm>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <string_view>
#include <vector>
#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "audiobook_session.h"
#include "audiobook_prefs.h"
#include "audiobook_voices.h"
#include "boards/common/board/board.h"
#include "infra/audio/audio_stream_packet.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/network/http/api_http.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"
#include "web_socket.h"

static constexpr const char* TAG = "AudiobookSession";
static constexpr int kSampleRate = 16000;
static constexpr int kFrameDurationMs = 60;
static constexpr int64_t kReceiveTimeoutUs = 15000000; // 合成消息的最长空闲间隔
static constexpr size_t kPrefillPackets = 64; // 起播缓冲约 3.8 秒，短句等合成结束
static constexpr size_t kMaxBufferedBytes = 512 * 1024; // 网络回调积压上限

struct AudiobookTextSegment {
    size_t offset;
    std::string text;
};

struct AudiobookReceiveState {
    std::mutex mutex;
    bool started = false;
    bool completed = false;
    bool disconnected = false;
    const char* error = nullptr;
    std::string request_id;
    int64_t received_at = 0;
    size_t buffered_bytes = 0;
    std::deque<std::vector<uint8_t>> packets;
};

static std::mutex s_mutex;
static std::atomic<uint32_t> s_generation{0};
static std::atomic<unsigned> s_jobs{0};
static std::atomic<AudiobookSessionState> s_state{AudiobookSessionState::Idle};
static const char* s_last_error = ""; // 仅引用本模块的静态错误类别
static std::shared_ptr<AudioPlaybackContext> s_playback;
static std::string s_cursor_page;
static size_t s_cursor_offset = 0;
static bool s_preserve_cursor = false;

static void SetSessionState(AudiobookSessionState state, uint32_t generation) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (generation == s_generation.load()) {
        s_state.store(state);
    }
}

static void SetSessionError(const char* reason, uint32_t generation, int code = 0) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (generation == s_generation.load()) {
        s_last_error = reason;
        s_state.store(AudiobookSessionState::Error);
        ESP_LOGE(TAG, "operation=listen result=failed reason=%s code=%d", reason, code);
    }
}

static std::vector<AudiobookTextSegment> SplitSentences(const std::string& text) {
    std::vector<AudiobookTextSegment> result;
    size_t begin = 0;
    size_t chars = 0;
    for (size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i]);
        const size_t n = std::min<size_t>(c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4, text.size() - i);
        const std::string_view ch(text.data() + i, n);
        const bool end = ch == "。" || ch == "！" || ch == "？" || ch == "；" || ch == "!" || ch == "?" ||
                         ch == ";" || ch == "\n";
        i += n;
        ++chars;
        if (end || chars >= kAudiobookMaxTextChars || i == text.size()) {
            if (text.find_first_not_of(" \t\r\n", begin) < i) {
                result.push_back({begin, text.substr(begin, i - begin)});
            }
            begin = i;
            chars = 0;
        }
    }
    return result;
}

static void ReceiveAudio(const std::shared_ptr<AudiobookReceiveState>& state, const char* data, size_t size,
                         bool binary) {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->error || state->disconnected) {
        return;
    }
    if (binary) {
        if (!state->started || state->completed || size == 0 || size > kMaxAudioPayloadBytes) {
            state->error = "invalid audio packet";
        } else if (size > kMaxBufferedBytes - state->buffered_bytes) {
            state->error = "audio buffer full";
        } else {
            try {
                state->packets.emplace_back(reinterpret_cast<const uint8_t*>(data),
                                            reinterpret_cast<const uint8_t*>(data) + size);
                state->buffered_bytes += size;
                state->received_at = esp_timer_get_time();
            } catch (const std::bad_alloc&) {
                state->error = "audio buffer allocation failed";
            }
        }
        return;
    }
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(cJSON_ParseWithLength(data, size), cJSON_Delete);
    const auto* type = cJSON_GetObjectItemCaseSensitive(json.get(), "type");
    const auto* id = cJSON_GetObjectItemCaseSensitive(json.get(), "requestId");
    if (!cJSON_IsString(type) || !type->valuestring) {
        state->error = "invalid synthesis message";
        return;
    }
    if (cJSON_IsString(id) && id->valuestring && state->request_id != id->valuestring) {
        return;
    }
    if (std::strcmp(type->valuestring, "started") == 0) {
        const auto* format = cJSON_GetObjectItemCaseSensitive(json.get(), "format");
        const auto* rate = cJSON_GetObjectItemCaseSensitive(json.get(), "sampleRate");
        const auto* frame = cJSON_GetObjectItemCaseSensitive(json.get(), "frameDurationMs");
        const auto* channels = cJSON_GetObjectItemCaseSensitive(json.get(), "channels");
        if ((format && (!cJSON_IsString(format) || std::strcmp(format->valuestring, "opus") != 0)) ||
            (rate && (!cJSON_IsNumber(rate) || rate->valueint != kSampleRate)) ||
            (frame && (!cJSON_IsNumber(frame) || frame->valueint != kFrameDurationMs)) ||
            (channels && (!cJSON_IsNumber(channels) || channels->valueint != 1))) {
            state->error = "unsupported audio format";
        } else {
            state->started = true;
            state->received_at = esp_timer_get_time();
        }
    } else if (std::strcmp(type->valuestring, "completed") == 0) {
        state->completed = true;
    } else if (std::strcmp(type->valuestring, "error") == 0 ||
               std::strcmp(type->valuestring, "cancelled") == 0) {
        // 上游自由文本可能含正文或凭据，只保留本地错误类别。
        state->error = "synthesis rejected";
    }
}

static bool SynthesizeSegment(WebSocket& socket, AudiobookReceiveState& state, const AudiobookTextSegment& segment,
                              uint32_t sequence, const std::shared_ptr<AudioPlaybackContext>& playback,
                              const std::function<bool()>& wanted, uint32_t generation, uint32_t& packet_count) {
    const auto request_id = std::to_string(sequence);
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.started = state.completed = false;
        state.request_id = request_id;
        state.received_at = esp_timer_get_time();
    }
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(cJSON_CreateObject(), cJSON_Delete);
    const auto voice = AudiobookPrefsVoiceSnapshot();
    if (!json || !cJSON_AddStringToObject(json.get(), "type", "synthesize") ||
        !cJSON_AddStringToObject(json.get(), "requestId", request_id.c_str()) ||
        !cJSON_AddStringToObject(json.get(), "text", segment.text.c_str()) ||
        !cJSON_AddStringToObject(json.get(), "per", voice.c_str()) ||
        !cJSON_AddNumberToObject(json.get(), "spd", AudiobookPrefsSpeed())) {
        SetSessionError("request allocation failed", generation);
        return false;
    }
    std::unique_ptr<char, decltype(&cJSON_free)> payload(cJSON_PrintUnformatted(json.get()), cJSON_free);
    socket.SetRequestDeadline(esp_timer_get_time() + kReceiveTimeoutUs);
    if (!payload || !socket.Send(payload.get())) {
        SetSessionError(payload ? "synthesis send failed" : "request allocation failed", generation,
                        socket.GetLastError());
        return false;
    }
    bool primed = false;
    bool first_packet = true;
    while (wanted()) {
        if (playback->failed.load()) {
            SetSessionError("audio playback failed", generation);
            return false;
        }
        std::vector<uint8_t> audio;
        const char* error = nullptr;
        bool done = false;
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            error = state.error;
            if (!error && state.disconnected) {
                error = "disconnected";
            }
            if (!error && !state.completed && esp_timer_get_time() - state.received_at >= kReceiveTimeoutUs) {
                error = "synthesize timeout";
            }
            primed = primed || state.packets.size() >= kPrefillPackets || state.completed;
            if (!error && primed && !state.packets.empty()) {
                audio = std::move(state.packets.front());
                state.packets.pop_front();
                state.buffered_bytes -= audio.size();
            }
            done = state.completed && state.packets.empty() && audio.empty();
        }
        if (error) {
            SetSessionError(error, generation);
            return false;
        }
        if (done) {
            if (first_packet) {
                SetSessionError("empty synthesis audio", generation);
                return false;
            }
            return true;
        }
        if (audio.empty()) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        auto packet = std::make_unique<AudioStreamPacket>();
        packet->sample_rate = kSampleRate;
        packet->frame_duration = kFrameDurationMs;
        packet->playback = playback;
        packet->text_offset = segment.offset;
        packet->reset_decoder = first_packet;
        packet->payload = std::move(audio);
        if (!AudioRuntime::GetInstance().Service().PushPacketToDecodeQueue(std::move(packet), true)) {
            if (wanted()) {
                SetSessionError("audio enqueue failed", generation);
            }
            return false;
        }
        first_packet = false;
        ++packet_count;
    }
    return false;
}

static bool WaitPlaybackDrain(uint32_t packets, const std::shared_ptr<AudioPlaybackContext>& playback,
                              const std::function<bool()>& wanted, uint32_t generation) {
    const int64_t deadline = esp_timer_get_time() + static_cast<int64_t>(packets) * kFrameDurationMs * 1000 + 15000000;
    while (wanted()) {
        if (playback->failed.load() || esp_timer_get_time() >= deadline) {
            SetSessionError("audio playback failed or timed out", generation);
            return false;
        }
        if (playback->played_packets.load() >= packets) {
            // 等待 DMA 尾帧输出，期间仍响应取消。
            for (int i = 0; i < 10; ++i) {
                if (!wanted()) {
                    return false;
                }
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

static void RunSession(uint32_t generation, const std::function<std::string()>& get_page_text,
                       const std::function<bool()>& request_next_page, const std::function<bool()>& wait_page_ready,
                       const std::function<bool()>& wanted) {
    PowerNeedHold hold(PowerNeed::AudioSession);
    if (!Board::GetInstance().EnsureNetworkReady()) {
        SetSessionError("network not ready", generation);
        return;
    }
    if (!wanted()) {
        return;
    }
    if (!AudioRuntime::GetInstance().Acquire(AudioClient::Audiobook, wanted)) {
        if (wanted()) {
            SetSessionError("audio unavailable", generation);
        }
        return;
    }
    struct ReleaseAudio {
        ~ReleaseAudio() { AudioRuntime::GetInstance().Release(AudioClient::Audiobook); }
    } release_audio;
    auto playback = std::make_shared<AudioPlaybackContext>();
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_playback = playback;
        playback->active.store(wanted());
    }
    std::unique_ptr<WebSocket> socket;
    struct CancelPlayback {
        std::shared_ptr<AudioPlaybackContext> playback;
        ~CancelPlayback() {
            playback->active.store(false);
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_playback == playback) {
                s_playback.reset();
            }
        }
    } cancel_playback{playback};
    PowerNeedHold playback_power(PowerNeed::LocalPlayback);
    auto network = Board::GetInstance().GetNetwork();
    socket = network ? network->CreateWebSocket(6) : nullptr;
    if (!socket) {
        SetSessionError("ws create failed", generation);
        return;
    }
    auto state = std::make_shared<AudiobookReceiveState>();
    socket->SetReceiveBufferSize(8192);
    socket->SetHeader("Device-Id", ApiDeviceId().c_str());
    socket->OnData([state](const char* data, size_t size, bool binary) { ReceiveAudio(state, data, size, binary); });
    socket->OnDisconnected([state]() {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->disconnected = true;
    });
    socket->OnError([state](int) {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->error = "transport error";
    });
    socket->SetRequestDeadline(esp_timer_get_time() + kReceiveTimeoutUs);
    if (!kApiAudiobookWsUrl[0]) {
        SetSessionError("ws endpoint unavailable", generation);
        return;
    }
    if (!socket->Connect(kApiAudiobookWsUrl)) {
        SetSessionError("ws connect failed", generation, socket->GetLastError());
        return;
    }
    ESP_LOGI(TAG, "operation=listen result=started");
    uint32_t sequence = 0;
    while (wanted()) {
        SetSessionState(AudiobookSessionState::Playing, generation);
        const std::string page_text = get_page_text();
        const auto segments = SplitSentences(page_text);
        size_t resume_offset = 0;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_preserve_cursor && s_cursor_page == page_text) {
                resume_offset = s_cursor_offset;
            }
            s_cursor_page = page_text;
            s_preserve_cursor = false;
        }
        playback->text_offset.store(resume_offset);
        playback->played_packets.store(0);
        uint32_t packet_count = 0;
        for (const auto& segment : segments) {
            if (segment.offset >= resume_offset &&
                !SynthesizeSegment(*socket, *state, segment, ++sequence, playback, wanted, generation, packet_count)) {
                return;
            }
        }
        if (!WaitPlaybackDrain(packet_count, playback, wanted, generation) || !wanted()) {
            return;
        }
        SetSessionState(AudiobookSessionState::TurningPage, generation);
        if (!request_next_page() || !wait_page_ready()) {
            return;
        }
    }
}

std::string AudiobookCollectPageText(const Page* page) {
    if (!page) {
        return {};
    }
    std::string text;
    for (const auto& item : page->items) {
        if (item.kind == ContentKind::kText) {
            text.append(item.text);
        }
    }
    const auto begin = text.find_first_not_of(" \t\r\n");
    return begin == std::string::npos ? std::string() :
        text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

bool AudiobookSessionIsActive() {
    const auto state = s_state.load();
    return state != AudiobookSessionState::Idle && state != AudiobookSessionState::Error;
}

AudiobookSessionState AudiobookSessionGetState() { return s_state.load(); }

const char* AudiobookSessionLastError() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_last_error;
}

bool AudiobookSessionWantsResume() { return s_state.load() == AudiobookSessionState::TurningPage; }

bool AudiobookSessionSettled() { return s_jobs.load() == 0; }

void AudiobookSessionPreservePosition() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_preserve_cursor && s_playback) {
        s_cursor_offset = s_playback->text_offset.load();
    }
    s_preserve_cursor = true;
}

void AudiobookSessionForgetPosition() {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_preserve_cursor = false;
    s_cursor_offset = 0;
    s_cursor_page.clear();
}

void AudiobookSessionStop() {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_generation.fetch_add(1);
    if (s_playback) {
        s_playback->active.store(false);
    }
    s_state.store(AudiobookSessionState::Idle);
}

bool AudiobookSessionStart(std::function<std::string()> get_page_text, std::function<bool()> request_next_page,
                           std::function<bool()> wait_page_ready, std::function<bool()> still_wanted) try {
    if (!AudiobookSessionSettled() || !AudiobookPrefsEnabled()) {
        return false;
    }
    const uint32_t generation = s_generation.fetch_add(1) + 1;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_last_error = "";
    }
    s_state.store(AudiobookSessionState::Connecting);
    auto wanted = [generation, still_wanted]() {
        return generation == s_generation.load() && still_wanted();
    };
    s_jobs.fetch_add(1);
    struct PendingSession {
        bool submitted = false;
        ~PendingSession() {
            if (!submitted) {
                s_jobs.fetch_sub(1);
            }
        }
    } pending;
    if (!TaskExecutor::Schedule([generation, get_page_text = std::move(get_page_text),
                                 request_next_page = std::move(request_next_page),
                                 wait_page_ready = std::move(wait_page_ready), wanted]() {
            try {
                if (wanted()) {
                    RunSession(generation, get_page_text, request_next_page, wait_page_ready, wanted);
                }
            } catch (...) {
                SetSessionError("session exception", generation);
            }
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                if (generation == s_generation.load()) {
                    if (s_state.load() != AudiobookSessionState::Error) {
                        s_state.store(AudiobookSessionState::Idle);
                    }
                }
            }
            ESP_LOGI(TAG, "operation=listen result=finished");
            s_jobs.fetch_sub(1);
        })) {
        SetSessionError("schedule failed", generation);
        return false;
    }
    pending.submitted = true;
    return true;
} catch (const std::bad_alloc&) {
    SetSessionError("session allocation failed", s_generation.load());
    return false;
}
