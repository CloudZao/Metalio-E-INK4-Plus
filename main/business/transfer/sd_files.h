#pragma once

#include <atomic>
#include <cstdint>
#include "infra/storage/sd_paths.h"

constexpr int kSdFileListMax = 200; // 与网页文件页单次列出的上限一致

enum class SdFileStatus : uint8_t {
    Ok,
    NotReady, // 内存卡未挂载
    Invalid,
    Missing,
    Busy, // 热点正在上传该路径
    Exists,
    Failed,
    Memory,
    Partial, // 删除中断，deleted 为已删除数量
};

enum class SdFileDeletePolicy : uint8_t {
    Default,
    Bookshelf, // 仅书库子路径，递归深度不超过 8；已不存在的目录条目视为成功
};

struct SdFileEntry {
    char name[SD_FILE_NAME_CAPACITY];
    uint64_t size = 0;
    bool directory = false;
};

/** @brief 识别热点上传使用的临时文件名。 */
bool SdFileIsTransferName(const char* name);

/** @brief 检查可供文件管理使用的文件名。 */
bool SdFileIsValidName(const char* name);

/**
 * @brief 列出目录，文件夹在前，名称不区分大小写。
 * @note 跳过 .cz- 传输临时名。items 由调用方提供，容量不超过 kSdFileListMax。
 */
SdFileStatus SdFileList(const char* directory, SdFileEntry* items, int capacity, int* count, bool* truncated,
                       const std::atomic<bool>* stop = nullptr);

/** @brief 在目录下新建文件夹。名称规则与网页文件页相同。 */
SdFileStatus SdFileMakeDir(const char* parent, const char* name);

/**
 * @brief 删除文件或目录。书籍和壁纸走各自的删除，以保留阅读记录和壁纸数据。
 * @param stop 非空且变为 true 时停止继续删除；已有删除结果时返回 Partial。
 * @param policy 书架策略保留书库边界、深度限制及介质切换取消规则。
 */
SdFileStatus SdFileDelete(const char* path, bool recursive, uint32_t* deleted, const std::atomic<bool>* stop,
                          SdFileDeletePolicy policy = SdFileDeletePolicy::Default);

/** @brief 按完整路径移动文件或目录并同步关联数据，不覆盖已有目标。 */
SdFileStatus SdFileRelocate(const char* path, const char* destination);

/** @brief 同一目录内改名，并带走书籍附带数据。 */
SdFileStatus SdFileRename(const char* path, const char* name);

/** @brief 移动到目标目录，不能移入自身或子目录。 */
SdFileStatus SdFileMove(const char* path, const char* destination_dir);
