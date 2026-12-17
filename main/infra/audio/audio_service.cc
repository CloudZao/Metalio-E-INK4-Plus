#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <new>
#include <utility>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include "infra/tasks/task_create.h"
#include "processors/pcm_audio_processor.h"
#include "audio_service.h"

#define TAG "AudioService"

static void RecordAudioWorkerFailure(const char* worker, const char* result, uint32_t& count) {
    ++count;
    if (count == 1 || count % 64 == 0) {
        ESP_LOGE(TAG, "operation=audio_worker worker=%s result=%s discarded=%lu", worker, result,
                 static_cast<unsigned long>(count));
    }
}

AudioService::AudioService() = default;

AudioService::~AudioService() {
    if (!service_stopped_) {
        Stop();
    }
    if (opus_codec_stack_ != nullptr) {
        heap_caps_free(opus_codec_stack_);
        opus_codec_stack_ = nullptr;
    }
    if (opus_codec_tcb_ != nullptr) {
        heap_caps_free(opus_codec_tcb_);
        opus_codec_tcb_ = nullptr;
    }
    if (audio_power_timer_ != nullptr) {
        esp_timer_delete(audio_power_timer_);
        audio_power_timer_ = nullptr;
    }
    if (event_group_ != nullptr) {
        vEventGroupDelete(event_group_);
        event_group_ = nullptr;
    }
}

bool AudioService::Initialize(AudioCodec* codec) try {
    if (codec == nullptr) {
        ESP_LOGE(TAG, "operation=initialize stage=codec result=unavailable");
        return false;
    }
    if (audio_power_timer_ != nullptr) {
        if (codec_ != codec) {
            ESP_LOGE(TAG, "operation=initialize result=codec_changed");
            return false;
        }
        return true;
    }
    if (event_group_ == nullptr) {
        event_group_ = xEventGroupCreate();
        if (event_group_ == nullptr) {
            ESP_LOGE(TAG, "operation=initialize stage=event_group result=no_memory");
            return false;
        }
    }

    /* Setup the audio codec */
    auto decoder = std::make_unique<OpusDecoderWrapper>(codec->output_sample_rate(), 1, kOpusFrameDurationMs);
    auto encoder = std::make_unique<OpusEncoderWrapper>(16000, 1, kOpusFrameDurationMs);
    encoder->SetComplexity(0);

    if (codec->input_sample_rate() != 16000) {
        input_resampler_.Configure(codec->input_sample_rate(), 16000);
        reference_resampler_.Configure(codec->input_sample_rate(), 16000);
    }

    auto processor = std::make_unique<PcmAudioProcessor>();

    processor->OnOutput([this](std::vector<int16_t>&& data) {
        PushTaskToEncodeQueue(kAudioTaskTypeEncodeToSendQueue, std::move(data));
    });

    esp_timer_create_args_t audio_power_timer_args = {
        .callback =
            [](void* arg) {
                AudioService* audio_service = (AudioService*)arg;
                audio_service->CheckAndUpdateAudioPowerState();
            },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "audio_power_timer",
        .skip_unhandled_events = true,
    };
    const auto result = esp_timer_create(&audio_power_timer_args, &audio_power_timer_);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "operation=initialize stage=power_timer code=%d", static_cast<int>(result));
        return false;
    }
    codec_ = codec;
    opus_decoder_ = std::move(decoder);
    opus_encoder_ = std::move(encoder);
    audio_processor_ = std::move(processor);
    return true;
} catch (const std::bad_alloc&) {
    opus_decoder_.reset();
    opus_encoder_.reset();
    audio_processor_.reset();
    codec_ = nullptr;
    ESP_LOGE(TAG, "operation=initialize stage=processing result=no_memory");
    return false;
}

