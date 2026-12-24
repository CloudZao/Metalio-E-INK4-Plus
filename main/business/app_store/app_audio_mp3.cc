#include <algorithm>
#include <cmath>
#include <cstring>
#include "app_audio_mp3.h"

AppAudioMp3Reader::~AppAudioMp3Reader() {
    mp3dec_ex_close(&decoder_);
}

size_t AppAudioMp3Reader::ReadBytes(void* buffer, size_t bytes, void* context) {
    auto& reader = *static_cast<AppAudioMp3Reader*>(context);
    const size_t count = static_cast<size_t>(std::min<uint64_t>(bytes, reader.size_ - reader.offset_));
    if (count && !reader.read_(reader.context_, reader.offset_, buffer, count)) {
        reader.io_failed_ = true;
        return bytes + 1; // minimp3 将超出请求容量的返回值识别为 I/O 错误
    }
    reader.offset_ += count;
    return count;
}

int AppAudioMp3Reader::SeekBytes(uint64_t position, void* context) {
    auto& reader = *static_cast<AppAudioMp3Reader*>(context);
    if (position > reader.size_) {
        reader.io_failed_ = true;
        return -1;
    }
    reader.offset_ = position;
    return 0;
}

int AppAudioMp3Reader::Open(Read read, void* context, uint64_t size) {
    stream_read_ = nullptr;
    stream_.clear();
    mp3dec_ex_close(&decoder_);
    decoder_ = {};
    read_ = read;
    context_ = context;
    size_ = size;
    offset_ = input_samples_ = next_sample_ = buffer_base_ = 0;
    io_failed_ = ended_ = false;
    mono_.clear();
    if (!read || !size) return XZ_APP_ERR_INVALID;
    io_ = {ReadBytes, this, SeekBytes, this};
    const int result = mp3dec_ex_open_cb(&decoder_, &io_, MP3D_DO_NOT_SCAN);
    if (io_failed_ || result == MP3D_E_IOERROR) return XZ_APP_ERR_IO;
    if (result == MP3D_E_MEMORY) return XZ_APP_ERR_MEMORY;
    if (result || decoder_.info.layer != 3 || decoder_.info.hz < 8000 || decoder_.info.hz > 48000 ||
        (decoder_.info.channels != 1 && decoder_.info.channels != 2)) return XZ_APP_ERR_INVALID;
    ConfigureFilter();
    return XZ_APP_OK;
}

int AppAudioMp3Reader::OpenStream(int (*read)(void*, void*, size_t), void* context) {
    mp3dec_ex_close(&decoder_);
    decoder_ = {};
    stream_read_ = read;
    context_ = context;
    input_samples_ = next_sample_ = buffer_base_ = 0;
    ended_ = io_failed_ = stream_eof_ = false;
    stream_used_ = 0;
    stream_skipped_ = 0;
    mono_.clear();
    stream_.resize(16384);
    if (!read) return XZ_APP_ERR_INVALID;
    // ID3v2 可以远大于输入窗口，逐块跳过而不缓存封面。
    while (stream_used_ < 10) {
        const int count = read(context, stream_.data() + stream_used_, 10 - stream_used_);
        if (count <= 0 || size_t(count) > 10 - stream_used_) return XZ_APP_ERR_IO;
        stream_used_ += count;
    }
    if (std::memcmp(stream_.data(), "ID3", 3) == 0) {
        if ((stream_[6] | stream_[7] | stream_[8] | stream_[9]) & 128) return XZ_APP_ERR_INVALID;
        uint32_t remaining = uint32_t(stream_[6]) << 21 | uint32_t(stream_[7]) << 14 |
            uint32_t(stream_[8]) << 7 | stream_[9];
        if (stream_[3] == 4 && (stream_[5] & 16)) remaining += 10;
        while (remaining) {
            const size_t bytes = std::min<size_t>(stream_.size(), remaining);
            const int count = read(context, stream_.data(), bytes);
            if (count <= 0 || size_t(count) > bytes) return XZ_APP_ERR_IO;
            remaining -= count;
        }
        stream_used_ = 0;
    }
    mp3dec_init(&decoder_.mp3d);
    return XZ_APP_OK;
}

