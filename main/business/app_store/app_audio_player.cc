#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/stream_buffer.h>
#include <freertos/task.h>
#include <opus.h>
#include "app_audio_mp3.h"
#include "app_audio_ogg.h"
#include "app_audio_player.h"
#include "app_audio_wav.h"
#include "app_network.h"
#include "boards/common/audio/audio_codec.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/board/board.h"
#include "boards/common/storage/sd_access.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "infra/storage/sd_paths.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"
#include "sysmgmt/power/power_lifecycle.h"

static constexpr const char* kAudioTag = "AppAudio";
static constexpr uint32_t kAudioRate = 16000;
static constexpr size_t kAudioStackBytes = 64 * 1024;
static constexpr size_t kShortAudioCacheBytes = 256 * 1024;
// 应用解码与 PCM 输出同级，屏幕扫描供数保留更高优先级。
static constexpr UBaseType_t kAudioPriority = configMAX_PRIORITIES - 2;
static constexpr size_t kPcmBlockSamples = kAudioRate * kOpusFrameDurationMs / 1000;
static constexpr size_t kPcmBlockBytes = kPcmBlockSamples * sizeof(int16_t);
static_assert(kPcmBlockSamples % AUDIO_CODEC_DMA_FRAME_NUM == 0);

struct AppAudioPlayer {
    AppStoreItem item; // 仅保存定位资源所需的安装信息
    std::string path; // 已复制的 SD 相对文件路径
    uint32_t source = XZ_APP_AUDIO_ASSET; // 音频来源
    uint32_t offset = 0; // 资源区域起始字节
    uint32_t length = 0; // 资源区域长度
    uint32_t format = XZ_APP_AUDIO_OGG_OPUS; // 音频编码格式
    bool loop = false; // 循环播放
    uint32_t loop_gap_ms = 0; // 本地 MP3 两次播放之间补静音的时长
    bool skip_idle_check = false; // 仅由应用显式启用，不跳过实际音频资源检查
    std::atomic<bool> cancelled {false}; // 取消后后台自行收尾
    std::atomic<bool> paused {false}; // 应用主动暂停
    std::atomic<bool> foreground {false}; // 宿主前台与推白状态
    std::atomic<bool> running {false}; // 后台任务仍存活
    std::atomic<int> network_result {XZ_APP_OK}; // 已由网络层记录的失败，避免重复日志
    std::mutex mutex; // 只保护短小的状态快照
    xz_app_audio_status_t status {sizeof(xz_app_audio_status_t), XZ_APP_AUDIO_STOPPED, XZ_APP_OK, 0, 0, 0, 0}; // 查询结果
};

class AppAudioSource {
public:
    AppAudioSource() = default;
    AppAudioSource(const AppAudioSource&) = delete;
    AppAudioSource& operator=(const AppAudioSource&) = delete;

    ~AppAudioSource() {
        AppNetworkStop(network_, true);
        Close();
        heap_caps_free(cache_);
    }

    bool Open() {
        if (network_) return true;
        if (file_) return true;
        SdAccessTransaction transaction;
        if (!transaction) return false;
        FILE* file = std::fopen(path.c_str(), "rb");
        if (!file) return false;
        struct stat info {};
        const bool valid = fstat(fileno(file), &info) == 0 && S_ISREG(info.st_mode) &&
            info.st_size > 0 && info.st_size <= LONG_MAX;
        const uint64_t size = valid ? static_cast<uint64_t>(info.st_size) : 0;
        // 待机重挂载会改变挂载代次，恢复时按文件属性与音频流头核对来源。
        if (!valid || base > size || (length && length > size - base) ||
            (opened_ && (size != file_size_ || info.st_mtime != modified_))) {
            std::fclose(file);
            return false;
        }
        if (!length) length = size - base;
        std::array<uint8_t, 64> header {};
        const size_t header_size = static_cast<size_t>(std::min<uint64_t>(header.size(), length));
        if (!header_size || std::fseek(file, static_cast<long>(base), SEEK_SET) != 0 ||
            std::fread(header.data(), 1, header_size, file) != header_size ||
            (opened_ && header != header_)) {
            std::fclose(file);
            return false;
        }
        // 短循环音频预读到有上限的 PSRAM 缓存，播放期间不受 SD 读延迟影响。
        if (allow_cache && !cache_attempted_ && length <= kShortAudioCacheBytes) {
            cache_attempted_ = true;
            auto* buffer = static_cast<uint8_t*>(heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!buffer) {
                ESP_LOGW(kAudioTag, "operation=play stage=cache_allocate result=unavailable fallback=stream bytes=%u",
                         static_cast<unsigned>(length));
            } else if (std::fseek(file, static_cast<long>(base), SEEK_SET) != 0 ||
                       std::fread(buffer, 1, length, file) != length) {
                heap_caps_free(buffer);
                std::fclose(file);
                cache_attempted_ = false;
                return false;
            } else {
                cache_ = buffer;
            }
        }
        file_ = file;
        file_size_ = size;
        modified_ = info.st_mtime;
        header_ = header;
        opened_ = true;
        return true;
    }

    void Close() {
        if (!file_) return;
        if (std::fclose(file_) != 0)
            ESP_LOGE(kAudioTag, "operation=play stage=file_close result=failed errno=%d", errno);
        file_ = nullptr;
    }

