#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
#include <minimp3_ex.h>
#include "app_api.h"

class AppAudioMp3Reader {
public:
    using Read = bool (*)(void*, uint64_t, void*, size_t); // 有界读取，不保留目标缓冲

    AppAudioMp3Reader() = default;
    ~AppAudioMp3Reader();
    AppAudioMp3Reader(const AppAudioMp3Reader&) = delete;
    AppAudioMp3Reader& operator=(const AppAudioMp3Reader&) = delete;

    /** @brief 打开 MP3 区域，不扫描全文件；无时长标签时总时长暂为零 */
    int Open(Read read, void* context, uint64_t size);

    /** @brief 打开顺序网络输入；回调返回字节数、零表示结束、负值表示失败 */
    int OpenStream(int (*read)(void*, void*, size_t), void* context);

    /** @brief 解码为 16kHz 单声道 PCM；结束返回 1，失败返回应用错误码 */
    int Next(std::vector<int16_t>& pcm);

    /** @brief 查询已知总时长，未知时返回零 */
    uint64_t DurationMs() const;

private:
    static size_t ReadBytes(void* buffer, size_t bytes, void* context);
    static int SeekBytes(uint64_t position, void* context);
    void ConfigureFilter();
    void Resample(std::vector<int16_t>& pcm);
    int StreamFrame(mp3d_sample_t* frame, mp3dec_frame_info_t& info);

    static constexpr int kTaps = 32;
    static constexpr int kPhases = 64;
    mp3dec_ex_t decoder_ {}; // 解码器及单帧 PCM，生命周期独立于文件句柄
    mp3dec_io_t io_ {}; // 回调地址必须在解码期间保持有效
    Read read_ = nullptr; // 音频区域读取入口
    void* context_ = nullptr; // 调用方持有的文件与生命周期上下文
    uint64_t size_ = 0; // 音频区域字节数
    uint64_t offset_ = 0; // 解码器回调的下一读取位置
    uint64_t input_samples_ = 0; // 去除已知编码延迟后累计解码的单声道样本数
    uint64_t next_sample_ = 0; // 输出位置对应的输入采样位置，分母固定为 16000
    uint64_t buffer_base_ = 0; // mono_ 首样本在输入流中的绝对位置
    std::vector<int16_t> mono_; // 保留滤波所需历史及至多一帧输入
    std::vector<float> filter_; // 按输入采样率生成的归一化低通系数
    bool io_failed_ = false; // 回调读取或定位失败，与正常文件结尾区分
    bool ended_ = false; // 解码结束，允许滤波器补齐尾部输出
    int (*stream_read_)(void*, void*, size_t) = nullptr; // 宿主顺序输入
    std::vector<uint8_t> stream_; // 流式解码至多 16KiB 输入窗口
    size_t stream_used_ = 0; // 窗口有效字节数
    uint32_t stream_skipped_ = 0; // 连续未解码数据，限制无效流扫描
    bool stream_eof_ = false; // 网络正文已完整接收
};