void AudioService::Start() {
    if (!service_stopped_) {
        ESP_LOGW(TAG, "Start ignored: already running");
        return;
    }
    if (codec_ == nullptr || event_group_ == nullptr || audio_power_timer_ == nullptr) {
        ESP_LOGE(TAG, "Start failed: codec not initialized");
        return;
    }

    if (!codec_started_ || !codec_->HardwareReady()) {
        codec_->Start();
        codec_started_ = codec_->HardwareReady();
    }
    if (!codec_->HardwareReady()) {
        ESP_LOGE(TAG, "Audio start deferred: I2S resources unavailable");
        return;
    }
    xEventGroupClearBits(event_group_, AS_EVENT_INPUT_EXITED | AS_EVENT_OUTPUT_EXITED | AS_EVENT_OPUS_EXITED);
    service_stopped_ = false;
    xEventGroupClearBits(event_group_, AS_EVENT_AUDIO_TESTING_RUNNING | AS_EVENT_VOICE_CAPTURE_RUNNING);

    const auto timer_result = esp_timer_start_periodic(audio_power_timer_, 1000000);
    if (timer_result != ESP_OK) {
        ESP_LOGE(TAG, "operation=start stage=power_timer code=%d", static_cast<int>(timer_result));
        Stop();
        return;
    }

    // 栈放 SPIRAM：内部 DRAM 碎片时 xTaskCreate 易失败；TCB 仍在内部
    constexpr UBaseType_t kStackCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    // 与刷新调度同级，避免语音包长时间待解码；屏幕扫描供数仍保留更高优先级。
    constexpr UBaseType_t kOutputPriority = configMAX_PRIORITIES - 2;
    constexpr UBaseType_t kCodecPriority = configMAX_PRIORITIES - 2;

    /* Start the audio input task */
    BaseType_t ok_in = FirmwareCreateTask(
        [](void* arg) {
            AudioService* audio_service = (AudioService*)arg;
            audio_service->AudioInputTask();
            audio_service->ParkStoppedTask(AS_EVENT_INPUT_EXITED);
        },
        "audio_input", 2048 * 2, this, 8, &audio_input_task_handle_, tskNO_AFFINITY, kStackCaps);
    if (ok_in != pdPASS) {
        ESP_LOGE(TAG, "Failed to create audio_input");
        audio_input_task_handle_ = nullptr;
        Stop();
        return;
    }

    /* Start the audio output task */
    BaseType_t ok_out = FirmwareCreateTask(
        [](void* arg) {
            AudioService* audio_service = (AudioService*)arg;
            audio_service->AudioOutputTask();
            audio_service->ParkStoppedTask(AS_EVENT_OUTPUT_EXITED);
        },
        "audio_output", 2048, this, kOutputPriority, &audio_output_task_handle_, tskNO_AFFINITY, kStackCaps);
    if (ok_out != pdPASS) {
        ESP_LOGE(TAG, "Failed to create audio_output");
        audio_output_task_handle_ = nullptr;
        Stop();
        xEventGroupSetBits(event_group_, AS_EVENT_AUDIO_TESTING_RUNNING | AS_EVENT_VOICE_CAPTURE_RUNNING);
        return;
    }

    // 编解码任务栈使用 PSRAM，任务控制块保留在内部 RAM。
    if (opus_codec_stack_ == nullptr) {
        opus_codec_stack_ = static_cast<StackType_t*>(
            heap_caps_malloc(kOpusCodecStackWords * sizeof(StackType_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (opus_codec_tcb_ == nullptr) {
        opus_codec_tcb_ =
            static_cast<StaticTask_t*>(heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (opus_codec_stack_ == nullptr || opus_codec_tcb_ == nullptr) {
        ESP_LOGE(TAG, "Failed to alloc opus_codec stack/tcb (stack=%p tcb=%p)", opus_codec_stack_, opus_codec_tcb_);
        Stop();
        xEventGroupSetBits(event_group_, AS_EVENT_AUDIO_TESTING_RUNNING | AS_EVENT_VOICE_CAPTURE_RUNNING);
        return;
    }

    opus_codec_task_handle_ = xTaskCreateStatic(
        [](void* arg) {
            AudioService* audio_service = (AudioService*)arg;
            audio_service->OpusCodecTask();
            audio_service->ParkStoppedTask(AS_EVENT_OPUS_EXITED);
        },
        "opus_codec", kOpusCodecStackWords, this, kCodecPriority, opus_codec_stack_, opus_codec_tcb_);
    if (opus_codec_task_handle_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create opus_codec static task");
        Stop();
        xEventGroupSetBits(event_group_, AS_EVENT_AUDIO_TESTING_RUNNING | AS_EVENT_VOICE_CAPTURE_RUNNING);
        return;
    }
    ESP_LOGI(TAG, "Audio tasks started");
}

void AudioService::Stop() {
    StopOpusCapture();
    if (service_stopped_ && !audio_input_task_handle_ && !audio_output_task_handle_ && !opus_codec_task_handle_) {
        if (codec_) {
            codec_->ReleaseHardware();
        }
        return;
    }
    if (audio_power_timer_) {
        esp_timer_stop_blocking(audio_power_timer_, portMAX_DELAY);
    }
    service_stopped_ = true;
    if (codec_) {
        codec_->EnableOutput(false);
    }
    if (audio_processor_ != nullptr) {
        audio_processor_->Stop();
    }
    xEventGroupSetBits(event_group_, AS_EVENT_AUDIO_TESTING_RUNNING | AS_EVENT_VOICE_CAPTURE_RUNNING);

    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        audio_encode_queue_.clear();
        audio_decode_queue_.clear();
        audio_playback_queue_.clear();
        audio_testing_queue_.clear();
        audio_send_queue_.clear();
        audio_queue_cv_.notify_all();
    }

    // Tasks acknowledge that all codec/queue work is complete, then park.
    // Delete from the owner so static task storage cannot be freed too early.
    EventBits_t expected = 0;
    if (audio_input_task_handle_) {
        expected |= AS_EVENT_INPUT_EXITED;
    }
    if (audio_output_task_handle_) {
        expected |= AS_EVENT_OUTPUT_EXITED;
    }
    if (opus_codec_task_handle_) {
        expected |= AS_EVENT_OPUS_EXITED;
    }
    while (expected &&
           (xEventGroupWaitBits(event_group_, expected, pdFALSE, pdTRUE, pdMS_TO_TICKS(2000)) & expected) != expected) {
        ESP_LOGW(TAG, "Waiting for audio workers to finish before releasing I2S");
    }
    if (audio_input_task_handle_) {
        vTaskDeleteWithCaps(audio_input_task_handle_);
    }
    if (audio_output_task_handle_) {
        vTaskDeleteWithCaps(audio_output_task_handle_);
    }
    if (opus_codec_task_handle_) {
        vTaskSuspend(opus_codec_task_handle_);
        // Static task stack/TCB are freed below. Make sure neither core still
        // executes its final event-group call before deleting that storage.
        for (;;) {
            bool on_core = false;
            for (int core = 0; core < portNUM_PROCESSORS; ++core)
                on_core |= xTaskGetCurrentTaskHandleForCore(core) == opus_codec_task_handle_;
            if (!on_core) {
                break;
            }
            vTaskDelay(1);
        }
        vTaskDelete(opus_codec_task_handle_);
    }
    audio_input_task_handle_ = audio_output_task_handle_ = opus_codec_task_handle_ = nullptr;
    // 编解码可能在首次清队列后完成最后一帧，线程退出后统一归还尾包。
    FlushQueues();
    if (codec_) {
        codec_->ReleaseHardware();
    }

    // input 已停后再拆 AFE，避免 Feed 撞已释放实例
    if (audio_processor_initialized_ && audio_processor_ != nullptr) {
        audio_processor_->Deinitialize();
        audio_processor_initialized_ = false;
    }

    // 离页/OTA 等完整 Stop 时归还静态任务缓冲，下次 Start 再申请。
    if (opus_codec_stack_ != nullptr) {
        heap_caps_free(opus_codec_stack_);
        opus_codec_stack_ = nullptr;
    }
    if (opus_codec_tcb_ != nullptr) {
        heap_caps_free(opus_codec_tcb_);
        opus_codec_tcb_ = nullptr;
    }
}

bool AudioService::ReadAudioData(std::vector<int16_t>& data, int sample_rate, int samples) {
    if (codec_ == nullptr) {
        ESP_LOGE(TAG, "ReadAudioData: codec not initialized");
        return false;
    }
    const int input_rate = codec_->input_sample_rate();
    const int channels = codec_->input_channels();
    if (sample_rate <= 0 || samples <= 0 || input_rate <= 0 || (channels != 1 && channels != 2) ||
        (sample_rate != 16000 && sample_rate != input_rate) ||
        static_cast<int64_t>(samples) * 1000 > static_cast<int64_t>(sample_rate) * 120) {
        ESP_LOGE(TAG, "operation=read_audio result=invalid_parameters rate=%d samples=%d", sample_rate, samples);
        return false;
    }
    const int64_t input_samples = static_cast<int64_t>(samples) * input_rate / sample_rate;
    if (input_samples <= 0 || input_samples > INT32_MAX / channels) {
        ESP_LOGE(TAG, "operation=read_audio result=invalid_input_size");
        return false;
    }
    if (!codec_->input_enabled()) {
        esp_timer_stop(audio_power_timer_);
        esp_timer_start_periodic(audio_power_timer_, AUDIO_POWER_CHECK_INTERVAL_MS * 1000);
        codec_->EnableInput(true);
    }

    if (codec_->input_sample_rate() != sample_rate) {
        data.resize(static_cast<size_t>(input_samples) * channels);
        if (!codec_->InputData(data)) {
            return false;
        }
        if (codec_->input_channels() == 2) {
            auto mic_channel = std::vector<int16_t>(data.size() / 2);
            auto reference_channel = std::vector<int16_t>(data.size() / 2);
            for (size_t i = 0, j = 0; i < mic_channel.size(); ++i, j += 2) {
                mic_channel[i] = data[j];
                reference_channel[i] = data[j + 1];
            }
            auto resampled_mic = std::vector<int16_t>(input_resampler_.GetOutputSamples(mic_channel.size()));
            auto resampled_reference =
                std::vector<int16_t>(reference_resampler_.GetOutputSamples(reference_channel.size()));
            input_resampler_.Process(mic_channel.data(), mic_channel.size(), resampled_mic.data());
            reference_resampler_.Process(reference_channel.data(), reference_channel.size(),
                                         resampled_reference.data());
            data.resize(resampled_mic.size() + resampled_reference.size());
            for (size_t i = 0, j = 0; i < resampled_mic.size(); ++i, j += 2) {
                data[j] = resampled_mic[i];
                data[j + 1] = resampled_reference[i];
            }
        } else {
            auto resampled = std::vector<int16_t>(input_resampler_.GetOutputSamples(data.size()));
            input_resampler_.Process(data.data(), data.size(), resampled.data());
            data = std::move(resampled);
        }
    } else {
        data.resize(static_cast<size_t>(input_samples) * channels);
        if (!codec_->InputData(data)) {
            return false;
        }
    }

    /* Update the last input time */
    last_input_time_us_.store(esp_timer_get_time());

    return true;
}

void AudioService::ParkStoppedTask(EventBits_t bit) {
    xEventGroupSetBits(event_group_, bit);
    // Owner may delete us immediately after the signal; do no resource work here.
    for (;;) {
        vTaskSuspend(nullptr);
    }
}

void AudioService::AudioInputTask() {
    uint32_t failures = 0;
    while (true) {
        uint32_t generation = 0;
        bool capturing = false;
        try {
            EventBits_t bits = xEventGroupWaitBits(
                event_group_,
                AS_EVENT_AUDIO_TESTING_RUNNING | AS_EVENT_VOICE_CAPTURE_RUNNING | AS_EVENT_OPUS_CAPTURE_RUNNING,
                pdFALSE, pdFALSE, portMAX_DELAY);

            if (service_stopped_) {
                break;
            }
            if (audio_input_need_warmup_.exchange(false)) {
                vTaskDelay(pdMS_TO_TICKS(120));
                continue;
            }

            if (bits & AS_EVENT_OPUS_CAPTURE_RUNNING) {
                int samples;
                {
                    std::lock_guard<std::mutex> feed_lock(capture_feed_mutex_);
                    if (service_stopped_ || !(xEventGroupGetBits(event_group_) & AS_EVENT_OPUS_CAPTURE_RUNNING)) {
                        continue;
                    }
                    generation = opus_capture_generation_.load();
                    capturing = true;
                    samples = capture_processor_->GetFeedSize();
                }
                std::vector<int16_t> data;
                if (samples <= 0 || !ReadAudioData(data, 16000, samples)) {
                    ESP_LOGE(TAG, "Opus capture input failed: requested_samples=%d", samples);
                    FailOpusCapture(generation);
                    continue;
                }
                // 提取麦克风通道后交给共享 Opus 编码任务。
                std::lock_guard<std::mutex> feed_lock(capture_feed_mutex_);
                if (!service_stopped_ && generation == opus_capture_generation_.load() &&
                    (xEventGroupGetBits(event_group_) & AS_EVENT_OPUS_CAPTURE_RUNNING)) {
                    capture_processor_->Feed(std::move(data));
                }
                continue;
            }

            /* Used for audio testing in NetworkConfiguring mode by clicking the BOOT button */
            if (bits & AS_EVENT_AUDIO_TESTING_RUNNING) {
                bool testing_full;
                {
                    std::lock_guard<std::mutex> lock(audio_queue_mutex_);
                    testing_full = audio_testing_queue_.size() >= AUDIO_TESTING_MAX_DURATION_MS / kOpusFrameDurationMs;
                }
                if (testing_full) {
                    ESP_LOGW(TAG, "Audio testing queue is full, stopping audio testing");
                    EnableAudioTesting(false);
                    continue;
                }
                std::vector<int16_t> data;
                int samples = kOpusFrameDurationMs * 16000 / 1000;
                if (ReadAudioData(data, 16000, samples)) {
                    // If input channels is 2, we need to fetch the left channel data
                    if (codec_->input_channels() == 2) {
                        auto mono_data = std::vector<int16_t>(data.size() / 2);
                        for (size_t i = 0, j = 0; i < mono_data.size(); ++i, j += 2) {
                            mono_data[i] = data[j];
                        }
                        data = std::move(mono_data);
                    }
                    PushTaskToEncodeQueue(kAudioTaskTypeEncodeToTestingQueue, std::move(data));
                    continue;
                }
                ESP_LOGE(TAG, "audio-test capture failed; retrying");
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }

            /* Feed the audio processor */
            if (bits & AS_EVENT_VOICE_CAPTURE_RUNNING) {
                std::vector<int16_t> data;
                int samples = audio_processor_->GetFeedSize();
                if (samples > 0 && ReadAudioData(data, 16000, samples)) {
                    audio_processor_->Feed(std::move(data));
                    continue;
                }
                RecordAudioWorkerFailure("input", "read_failed", failures);
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }

            ESP_LOGE(TAG, "Should not be here, bits: %lx", bits);
            break;
        } catch (const std::bad_alloc&) {
            RecordAudioWorkerFailure("input", "no_memory", failures);
        } catch (...) {
            RecordAudioWorkerFailure("input", "callback_exception", failures);
        }
        if (capturing) {
            FailOpusCapture(generation);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    ESP_LOGI(TAG, "Audio input task stopped");
}

void AudioService::AudioOutputTask() {
    uint32_t failures = 0;
    while (true) {
        try {
            std::unique_lock<std::mutex> lock(audio_queue_mutex_);
            audio_queue_cv_.wait(lock, [this]() { return !audio_playback_queue_.empty() || service_stopped_; });
            if (service_stopped_) {
                break;
            }
            auto task = std::move(audio_playback_queue_.front());
            audio_playback_queue_.pop_front();
            audio_queue_cv_.notify_all();
            lock.unlock();

            if (task->playback && !task->playback->active.load()) {
                continue;
            }
            if (task->playback) {
                task->playback->text_offset.store(task->text_offset);
            }
            if (!codec_->output_enabled()) {
                esp_timer_stop(audio_power_timer_);
                esp_timer_start_periodic(audio_power_timer_, AUDIO_POWER_CHECK_INTERVAL_MS * 1000);
                codec_->EnableOutput(true);
            }
            const bool written = codec_->OutputData(task->pcm);
            if (task->playback && task->playback->active.load()) {
                if (written) {
                    task->playback->played_packets.fetch_add(1);
                } else {
                    task->playback->failed.store(true);
                }
            }

            /* Update the last output time */
            last_output_time_us_.store(esp_timer_get_time());
        } catch (const std::bad_alloc&) {
            RecordAudioWorkerFailure("output", "no_memory", failures);
        } catch (...) {
            RecordAudioWorkerFailure("output", "exception", failures);
        }
    }

    ESP_LOGI(TAG, "Audio output task stopped");
}

void AudioService::OpusCodecTask() {
    uint32_t capture_generation = 0;
    uint32_t decode_failures = 0;
    uint32_t encode_failures = 0;
    while (true) {
        std::unique_lock<std::mutex> lock(audio_queue_mutex_);
        audio_queue_cv_.wait(lock, [this]() {
            return service_stopped_ ||
                   (!audio_encode_queue_.empty() &&
                    (audio_encode_queue_.front()->type == kAudioTaskTypeEncodeToCapture ||
                     audio_send_queue_.size() < MAX_SEND_PACKETS_IN_QUEUE)) ||
                   (!audio_decode_queue_.empty() && audio_playback_queue_.size() < MAX_PLAYBACK_TASKS_IN_QUEUE);
        });
        if (service_stopped_) {
            break;
        }

        // 解码与采集编码交替处理，扩大播放缓冲时仍保留编码调度机会。
        if (!audio_decode_queue_.empty() && audio_playback_queue_.size() < MAX_PLAYBACK_TASKS_IN_QUEUE) {
            auto packet = std::move(audio_decode_queue_.front());
            audio_decode_queue_.pop_front();
            audio_queue_cv_.notify_all();
            lock.unlock();

            if (packet->playback && !packet->playback->active.load()) {
                lock.lock();
                continue;
            }
            bool pushed = false;
            try {
                if (SetDecodeSampleRate(packet->sample_rate, packet->frame_duration)) {
                    if (packet->reset_decoder) {
                        opus_decoder_->ResetState();
                    }
                    auto task = std::make_unique<AudioTask>();
                    task->type = kAudioTaskTypeDecodeToPlaybackQueue;
                    task->playback = packet->playback;
                    task->text_offset = packet->text_offset;
                    if (opus_decoder_->Decode(std::move(packet->payload), task->pcm)) {
                        if (opus_decoder_->sample_rate() != codec_->output_sample_rate()) {
                            const int target_size = output_resampler_.GetOutputSamples(task->pcm.size());
                            std::vector<int16_t> resampled(target_size);
                            output_resampler_.Process(task->pcm.data(), task->pcm.size(), resampled.data());
                            task->pcm = std::move(resampled);
                        }
                        lock.lock();
                        if (!service_stopped_ && (!packet->playback || packet->playback->active.load())) {
                            audio_playback_queue_.push_back(std::move(task));
                            audio_queue_cv_.notify_all();
                            pushed = true;
                        }
                    }
                }
            } catch (const std::bad_alloc&) {
                RecordAudioWorkerFailure("decode", "no_memory", decode_failures);
            }
            if (!lock.owns_lock()) {
                lock.lock();
            }
            if (!pushed) {
                if (packet->playback && packet->playback->active.load()) {
                    packet->playback->failed.store(true);
                }
            }
        }

        /* Encode the audio to send queue */
        if (!audio_encode_queue_.empty() && (audio_encode_queue_.front()->type == kAudioTaskTypeEncodeToCapture ||
                                             audio_send_queue_.size() < MAX_SEND_PACKETS_IN_QUEUE)) {
            auto task = std::move(audio_encode_queue_.front());
            audio_encode_queue_.pop_front();
            const bool capture = task->type == kAudioTaskTypeEncodeToCapture;
            capture_encoding_ = capture;
            audio_queue_cv_.notify_all();
            lock.unlock();

            bool encoding_failed = false;
            try {
                auto packet = std::make_unique<AudioStreamPacket>();
                packet->frame_duration = kOpusFrameDurationMs;
                packet->sample_rate = 16000;
                const size_t samples = task->pcm.size();
                if (capture && capture_generation != task->capture_generation) {
                    opus_encoder_->ResetState();
                    capture_generation = task->capture_generation;
                }
                if (!opus_encoder_->Encode(std::move(task->pcm), packet->payload)) {
                    // 编码器已经记录底层错误；采集接收器需要显式收到本轮失败。
                    encoding_failed = true;
                } else if (capture) {
                    HandleCapturedOpus(packet->payload, samples, task->capture_generation);
                } else if (task->type == kAudioTaskTypeEncodeToSendQueue) {
                    bool queued = false;
                    {
                        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
                        if (!service_stopped_ && task->send_generation == send_generation_) {
                            audio_send_queue_.push_back(std::move(packet));
                            queued = true;
                        }
                    }
                    if (queued && callbacks_.on_send_queue_available) {
                        callbacks_.on_send_queue_available();
                    }
                } else if (task->type == kAudioTaskTypeEncodeToTestingQueue) {
                    std::lock_guard<std::mutex> lock(audio_queue_mutex_);
                    if (!service_stopped_) {
                        const bool recording = xEventGroupGetBits(event_group_) & AS_EVENT_AUDIO_TESTING_RUNNING;
                        if (recording) {
                            audio_testing_queue_.push_back(std::move(packet));
                        } else {
                            audio_decode_queue_.push_back(std::move(packet));
                            audio_queue_cv_.notify_all();
                        }
                    }
                }
            } catch (const std::bad_alloc&) {
                RecordAudioWorkerFailure("encode", "no_memory", encode_failures);
                encoding_failed = true;
            } catch (...) {
                RecordAudioWorkerFailure("encode", "callback_exception", encode_failures);
                encoding_failed = true;
            }
            if (capture && encoding_failed) {
                FailOpusCapture(task->capture_generation);
            }
            if (!encoding_failed) {
            }
            lock.lock();
            capture_encoding_ = false;
            audio_queue_cv_.notify_all();
        }
    }

    ESP_LOGI(TAG, "Opus codec task stopped");
}

bool AudioService::SetDecodeSampleRate(int sample_rate, int frame_duration) {
    // 必须持 audio_queue_mutex_：与 ResetDecoder / 其它任务并发时，
    // 裸 reset() 会让 opus_decoder_ 短暂为空，ResetState 锁已销毁 mutex → abort。
    std::lock_guard<std::mutex> lock(audio_queue_mutex_);
    if (opus_decoder_ && opus_decoder_->sample_rate() == sample_rate &&
        opus_decoder_->duration_ms() == frame_duration) {
        return true;
    }

    auto* codec = codec_;
    if (!codec) {
        ESP_LOGE(TAG, "operation=decode stage=configure result=codec_unavailable");
        return false;
    }
    // 先创建替代对象，分配失败时保留仍可用的解码器。
    auto decoder = std::make_unique<OpusDecoderWrapper>(sample_rate, 1, frame_duration);
    opus_decoder_ = std::move(decoder);
    if (opus_decoder_->sample_rate() != codec->output_sample_rate()) {
        ESP_LOGI(TAG, "Resampling audio from %d to %d", opus_decoder_->sample_rate(), codec->output_sample_rate());
        output_resampler_.Configure(opus_decoder_->sample_rate(), codec->output_sample_rate());
    }
    return true;
}

void AudioService::PushTaskToEncodeQueue(AudioTaskType type, std::vector<int16_t>&& pcm) {
    auto task = std::make_unique<AudioTask>();
    task->type = type;
    task->pcm = std::move(pcm);

    /* Push the task to the encode queue */
    std::unique_lock<std::mutex> lock(audio_queue_mutex_);

    task->send_generation = send_generation_;

    audio_queue_cv_.wait(
        lock, [this]() { return service_stopped_ || audio_encode_queue_.size() < MAX_ENCODE_TASKS_IN_QUEUE; });
    if (service_stopped_ || task->send_generation != send_generation_) {
        return;
    }
    if (type == kAudioTaskTypeEncodeToTestingQueue) {
        if (!(xEventGroupGetBits(event_group_) & AS_EVENT_AUDIO_TESTING_RUNNING)) {
            return;
        }
    }
    audio_encode_queue_.push_back(std::move(task));
    audio_queue_cv_.notify_all();
}

bool AudioService::PushPacketToDecodeQueue(std::unique_ptr<AudioStreamPacket> packet, bool wait) try {
    std::unique_lock<std::mutex> lock(audio_queue_mutex_);
    if (!packet || service_stopped_ || (packet->playback && !packet->playback->active.load())) {
        return false;
    }
    if (!IsValidOpusStreamParameters(packet->sample_rate, packet->frame_duration) || packet->payload.empty() ||
        packet->payload.size() > kMaxAudioPayloadBytes) {
        ++rejected_decode_packets_;
        if (rejected_decode_packets_ == 1 || rejected_decode_packets_ % 64 == 0) {
            ESP_LOGE(TAG, "operation=decode_queue result=invalid_packet rate=%d duration_ms=%d bytes=%u rejected=%lu",
                     packet->sample_rate, packet->frame_duration, static_cast<unsigned>(packet->payload.size()),
                     static_cast<unsigned long>(rejected_decode_packets_));
        }
        return false;
    }
    if (audio_decode_queue_.size() >= MAX_DECODE_PACKETS_IN_QUEUE) {
        if (wait) {
            while (!service_stopped_ && audio_decode_queue_.size() >= MAX_DECODE_PACKETS_IN_QUEUE) {
                if (packet->playback && !packet->playback->active.load()) {
                    return false;
                }
                audio_queue_cv_.wait_for(lock, std::chrono::milliseconds(50));
            }
        } else {
            return false;
        }
    }
    if (service_stopped_) {
        return false;
    }
    if (packet->playback && !packet->playback->active.load()) {
        return false;
    }
    audio_decode_queue_.push_back(std::move(packet));
    audio_queue_cv_.notify_all();
    return true;
} catch (const std::bad_alloc&) {
    std::lock_guard<std::mutex> lock(audio_queue_mutex_);
    RecordAudioWorkerFailure("decode_queue", "no_memory", decode_queue_allocation_failures_);
    return false;
}

std::unique_ptr<AudioStreamPacket> AudioService::PopPacketFromSendQueue() {
    std::lock_guard<std::mutex> lock(audio_queue_mutex_);
    if (audio_send_queue_.empty()) {
        return nullptr;
    }
    auto packet = std::move(audio_send_queue_.front());
    audio_send_queue_.pop_front();
    audio_queue_cv_.notify_all();
    return packet;
}

void AudioService::EnableVoiceCapture(bool enable) {
    ESP_LOGD(TAG, "%s voice processing", enable ? "Enabling" : "Disabling");
    if (enable) {
        if (!audio_processor_initialized_) {
            audio_processor_->Initialize(codec_, kOpusFrameDurationMs);
            audio_processor_initialized_ = true;
        }

        /* We should make sure no audio is playing */
        ResetDecoder();
        audio_input_need_warmup_ = true;
        audio_processor_->Start();
        xEventGroupSetBits(event_group_, AS_EVENT_VOICE_CAPTURE_RUNNING);
    } else {
        audio_processor_->Stop();
        xEventGroupClearBits(event_group_, AS_EVENT_VOICE_CAPTURE_RUNNING);
    }
}

void AudioService::EnableAudioTesting(bool enable) {
    ESP_LOGI(TAG, "%s audio testing", enable ? "Enabling" : "Disabling");
    if (enable) {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        xEventGroupSetBits(event_group_, AS_EVENT_AUDIO_TESTING_RUNNING);
    } else {
        /* Copy audio_testing_queue_ to audio_decode_queue_ */
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        xEventGroupClearBits(event_group_, AS_EVENT_AUDIO_TESTING_RUNNING);
        audio_decode_queue_ = std::move(audio_testing_queue_);
        audio_queue_cv_.notify_all();
    }
}

void AudioService::SetCallbacks(AudioServiceCallbacks& callbacks) {
    callbacks_ = callbacks;
}

void AudioService::PlaySound(const std::string_view& ogg) {
    if (!codec_->output_enabled()) {
        esp_timer_stop(audio_power_timer_);
        esp_timer_start_periodic(audio_power_timer_, AUDIO_POWER_CHECK_INTERVAL_MS * 1000);
        codec_->EnableOutput(true);
    }

    const uint8_t* buf = reinterpret_cast<const uint8_t*>(ogg.data());
    size_t size = ogg.size();
    size_t offset = 0;

    auto find_page = [&](size_t start) -> size_t {
        for (size_t i = start; i + 4 <= size; ++i) {
            if (buf[i] == 'O' && buf[i + 1] == 'g' && buf[i + 2] == 'g' && buf[i + 3] == 'S') {
                return i;
            }
        }
        return static_cast<size_t>(-1);
    };

    bool seen_head = false;
    bool seen_tags = false;
    int sample_rate = 16000;  // 默认值

    while (true) {
        size_t pos = find_page(offset);
        if (pos == static_cast<size_t>(-1)) {
            break;
        }
        offset = pos;
        if (offset + 27 > size) {
            break;
        }

        const uint8_t* page = buf + offset;
        uint8_t page_segments = page[26];
        size_t seg_table_off = offset + 27;
        if (seg_table_off + page_segments > size) {
            break;
        }

        size_t body_size = 0;
        for (size_t i = 0; i < page_segments; ++i) {
            body_size += page[27 + i];
        }

        size_t body_off = seg_table_off + page_segments;
        if (body_off + body_size > size) {
            break;
        }

        // Parse packets using lacing
        size_t cur = body_off;
        size_t seg_idx = 0;
        while (seg_idx < page_segments) {
            size_t pkt_len = 0;
            size_t pkt_start = cur;
            bool continued = false;
            do {
                uint8_t l = page[27 + seg_idx++];
                pkt_len += l;
                cur += l;
                continued = (l == 255);
            } while (continued && seg_idx < page_segments);

            if (pkt_len == 0) {
                continue;
            }
            const uint8_t* pkt_ptr = buf + pkt_start;

            if (!seen_head) {
                // 解析OpusHead包
                if (pkt_len >= 19 && std::memcmp(pkt_ptr, "OpusHead", 8) == 0) {
                    seen_head = true;

                    // OpusHead结构：[0-7] "OpusHead", [8] version, [9] channel_count, [10-11] pre_skip
                    // [12-15] input_sample_rate, [16-17] output_gain, [18] mapping_family
                    if (pkt_len >= 12) {
                        uint8_t version = pkt_ptr[8];
                        uint8_t channel_count = pkt_ptr[9];

                        if (pkt_len >= 16) {
                            // 读取输入采样率 (little-endian)
                            sample_rate = pkt_ptr[12] | (pkt_ptr[13] << 8) | (pkt_ptr[14] << 16) | (pkt_ptr[15] << 24);
                            ESP_LOGI(TAG, "OpusHead: version=%d, channels=%d, sample_rate=%d", version, channel_count,
                                     sample_rate);
                        }
                    }
                }
                continue;
            }
            if (!seen_tags) {
                // Expect OpusTags in second packet
                if (pkt_len >= 8 && std::memcmp(pkt_ptr, "OpusTags", 8) == 0) {
                    seen_tags = true;
                }
                continue;
            }

            // Audio packet (Opus)
            auto packet = std::make_unique<AudioStreamPacket>();
            packet->sample_rate = sample_rate;
            packet->frame_duration = 60;
            packet->payload.resize(pkt_len);
            std::memcpy(packet->payload.data(), pkt_ptr, pkt_len);
            if (!PushPacketToDecodeQueue(std::move(packet), true)) {
                return;
            }
        }

        offset = body_off + body_size;
    }
}

void AudioService::ResetDecoder() {
    std::lock_guard<std::mutex> lock(audio_queue_mutex_);
    if (opus_decoder_) {
        opus_decoder_->ResetState();
    }
    audio_decode_queue_.clear();
    audio_playback_queue_.clear();
    audio_testing_queue_.clear();
    audio_queue_cv_.notify_all();
}

void AudioService::FlushQueues() {
    std::unique_lock<std::mutex> lock(audio_queue_mutex_);
    const bool capture_dropped =
        std::any_of(audio_encode_queue_.begin(), audio_encode_queue_.end(),
                    [](const auto& task) { return task->type == kAudioTaskTypeEncodeToCapture; });
    const uint32_t capture_generation = opus_capture_generation_.load();
    ++send_generation_;
    audio_encode_queue_.clear();
    audio_send_queue_.clear();
    audio_decode_queue_.clear();
    audio_playback_queue_.clear();
    audio_testing_queue_.clear();
    audio_queue_cv_.notify_all();
    lock.unlock();
    if (capture_dropped) {
        ESP_LOGW(TAG, "Opus capture cancelled: pending encode queue flushed");
        FailOpusCapture(capture_generation);
    }
}

void AudioService::CheckAndUpdateAudioPowerState() {
    const int64_t now = esp_timer_get_time();
    const int64_t input_elapsed = (now - last_input_time_us_.load()) / 1000;
    const int64_t output_elapsed = (now - last_output_time_us_.load()) / 1000;
    if (input_elapsed > AUDIO_POWER_TIMEOUT_MS && codec_->input_enabled()) {
        codec_->EnableInput(false);
    }
    if (output_elapsed > AUDIO_POWER_TIMEOUT_MS && codec_->output_enabled()) {
        codec_->EnableOutput(false);
    }
    if (!codec_->input_enabled() && !codec_->output_enabled()) {
        esp_timer_stop(audio_power_timer_);
    }
}
