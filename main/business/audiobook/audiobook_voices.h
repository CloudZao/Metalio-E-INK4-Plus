#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct AudiobookVoice {
    std::string per;   // 百度发音人编码
    std::string name;  // 中文音色名称
};

struct AudiobookVoiceCatalog {
    std::vector<AudiobookVoice> voices; // 一次拉取的不可变音色快照
};

enum class AudiobookVoiceLoadState : uint8_t {
    Idle = 0,
    Loading,
    Ready,
    Failed,
};

inline constexpr const char* kAudiobookDefaultPer = "4176"; // 默认音色编码
inline constexpr const char* kAudiobookDefaultVoiceName = "度有为-磁性男声"; // 默认音色显示名

inline constexpr int kAudiobookSpeedMin = 0;
inline constexpr int kAudiobookSpeedMax = 15;
inline constexpr int kAudiobookSpeedDefault = 5;

inline constexpr size_t kAudiobookMaxTextChars = 900; // 单次合成的 Unicode 字符上限

/** @brief 取得当前快照；未就绪时返回空 shared_ptr */
std::shared_ptr<const AudiobookVoiceCatalog> AudiobookVoiceGetCatalog();

/** @brief 当前音色表加载状态 */
AudiobookVoiceLoadState AudiobookVoiceGetLoadState();

/** @brief 最近一次拉取失败原因 */
std::string AudiobookVoiceLastError();

/**
 * @brief 若尚未 Ready，则异步 GET 拉取音色表；已在 Loading 时只登记回调。
 * @param on_done 完成（成功或失败）后回调；可空。已 Ready 且非 force 时在调用方线程同步回调。
 * @param force 为 true 时即使已 Ready 也重新拉取
 */
bool AudiobookVoiceEnsureLoaded(std::function<void()> on_done = nullptr, bool force = false);