    static bool Read(void* context, uint64_t position, void* buffer, size_t bytes) {
        auto* source = static_cast<AppAudioSource*>(context);
        if (source->network_) {
            if (position < source->network_offset_) return false;
            uint8_t discard[512];
            while (source->network_offset_ < position) {
                const size_t skip = std::min<uint64_t>(sizeof(discard), position - source->network_offset_);
                if (ReadStream(source, discard, skip) != static_cast<int>(skip)) return false;
            }
            return ReadStream(source, buffer, bytes) == static_cast<int>(bytes);
        }
        if (!source->file_ || position > source->length || bytes > source->length - position ||
            source->base + position > LONG_MAX) return false;
        if (source->cache_) {
            std::memcpy(buffer, source->cache_ + position, bytes);
            return true;
        }
        return std::fseek(source->file_, static_cast<long>(source->base + position), SEEK_SET) == 0 &&
            std::fread(buffer, 1, bytes, source->file_) == bytes;
    }

    bool OpenUrl(const char* url, bool (*ready)(void*), void* context, std::atomic<int>* result) {
        network_ = AppNetworkCreate();
        ready_ = ready;
        context_ = context;
        network_result_ = result;
        const int opened = network_ ? AppNetworkOpenAudio(network_, url, &network_id_) : XZ_APP_ERR_MEMORY;
        if (opened != XZ_APP_OK) {
            ESP_LOGW(kAudioTag, "operation=stream stage=open result=%d", opened);
            result->store(opened);
            return false;
        }
        length = UINT64_MAX;
        return true;
    }

    static int ReadStream(void* context, void* buffer, size_t bytes) {
        return ReadNetwork(context, buffer, bytes, true);
    }

    static int ReadMp3Stream(void* context, void* buffer, size_t bytes) {
        return ReadNetwork(context, buffer, bytes, false);
    }

    static int ReadNetwork(void* context, void* buffer, size_t bytes, bool exact) {
        auto& source = *static_cast<AppAudioSource*>(context);
        size_t received = 0;
        uint32_t prebuffer_received = 0;
        int64_t idle = esp_timer_get_time();
        while (received < bytes) {
            // 暂停时不消费压缩数据，网络有限缓冲填满后自动背压。
            const int64_t waiting = esp_timer_get_time();
            if (!source.ready_(source.context_)) return -1;
            idle += esp_timer_get_time() - waiting;
            xz_app_net_status_t status {};
            status.struct_size = sizeof(status);
            const int result = AppNetworkStatus(source.network_, source.network_id_, &status);
            if (result != XZ_APP_OK || status.result != XZ_APP_OK) {
                source.network_result_->store(result != XZ_APP_OK ? result : status.result);
                return -1;
            }
            uint32_t flags = 0;
            // 首次消费前积累压缩数据；短音频在响应结束后直接开始。
            if (!source.network_buffered_ && status.state != XZ_APP_NET_COMPLETE && status.next_length < 32768) {
                if (status.received_bytes != prebuffer_received) {
                    prebuffer_received = status.received_bytes;
                    idle = esp_timer_get_time();
                }
                if (esp_timer_get_time() - idle > 15000000) {
                    source.network_result_->store(XZ_APP_ERR_TIMEOUT);
                    ESP_LOGW(kAudioTag, "operation=stream stage=prebuffer result=timeout");
                    return -1;
                }
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            source.network_buffered_ = true;
            const int count = AppNetworkRead(source.network_, source.network_id_,
                static_cast<uint8_t*>(buffer) + received, bytes - received, &flags);
            if (count > 0) {
                received += count;
                source.network_offset_ += count;
                idle = esp_timer_get_time();
                if (!exact) break;
            } else if (count != XZ_APP_ERR_NOT_READY) {
                return -1;
            } else if (status.state == XZ_APP_NET_COMPLETE && !status.queued_messages) {
                break;
            } else {
                if (esp_timer_get_time() - idle > 15000000) {
                    source.network_result_->store(XZ_APP_ERR_TIMEOUT);
                    ESP_LOGW(kAudioTag, "operation=stream stage=receive result=timeout");
                    return -1;
                }
                vTaskDelay(pdMS_TO_TICKS(20));
            }
        }
        return received;
    }

    bool Streaming() const { return static_cast<bool>(network_); }

    bool EndStream(uint64_t end = 0) {
        if (!network_) return true;
        uint8_t discard[512];
        while (network_offset_ < end) {
            const size_t bytes = std::min<uint64_t>(sizeof(discard), end - network_offset_);
            if (ReadStream(this, discard, bytes) != static_cast<int>(bytes)) return false;
        }
        return ReadStream(this, discard, 1) == 0;
    }

    std::string path; // 宿主文件位置，不写入日志
    uint64_t base = 0; // 音频区域起始字节
    uint64_t length = 0; // 有界区域长度
    bool allow_cache = true; // MP3 使用解码器自身的有界读取缓冲，不重复缓存压缩文件

private:
    std::shared_ptr<AppNetwork> network_; // 独立宿主网络会话，仅音频线程访问
    uint32_t network_id_ = 0; // 本次流式请求
    uint64_t network_offset_ = 0; // 已消费的顺序正文位置
    bool network_buffered_ = false; // 首次读取前完成有界预缓冲
    bool (*ready_)(void*) = nullptr; // 暂停和取消检查，不引用 ELF 回调
    void* context_ = nullptr; // 宿主音频上下文
    std::atomic<int>* network_result_ = nullptr; // 网络层错误快照
    FILE* file_ = nullptr; // 仅后台任务访问
    uint64_t file_size_ = 0; // 暂停后重开时检查长度变化
    int64_t modified_ = 0; // 暂停后重开时检查修改时间
    std::array<uint8_t, 64> header_ {}; // 音频区域头部，检查是否仍为同一逻辑流
    bool opened_ = false; // 已登记文件身份
    uint8_t* cache_ = nullptr; // 至多 256KiB 的压缩音频快照，仅当前会话持有
    bool cache_attempted_ = false; // 分配失败后沿用流式读取，避免反复申请与刷日志
};

static void AppAudioState(AppAudioPlayer& player, uint32_t state, int result = XZ_APP_OK) {
    std::lock_guard<std::mutex> lock(player.mutex);
    // 同一播放会话的错误为终态，避免输出线程报错后被生产线程的正常状态覆盖。
    if (player.cancelled.load() || player.status.state == XZ_APP_AUDIO_ERROR) return;
    player.status.state = state;
    player.status.result = result;
}

static void AppAudioFailure(AppAudioPlayer& player, const char* stage, int result) {
    if (player.cancelled.load()) return;
    if (player.network_result.load() != XZ_APP_OK) {
        AppAudioState(player, XZ_APP_AUDIO_ERROR, player.network_result.load());
        return;
    }
    AppAudioState(player, XZ_APP_AUDIO_ERROR, result);
    if (result == XZ_APP_ERR_BUSY || result == XZ_APP_ERR_NOT_READY || result == XZ_APP_ERR_UNSUPPORTED) {
        ESP_LOGW(kAudioTag, "operation=play stage=%s result=unavailable code=%d", stage, result);
    } else {
        ESP_LOGE(kAudioTag, "operation=play stage=%s result=failed code=%d errno=%d", stage, result, errno);
    }
}

static bool AppAudioWanted(const AppAudioPlayer& player) {
    return !player.cancelled.load() && !player.paused.load() && player.foreground.load() &&
        !SdAccessIsQuiescing() && !PowerLifecycleIsStandby() && !PowerLifecycleIsStandbyResuming();
}

class AppAudioOutput {
public:
    explicit AppAudioOutput(AppAudioPlayer* owner)
        : owner_(owner), queue_bytes_((owner->format == XZ_APP_AUDIO_MP3 ? 6 : 2) * kPcmBlockBytes) {}
    ~AppAudioOutput() {
        stopping_.store(true);
        Release();
        // 工作线程不再访问本对象后才能释放队列及其宿主上下文。
        while (running_.load()) vTaskDelay(pdMS_TO_TICKS(10));
        if (queue_) vStreamBufferDelete(queue_);
        heap_caps_free(queue_storage_);
    }