int AppAudioMp3Reader::StreamFrame(mp3d_sample_t* frame, mp3dec_frame_info_t& info) {
    for (;;) {
        // 已同步的 MP3 帧至多约 3KiB；保留下一帧所需数据即可解码，避免每帧等待网络填满窗口。
        const size_t minimum = decoder_.info.hz ? 4096 : stream_.size();
        while (!stream_eof_ && stream_used_ < minimum) {
            const size_t bytes = stream_.size() - stream_used_;
            const int count = stream_read_(context_, stream_.data() + stream_used_, bytes);
            if (count < 0 || size_t(count) > bytes) return XZ_APP_ERR_IO;
            if (!count) stream_eof_ = true;
            else stream_used_ += count;
        }
        if (stream_eof_ && stream_used_ >= 128 &&
            !std::memcmp(stream_.data() + stream_used_ - 128, "TAG", 3)) {
            stream_used_ -= 128;
        }
        if (!stream_used_) return 0;
        const int samples = mp3dec_decode_frame(&decoder_.mp3d, stream_.data(), stream_used_, frame, &info);
        if (info.frame_bytes <= 0 || size_t(info.frame_bytes) > stream_used_) return XZ_APP_ERR_INVALID;
        stream_used_ -= info.frame_bytes;
        std::memmove(stream_.data(), stream_.data() + info.frame_bytes, stream_used_);
        if (samples) {
            stream_skipped_ = 0;
            return samples * info.channels;
        }
        stream_skipped_ += info.frame_bytes;
        if (stream_skipped_ > 256 * 1024) return XZ_APP_ERR_INVALID;
        if (stream_eof_ && !stream_used_) return XZ_APP_ERR_INVALID;
    }
}

void AppAudioMp3Reader::ConfigureFilter() {
    filter_.clear();
    if (decoder_.info.hz == 16000) return;
    filter_.resize(kPhases * kTaps);
    constexpr float pi = 3.14159265358979323846f;
    // 窗化 sinc 在降采样前抑制混叠，预留有限长度滤波器的过渡带。
    const float cutoff = 0.9f * std::min(1.0f, 16000.0f / decoder_.info.hz);
    for (int phase = 0; phase < kPhases; ++phase) {
        float sum = 0;
        for (int tap = 0; tap < kTaps; ++tap) {
            const float x = tap - (kTaps / 2 - 1) - float(phase) / kPhases;
            const float sinc = std::abs(x) < 1e-6f ? cutoff : std::sin(pi * cutoff * x) / (pi * x);
            const float window = 0.5f + 0.5f * std::cos(pi * x / (kTaps / 2));
            const float value = sinc * window;
            filter_[phase * kTaps + tap] = value;
            sum += value;
        }
        for (int tap = 0; tap < kTaps; ++tap) {
            filter_[phase * kTaps + tap] /= sum;
        }
    }
}