    bool Acquire() {
        if (Failed()) return false;
        if (enabled_.load()) return true;
        if (!queue_) {
            // 静态环形缓冲额外保留一个字节；直接管理存储，避开 SDK WithCaps 的错误删除路径。
            queue_storage_ = static_cast<uint8_t*>(heap_caps_malloc(queue_bytes_ + 1,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (queue_storage_) {
                // 起播预缓冲由 Run 检查；接收等待只需一个采样，避免半帧被整帧唤醒门槛拖住。
                queue_ = xStreamBufferCreateStatic(queue_bytes_ + 1, sizeof(int16_t), queue_storage_, &queue_control_);
            }
            if (!queue_) {
                Fail("pcm_queue", XZ_APP_ERR_MEMORY);
                return false;
            }
            running_.store(true);
            if (FirmwareCreateTask(Worker, "app_pcm", 4096, this, kAudioPriority, nullptr, tskNO_AFFINITY,
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
                running_.store(false);
                Fail("pcm_task", XZ_APP_ERR_MEMORY);
                return false;
            }
        }
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (acquired_) return true;
        std::atomic<int> result {0};
        const bool queued = TaskExecutor::Schedule(
            [owner = owner_, &result] {
                try {
                    const bool acquired = AudioRuntime::GetInstance().AcquireLocalPlayback(owner, owner->skip_idle_check);
                    result.store(acquired ? 1 : -1);
                } catch (...) {
                    AudioRuntime::GetInstance().ReleaseLocalPlayback(owner);
                    ESP_LOGE(kAudioTag, "operation=play stage=acquire result=exception");
                    result.store(-1);
                }
            },
            TaskDomain::Audio);
        if (!queued) return false;
        // codec 启动会读取 NVS，必须在内部 RAM 栈执行。
        // 投递成功后必须等回调完成，不能因暂停或取消提前销毁结果与会话。
        while (result.load() == 0) vTaskDelay(pdMS_TO_TICKS(10));
        if (result.load() != 1) return false;
        acquired_ = true;
        power_.emplace(PowerNeed::LocalPlayback);
        awake_.emplace(PowerNeed::StandbyInhibit);
        enabled_.store(true);
        return true;
    }

    void Release() {
        enabled_.store(false);
        // 等当前 I2S 写入返回；暂停保留队列及尚未凑齐的 PCM，不与硬件释放并发。
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (acquired_) AudioRuntime::GetInstance().ReleaseLocalPlayback(owner_);
        acquired_ = false;
        power_.reset();
        awake_.reset();
    }

    size_t Queue(const void* data, size_t bytes) {
        if (Failed()) return 0;
        return xStreamBufferSend(queue_, data, bytes, pdMS_TO_TICKS(20));
    }

    void Finish() { finishing_.store(true); }
    bool Drained() const { return drained_.load(); }
    bool Failed() const { return failed_.load(); }

private:
    void Fail(const char* stage, int result) {
        if (!failed_.exchange(true)) AppAudioFailure(*owner_, stage, result);
    }

    void Run() {
        std::vector<int16_t> pcm(kPcmBlockSamples);
        size_t filled = 0;
        bool primed = false;
        int64_t last_write = 0;
        while (!stopping_.load() && !owner_->cancelled.load()) {
            if (!enabled_.load() || !AppAudioWanted(*owner_)) {
                primed = false;
                last_write = 0;
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            // 开始和恢复时先填满队列；MP3 预留六帧以吸收解码及刷新调度抖动。
            if (!primed && !finishing_.load() &&
                xStreamBufferBytesAvailable(queue_) + filled * sizeof(int16_t) < queue_bytes_) {
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            primed = true;
            const size_t bytes = filled < kPcmBlockSamples ? xStreamBufferReceive(queue_, pcm.data() + filled,
                (kPcmBlockSamples - filled) * sizeof(int16_t), pdMS_TO_TICKS(20)) : 0;
            filled += bytes / sizeof(int16_t);
            if (filled < kPcmBlockSamples && !(finishing_.load() && xStreamBufferIsEmpty(queue_))) continue;
            if (!filled) {
                // write 返回只表示已交给 DMA；等待尾块实际播出后再报告结束。
                if (last_write && esp_timer_get_time() - last_write < 2 * kOpusFrameDurationMs * 1000) continue;
                drained_.store(true);
                break;
            }
            const size_t aligned = (filled + AUDIO_CODEC_DMA_FRAME_NUM - 1) /
                AUDIO_CODEC_DMA_FRAME_NUM * AUDIO_CODEC_DMA_FRAME_NUM;
            std::fill(pcm.begin() + filled, pcm.begin() + aligned, 0);
            pcm.resize(aligned);
            std::lock_guard<std::mutex> lock(io_mutex_);
            if (!enabled_.load() || !AppAudioWanted(*owner_)) {
                pcm.resize(kPcmBlockSamples);
                continue;
            }
            if (!AudioRuntime::GetInstance().WriteLocalPlayback(owner_, pcm)) {
                Fail("pcm_write", AudioRuntime::GetInstance().HasLocalPlayback() ? XZ_APP_ERR_IO : XZ_APP_ERR_BUSY);
                break;
            }
            last_write = esp_timer_get_time();
            filled = 0;
            pcm.resize(kPcmBlockSamples);
        }
    }

    static void Worker(void* context) {
        auto& output = *static_cast<AppAudioOutput*>(context);
        try {
            output.Run();
        } catch (const std::bad_alloc&) {
            output.Fail("pcm_allocate", XZ_APP_ERR_MEMORY);
        } catch (...) {
            output.Fail("pcm_exception", XZ_APP_ERR_IO);
        }
        output.running_.store(false);
        vTaskDeleteWithCaps(nullptr);
    }

    AppAudioPlayer* owner_; // 宿主会话身份，不指向 ELF
    const size_t queue_bytes_; // MP3 为 360ms，其他格式为 120ms 的有效 PCM 容量
    bool acquired_ = false; // 受 io_mutex_ 保护的硬件归属
    std::mutex io_mutex_; // 串行化写入与硬件释放，不覆盖文件读取及解码
    StreamBufferHandle_t queue_ = nullptr; // PSRAM 单生产者、单消费者 PCM 队列
    StaticStreamBuffer_t queue_control_ {}; // 随宿主对象存活，使用静态删除接口
    uint8_t* queue_storage_ = nullptr; // 仅宿主在工作线程退出后释放的 PSRAM 存储
    std::atomic<bool> running_ {false}; // 输出线程仍在访问本对象
    std::atomic<bool> enabled_ {false}; // 暂停和硬件恢复闸门
    std::atomic<bool> stopping_ {false}; // 析构取消线程，丢弃尚未输出的数据
    std::atomic<bool> finishing_ {false}; // 正常结束，补齐最终 DMA 块并排空
    std::atomic<bool> drained_ {false}; // PCM 队列和最终 DMA 尾块已排空
    std::atomic<bool> failed_ {false}; // 输出层已记录错误，生产者不再重复报错
    std::optional<PowerNeedHold> power_; // 保持功放，不申请联网
    std::optional<PowerNeedHold> awake_; // 播放期间禁止无操作待机
};

static bool AppAudioRelativePath(const char* path, std::string& result) {
    if (!path) return false;
    const size_t length = strnlen(path, 241);
    if (!length || length > 240) return false;
    result.assign(path, length);
    size_t start = 0;
    while (start < result.size()) {
        const size_t end = result.find('/', start);
        const std::string part = result.substr(start, end == std::string::npos ? end : end - start);
        if (part == "." || part == ".." || !SdIsValidFileName(part.c_str())) return false;
        if (end == std::string::npos) return true;
        start = end + 1;
    }
    return false;
}

static int AppAudioCopy(void* target, uint32_t capacity, const void* source, size_t bytes) {
    if (!target || capacity < sizeof(uint32_t)) return XZ_APP_ERR_INVALID;
    std::memcpy(target, source, std::min<size_t>(capacity, bytes));
    return XZ_APP_OK;
}

static bool AppAudioWaitForeground(AppAudioPlayer& player, AppAudioSource& file, AppAudioOutput& output) {
    while (!player.cancelled.load() && !output.Failed()) {
        if (AppAudioWanted(player)) return true;
        output.Release();
        file.Close();
        AppAudioState(player, XZ_APP_AUDIO_PAUSED);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

static bool AppAudioPrepareOutput(AppAudioPlayer& player, AppAudioSource& file, AppAudioOutput& output) {
    while (AppAudioWaitForeground(player, file, output)) {
        if (!file.Open()) {
            if (!AppAudioWanted(player)) continue;
            AppAudioFailure(player, "file_reopen", XZ_APP_ERR_IO);
            return false;
        }
        if (!BluetoothAudio_ModeReady()) {
            AppAudioState(player, XZ_APP_AUDIO_LOADING);
            if (!BluetoothAudio_WaitModeReady(kBluetoothAudioInitWaitMs, [&player] {
                return AppAudioWanted(player);
            })) {
                if (!AppAudioWanted(player)) continue;
                AppAudioFailure(player, "audio_mode", XZ_APP_ERR_NOT_READY);
                return false;
            }
        }
        // 前一个会话停止后可能仍在归还硬件，只等待一个短收尾窗口。
        const int64_t until = esp_timer_get_time() + 500000;
        bool acquired = false;
        while (AppAudioWanted(player)) {
            acquired = output.Acquire();
            if (output.Failed()) return false;
            if (acquired || esp_timer_get_time() >= until) break;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (!AppAudioWanted(player)) continue;
        if (!acquired) {
            AppAudioFailure(player, "audio_acquire", XZ_APP_ERR_BUSY);
            return false;
        }
        return true;
    }
    return false;
}

static bool AppAudioWritePcm(AppAudioPlayer& player, AppAudioSource& file, AppAudioOutput& output,
                             const std::vector<int16_t>& pcm) {
    const auto* data = reinterpret_cast<const uint8_t*>(pcm.data());
    const size_t bytes = pcm.size() * sizeof(int16_t);
    size_t offset = 0;
    while (offset < bytes && AppAudioPrepareOutput(player, file, output)) {
        offset += output.Queue(data + offset, bytes - offset);
    }
    return offset == bytes;
}

static bool AppAudioDrainOutput(AppAudioPlayer& player, AppAudioSource& file, AppAudioOutput& output) {
    output.Finish();
    while (AppAudioPrepareOutput(player, file, output)) {
        if (output.Drained()) return true;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

static void AppAudioRunWav(AppAudioPlayer& player, AppAudioSource& file, AppAudioOutput& output) {
    AppAudioWav wav;
    const int result = AppWavOpen(AppAudioSource::Read, &file, file.length, wav, file.Streaming());
    if (result != XZ_APP_OK) {
        AppAudioFailure(player, "wav_header", result);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(player.mutex);
        player.status.duration_ms = wav.bytes / 32;
    }
    std::vector<int16_t> pcm;
    uint32_t position = 0;
    while (AppAudioPrepareOutput(player, file, output)) {
        if (position == wav.bytes) {
            if (!file.EndStream(wav.end)) {
                AppAudioFailure(player, "wav_end", XZ_APP_ERR_INVALID);
                break;
            }
            {
                std::lock_guard<std::mutex> lock(player.mutex);
                ++player.status.loops;
                player.status.position_ms = player.status.duration_ms;
            }
            if (!player.loop) {
                if (AppAudioDrainOutput(player, file, output)) AppAudioState(player, XZ_APP_AUDIO_ENDED);
                break;
            }
            position = 0;
        }
        const size_t bytes = std::min<uint32_t>(1280, wav.bytes - position);
        pcm.resize(bytes / sizeof(int16_t));
        if (!AppAudioSource::Read(&file, wav.offset + position, pcm.data(), bytes)) {
            AppAudioFailure(player, "wav_read", XZ_APP_ERR_IO);
            break;
        }
        if (!AppAudioWritePcm(player, file, output, pcm)) break;
        position += bytes;
        {
            std::lock_guard<std::mutex> lock(player.mutex);
            player.status.position_ms = position / 32;
        }
        AppAudioState(player, XZ_APP_AUDIO_PLAYING);
    }
}

struct AppAudioReadContext {
    AppAudioPlayer& player; // 宿主播放与取消状态
    AppAudioSource& file; // 有界文件来源，暂停时可关闭后重开
    AppAudioOutput& output; // 共享音频硬件占用
};

static bool AppAudioReadMp3(void* context, uint64_t position, void* buffer, size_t bytes) {
    auto& input = *static_cast<AppAudioReadContext*>(context);
    return AppAudioWaitForeground(input.player, input.file, input.output) && input.file.Open() &&
        AppAudioSource::Read(&input.file, position, buffer, bytes);
}

static bool AppAudioStreamReady(void* context) {
    auto& input = *static_cast<AppAudioReadContext*>(context);
    return AppAudioWaitForeground(input.player, input.file, input.output);
}

static void AppAudioRunMp3(AppAudioPlayer& player, AppAudioSource& file, AppAudioOutput& output) {
    AppAudioMp3Reader reader;
    AppAudioReadContext input {player, file, output};
    int result = file.Streaming() ? reader.OpenStream(AppAudioSource::ReadMp3Stream, &file) :
        reader.Open(AppAudioReadMp3, &input, file.length);
    if (result != XZ_APP_OK) {
        AppAudioFailure(player, "mp3_open", result);
        return;
    }
    uint64_t played_samples = 0;
    std::vector<int16_t> pcm;
    ESP_LOGI(kAudioTag, "operation=play result=started format=mp3 source=%u loop=%d", player.source, player.loop);
    while (AppAudioPrepareOutput(player, file, output)) {
        {
            std::lock_guard<std::mutex> lock(player.mutex);
            player.status.duration_ms = reader.DurationMs();
        }
        result = reader.Next(pcm);
        if (result == 1) {
            {
                std::lock_guard<std::mutex> lock(player.mutex);
                ++player.status.loops;
                player.status.duration_ms = reader.DurationMs();
                player.status.position_ms = player.status.duration_ms;
            }
            if (!player.loop) {
                if (AppAudioDrainOutput(player, file, output)) AppAudioState(player, XZ_APP_AUDIO_ENDED);
                break;
            }
            uint64_t gap_samples = uint64_t(player.loop_gap_ms) * kAudioRate / 1000;
            while (gap_samples > 0) {
                const size_t samples = static_cast<size_t>(std::min<uint64_t>(gap_samples, kPcmBlockSamples));
                pcm.assign(samples, 0);
                if (!AppAudioWritePcm(player, file, output, pcm)) {
                    return;
                }
                gap_samples -= samples;
            }
            result = reader.Open(AppAudioReadMp3, &input, file.length);
            if (result != XZ_APP_OK) {
                AppAudioFailure(player, "mp3_loop_restart", result);
                break;
            }
            played_samples = 0;
            continue;
        }
        if (result != XZ_APP_OK) {
            AppAudioFailure(player, "mp3_decode", result);
            break;
        }
        if (pcm.empty()) continue;
        if (!AppAudioWritePcm(player, file, output, pcm)) break;
        played_samples += pcm.size();
        {
            std::lock_guard<std::mutex> lock(player.mutex);
            player.status.position_ms = played_samples * 1000 / kAudioRate;
            player.status.duration_ms = reader.DurationMs();
        }
        AppAudioState(player, XZ_APP_AUDIO_PLAYING);
    }
    ESP_LOGI(kAudioTag, "operation=play result=finished format=mp3");
}

static void AppAudioRun(const std::shared_ptr<AppAudioPlayer>& player) {
    AppAudioSource file;
    AppAudioOutput output(player.get());
    AppAudioReadContext input {*player, file, output};
    file.allow_cache = player->format != XZ_APP_AUDIO_MP3;
    if (!AppAudioWaitForeground(*player, file, output)) return;
    if (player->source == XZ_APP_AUDIO_ASSET) {
        size_t base = 0, length = 0;
        if (!AppStoreLocateAsset(player->item, file.path, base, length)) {
            AppAudioFailure(*player, "asset", XZ_APP_ERR_IO);
            return;
        }
        if (player->offset >= length || (player->length && player->length > length - player->offset)) {
            AppAudioFailure(*player, "asset_bounds", XZ_APP_ERR_INVALID);
            return;
        }
        file.base = base + player->offset;
        file.length = player->length ? player->length : length - player->offset;
    } else if (player->source == XZ_APP_AUDIO_URL) {
        if (!file.OpenUrl(player->path.c_str(), AppAudioStreamReady, &input, &player->network_result)) {
            AppAudioFailure(*player, "stream_open", XZ_APP_ERR_IO);
            return;
        }
    } else {
        file.path = std::string(SD_APP_ROOT) + "/" + player->path;
    }
    if (!file.Open()) {
        AppAudioFailure(*player, "file_open", XZ_APP_ERR_IO);
        return;
    }
    if (player->format == XZ_APP_AUDIO_WAV_PCM) {
        AppAudioRunWav(*player, file, output);
        return;
    }
    if (player->format == XZ_APP_AUDIO_MP3) {
        AppAudioRunMp3(*player, file, output);
        return;
    }
    AppAudioOggReader reader;
    int result = reader.Open(AppAudioSource::Read, &file, file.length, 0, file.Streaming());
    if (result != XZ_APP_OK) {
        AppAudioFailure(*player, "ogg_header", result);
        return;
    }
    int opus_error = OPUS_OK;
    std::unique_ptr<OpusDecoder, decltype(&opus_decoder_destroy)> decoder(
        opus_decoder_create(kAudioRate, 1, &opus_error), opus_decoder_destroy);
    if (!decoder || opus_error != OPUS_OK) {
        AppAudioFailure(*player, "decoder_create", XZ_APP_ERR_MEMORY);
        return;
    }
    if (opus_decoder_ctl(decoder.get(), OPUS_SET_GAIN(reader.Gain())) != OPUS_OK) {
        AppAudioFailure(*player, "decoder_gain", XZ_APP_ERR_UNSUPPORTED);
        return;
    }
    uint64_t duration = reader.Duration48k();
    {
        std::lock_guard<std::mutex> lock(player->mutex);
        player->status.duration_ms = duration / 48;
    }
    std::vector<int16_t> pcm(kAudioRate * 120 / 1000);
    uint64_t decoded_48k = 0;
    uint64_t played_samples = 0;
    ESP_LOGI(kAudioTag, "operation=play result=started source=%u loop=%d", player->source, player->loop);
    while (!player->cancelled.load()) {
        if (!AppAudioPrepareOutput(*player, file, output)) break;
        result = reader.Next();
        if (file.Streaming() && reader.Duration48k()) {
            duration = reader.Duration48k();
            std::lock_guard<std::mutex> lock(player->mutex);
            player->status.duration_ms = duration / 48;
        }
        if (result == 1) {
            if (decoded_48k < reader.PreSkip() + duration ||
                reader.FinalGranule() != reader.PreSkip() + duration) {
                AppAudioFailure(*player, "ogg_duration", XZ_APP_ERR_INVALID);
                break;
            }
            if (!file.EndStream()) {
                AppAudioFailure(*player, "ogg_end", XZ_APP_ERR_INVALID);
                break;
            }
            {
                std::lock_guard<std::mutex> lock(player->mutex);
                ++player->status.loops;
                player->status.position_ms = player->status.duration_ms;
            }
            if (!player->loop) {
                if (AppAudioDrainOutput(*player, file, output)) AppAudioState(*player, XZ_APP_AUDIO_ENDED);
                break;
            }
            result = reader.Open(AppAudioSource::Read, &file, file.length, duration);
            if (result != XZ_APP_OK || opus_decoder_ctl(decoder.get(), OPUS_RESET_STATE) != OPUS_OK ||
                opus_decoder_ctl(decoder.get(), OPUS_SET_GAIN(reader.Gain())) != OPUS_OK) {
                AppAudioFailure(*player, "loop_restart", result == XZ_APP_OK ? XZ_APP_ERR_IO : result);
                break;
            }
            decoded_48k = played_samples = 0;
            continue;
        }
        if (result != XZ_APP_OK) {
            AppAudioFailure(*player, "ogg_packet", result);
            break;
        }
        pcm.resize(kAudioRate * 120 / 1000);
        const auto& packet = reader.Packet();
        const int samples = opus_decode(decoder.get(), packet.data(), packet.size(), pcm.data(), pcm.size(), 0);
        if (samples <= 0) {
            AppAudioFailure(*player, "opus_decode", XZ_APP_ERR_INVALID);
            break;
        }
        const uint64_t begin = decoded_48k;
        decoded_48k += uint64_t(samples) * 3;
        const uint64_t keep_begin = std::max<uint64_t>(begin, reader.PreSkip());
        const uint64_t keep_end = duration ? std::min<uint64_t>(decoded_48k, reader.PreSkip() + duration) : decoded_48k;
        if (keep_end <= keep_begin) continue;
        const size_t skip = static_cast<size_t>((keep_begin - begin) / 3);
        const size_t keep = static_cast<size_t>((keep_end - begin) / 3) - skip;
        if (!keep) continue;
        std::memmove(pcm.data(), pcm.data() + skip, keep * sizeof(int16_t));
        pcm.resize(keep);
        if (!AppAudioWritePcm(*player, file, output, pcm)) break;
        played_samples += keep;
        {
            std::lock_guard<std::mutex> lock(player->mutex);
            player->status.position_ms = played_samples * 1000 / kAudioRate;
        }
        AppAudioState(*player, XZ_APP_AUDIO_PLAYING);
    }
    ESP_LOGI(kAudioTag, "operation=play result=finished");
}

static void AppAudioTask(void* context) {
    auto* holder = static_cast<std::shared_ptr<AppAudioPlayer>*>(context);
    auto player = std::move(*holder);
    delete holder;
    try {
        AppAudioRun(player);
    } catch (const std::bad_alloc&) {
        AppAudioFailure(*player, "allocate", XZ_APP_ERR_MEMORY);
    } catch (...) {
        AppAudioFailure(*player, "worker_exception", XZ_APP_ERR_IO);
    }
    player->running.store(false);
    player.reset();
    vTaskDeleteWithCaps(nullptr);
}

std::shared_ptr<AppAudioPlayer> AppAudioCreate(const AppStoreItem& item) {
    auto player = std::shared_ptr<AppAudioPlayer>(new (std::nothrow) AppAudioPlayer);
    if (player) {
        // 资源定位只用安装名与包长度；扫描与安装路径均已回填安装名。
        player->item.installed_name = item.installed_name;
        player->item.size = item.size;
    }
    return player;
}

int AppAudioGetCaps(xz_app_audio_caps_t* result) {
    if (!result) return XZ_APP_ERR_INVALID;
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || codec->output_sample_rate() != kAudioRate || codec->output_channels() != 1)
        return XZ_APP_ERR_UNSUPPORTED;
    const xz_app_audio_caps_t caps {sizeof(caps), XZ_APP_AUDIO_OGG_OPUS | XZ_APP_AUDIO_WAV_PCM | XZ_APP_AUDIO_MP3,
        XZ_APP_AUDIO_ASSET | XZ_APP_AUDIO_SD | XZ_APP_AUDIO_URL, kAudioRate, 1};
    return AppAudioCopy(result, result->struct_size, &caps, sizeof(caps));
}

int AppAudioPlay(std::shared_ptr<AppAudioPlayer>& player, const xz_app_audio_config_t* config,
                 uint32_t loop_gap_ms) {
    if (!player) return XZ_APP_ERR_MEMORY;
    if (!config || config->struct_size < offsetof(xz_app_audio_config_t, length) + sizeof(config->length))
        return XZ_APP_ERR_INVALID;
    const uint32_t flags = config->struct_size >= offsetof(xz_app_audio_config_t, flags) + sizeof(config->flags) ?
        config->flags : 0;
    if (flags & ~XZ_APP_AUDIO_SKIP_IDLE_CHECK) return XZ_APP_ERR_INVALID;
    xz_app_audio_caps_t caps {};
    caps.struct_size = sizeof(caps);
    const int available = AppAudioGetCaps(&caps);
    if (available != XZ_APP_OK) return available;
    if (config->format != XZ_APP_AUDIO_OGG_OPUS && config->format != XZ_APP_AUDIO_WAV_PCM &&
        config->format != XZ_APP_AUDIO_MP3) return XZ_APP_ERR_UNSUPPORTED;
    if (config->source != XZ_APP_AUDIO_ASSET && config->source != XZ_APP_AUDIO_SD &&
        config->source != XZ_APP_AUDIO_URL) return XZ_APP_ERR_INVALID;
    if (loop_gap_ms && (!config->loop || config->format != XZ_APP_AUDIO_MP3 || config->source == XZ_APP_AUDIO_URL))
        return XZ_APP_ERR_INVALID;
    auto next = AppAudioCreate(player->item);
    if (!next) return XZ_APP_ERR_MEMORY;
    if (config->source == XZ_APP_AUDIO_SD &&
        (config->offset || config->length || !AppAudioRelativePath(config->path, next->path))) return XZ_APP_ERR_INVALID;
    if (config->source == XZ_APP_AUDIO_ASSET && config->path) return XZ_APP_ERR_INVALID;
    if (config->source == XZ_APP_AUDIO_URL) {
        if (config->offset || config->length || config->loop || !AppNetworkAudioUrlValid(config->path))
            return XZ_APP_ERR_INVALID;
        next->path = config->path;
    }
    next->format = config->format;
    next->source = config->source;
    next->offset = config->offset;
    next->length = config->length;
    next->loop = config->loop != 0;
    next->loop_gap_ms = loop_gap_ms;
    next->skip_idle_check = (flags & XZ_APP_AUDIO_SKIP_IDLE_CHECK) != 0;
    next->foreground.store(player->foreground.load());
    next->status.state = XZ_APP_AUDIO_LOADING;
    auto* holder = new(std::nothrow) std::shared_ptr<AppAudioPlayer>(next);
    if (!holder) return XZ_APP_ERR_MEMORY;
    next->running.store(true);
    AppAudioStop(player);
    if (FirmwareCreateTask(AppAudioTask, "app_audio", kAudioStackBytes, holder, kAudioPriority, nullptr, tskNO_AFFINITY,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        delete holder;
        ESP_LOGE(kAudioTag, "operation=play stage=task_create result=failed");
        return XZ_APP_ERR_MEMORY;
    }
    player = std::move(next);
    return XZ_APP_OK;
}

int AppAudioPause(const std::shared_ptr<AppAudioPlayer>& player, bool paused) {
    if (!player || !player->running.load() || player->cancelled.load()) return XZ_APP_ERR_NOT_READY;
    player->paused.store(paused);
    return XZ_APP_OK;
}

int AppAudioStop(const std::shared_ptr<AppAudioPlayer>& player) {
    if (!player) return XZ_APP_OK;
    player->cancelled.store(true);
    std::lock_guard<std::mutex> lock(player->mutex);
    player->status.state = XZ_APP_AUDIO_STOPPED;
    player->status.result = XZ_APP_OK;
    return XZ_APP_OK;
}

void AppAudioSetForeground(const std::shared_ptr<AppAudioPlayer>& player, bool foreground) {
    if (player && !foreground && player->source == XZ_APP_AUDIO_URL) AppAudioStop(player);
    if (player) player->foreground.store(foreground);
}

int AppAudioSetVolume(uint32_t volume) {
    if (volume > 100) return XZ_APP_ERR_INVALID;
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec) return XZ_APP_ERR_NOT_READY;
    // 与系统音量键同路径：应用接口运行在内部 RAM 栈的 UI 任务，可直接持久化。
    codec->SetOutputVolume(static_cast<int>(volume));
    return XZ_APP_OK;
}

int AppAudioGetStatus(const std::shared_ptr<AppAudioPlayer>& player, xz_app_audio_status_t* result) {
    if (!player || !result) return XZ_APP_ERR_INVALID;
    xz_app_audio_status_t status;
    {
        std::lock_guard<std::mutex> lock(player->mutex);
        status = player->status;
    }
    if (auto* codec = Board::GetInstance().GetAudioCodec()) status.volume = codec->output_volume();
    return AppAudioCopy(result, result->struct_size, &status, sizeof(status));
}

bool AppAudioBusy(const std::shared_ptr<AppAudioPlayer>& player) {
    return player && player->running.load();
}