void AppAudioMp3Reader::Resample(std::vector<int16_t>& pcm) {
    // 跨帧保留历史与整数相位；仅在文件结束时以零补齐滤波器尾部。
    uint64_t center = next_sample_ / 16000;
    uint32_t fraction = next_sample_ % 16000;
    const uint32_t step = decoder_.info.hz / 16000;
    const uint32_t remainder = decoder_.info.hz % 16000;
    const uint64_t limit = ended_ ? input_samples_ :
        (input_samples_ > kTaps / 2 ? input_samples_ - kTaps / 2 : 0);
    if (center < limit) {
        const uint64_t distance = (limit - center) * 16000 - fraction;
        pcm.reserve((distance + decoder_.info.hz - 1) / decoder_.info.hz);
    }
    while (center < limit) {
        const size_t phase = fraction * kPhases / 16000;
        const float* coefficients = filter_.data() + phase * kTaps;
        const int64_t first = static_cast<int64_t>(center) - (kTaps / 2 - 1);
        // 每个输出采样只裁剪一次有效区间，内层保留原有浮点累加顺序。
        const int begin = static_cast<int>(std::max<int64_t>(0, static_cast<int64_t>(buffer_base_) - first));
        const int end = static_cast<int>(std::min<int64_t>(kTaps, static_cast<int64_t>(input_samples_) - first));
        float value = 0;
        if (begin < end) {
            const int16_t* input = mono_.data() + static_cast<size_t>(first + begin - buffer_base_);
            for (int tap = begin; tap < end; ++tap) {
                value += *input++ * coefficients[tap];
            }
        }
        pcm.push_back(static_cast<int16_t>(std::clamp(std::lround(value), -32768L, 32767L)));
        center += step;
        fraction += remainder;
        if (fraction >= 16000) {
            fraction -= 16000;
            ++center;
        }
    }
    next_sample_ = center * 16000 + fraction;
    const uint64_t discard_until = std::min(input_samples_, center > kTaps / 2 ? center - kTaps / 2 : 0);
    if (discard_until > buffer_base_) {
        mono_.erase(mono_.begin(), mono_.begin() + static_cast<size_t>(discard_until - buffer_base_));
        buffer_base_ = discard_until;
    }
}

int AppAudioMp3Reader::Next(std::vector<int16_t>& pcm) {
    pcm.clear();
    if (ended_) return 1;
    mp3d_sample_t* frame = nullptr;
    mp3dec_frame_info_t info {};
    mp3d_sample_t stream_frame[MINIMP3_MAX_SAMPLES_PER_FRAME];
    size_t samples;
    if (stream_read_) {
        const int count = StreamFrame(stream_frame, info);
        if (count < 0) return count;
        samples = count;
        frame = stream_frame;
        if (samples && !decoder_.info.hz) {
            if (info.layer != 3 || info.hz < 8000 || info.hz > 48000 ||
                (info.channels != 1 && info.channels != 2)) return XZ_APP_ERR_UNSUPPORTED;
            decoder_.info = info;
            ConfigureFilter();
        }
    } else {
        samples = mp3dec_ex_read_frame(&decoder_, &frame, &info, MINIMP3_MAX_SAMPLES_PER_FRAME);
    }
    if (io_failed_ || decoder_.last_error == MP3D_E_IOERROR) return XZ_APP_ERR_IO;
    if (decoder_.last_error) return XZ_APP_ERR_INVALID;
    if (!samples) {
        if (!input_samples_ || (decoder_.detected_samples && decoder_.cur_sample < decoder_.detected_samples)) {
            return XZ_APP_ERR_INVALID;
        }
        ended_ = true;
    } else {
        if (info.layer != 3 || info.hz != decoder_.info.hz || info.channels != decoder_.info.channels ||
            samples % info.channels) return XZ_APP_ERR_UNSUPPORTED;
        const size_t previous = mono_.size();
        const size_t count = samples / info.channels;
        mono_.resize(previous + count);
        int16_t* destination = mono_.data() + previous;
        if (info.channels == 1) {
            std::memcpy(destination, frame, count * sizeof(int16_t));
        } else {
            for (size_t i = 0; i < count; ++i) {
                destination[i] = static_cast<int16_t>((int32_t(frame[2 * i]) + frame[2 * i + 1]) / 2);
            }
        }
        input_samples_ += samples / info.channels;
    }
    if (decoder_.info.hz == 16000) {
        pcm.swap(mono_);
        mono_.clear();
    } else {
        Resample(pcm);
    }
    return ended_ && pcm.empty() ? 1 : XZ_APP_OK;
}

uint64_t AppAudioMp3Reader::DurationMs() const {
    if (ended_) return input_samples_ * 1000 / decoder_.info.hz;
    if (!decoder_.info.hz || !decoder_.info.channels) return 0;
    return decoder_.samples * 1000 / decoder_.info.channels / decoder_.info.hz;
}
