#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "sd_files.h"
#include "ap_transfer.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "boards/common/storage/sd_access.h"
#include "business/reader/book_library.h"
#include "business/reader/book_session.h"
#include "business/wallpaper/image_file_write.h"
#include "infra/storage/sd_data_layout.h"

static bool SdFilesUnderMount(const char* path) {
    if (path == nullptr) {
        return false;
    }
    const size_t mount = std::strlen(SD_MOUNT_POINT);
    if (std::strncmp(path, SD_MOUNT_POINT, mount) != 0) {
        return false;
    }
    if (path[mount] == '\0') {
        return true;
    }
    return path[mount] == '/' && SdIsValidRelativePath(path + mount + 1, SD_WEB_PATH_CAPACITY - 1);
}

static bool SdFilesJoinChild(char* out, size_t capacity, const char* parent, const char* name) {
    if (!SdFilesUnderMount(parent) || !SdFileIsValidName(name)) {
        return false;
    }
    const int written = std::snprintf(out, capacity, "%s/%s", parent, name);
    if (written < 0 || static_cast<size_t>(written) >= capacity) {
        return false;
    }
    return std::strlen(out) - std::strlen(SD_MOUNT_POINT) < SD_WEB_PATH_CAPACITY;
}

static bool SdFilesStopped(const std::atomic<bool>* stop) {
    return stop != nullptr && stop->load();
}

static bool SdFilesBooksPath(const char* path) {
    return std::strcmp(path, SD_PATH_BOOKS) == 0 ||
           std::strncmp(path, SD_PATH_BOOKS "/", sizeof(SD_PATH_BOOKS)) == 0;
}

static bool SdFilesDeleteStopped(const std::atomic<bool>* stop, bool bookshelf) {
    return SdFilesStopped(stop) || (bookshelf && SdAccessIsQuiescing());
}

static bool SdFilesDeleteError(const char* stage, int error) {
    if (error == EBUSY) {
        ESP_LOGW("SdFiles", "operation=delete stage=%s errno=%d", stage, error);
    } else {
        ESP_LOGE("SdFiles", "operation=delete stage=%s errno=%d", stage, error);
    }
    errno = error;
    return false;
}

static bool SdFilesDeleteTree(char* path, size_t capacity, bool recursive, uint32_t& deleted,
                              const std::atomic<bool>* stop, bool bookshelf) {
    const size_t root_len = std::strlen(path);
    unsigned depth = 0;
    while (true) {
        if (SdFilesDeleteStopped(stop, bookshelf)) {
            return false;
        }
        if (bookshelf && depth > 8) {
            return SdFilesDeleteError("depth", ELOOP);
        }
        struct stat st;
        const bool exists = stat(path, &st) == 0;
        if (!exists && (!bookshelf || !recursive || errno != ENOENT)) {
            return SdFilesDeleteError("stat", errno);
        }
        if (exists && S_ISDIR(st.st_mode) && recursive) {
            DIR* dir = opendir(path);
            if (dir == nullptr) {
                return SdFilesDeleteError("opendir", errno);
            }
            bool child = false;
            int error = 0;
            unsigned visited = 0;
            const size_t len = std::strlen(path);
            const bool books_directory = SdFilesBooksPath(path);
            while (!SdFilesDeleteStopped(stop, bookshelf)) {
                errno = 0;
                dirent* entry = readdir(dir);
                if (entry == nullptr) {
                    error = errno;
                    break;
                }
                if ((++visited & 15u) == 0) {
                    vTaskDelay(1);
                }
                if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) {
                    continue;
                }
                if (bookshelf && !SdIsValidFileName(entry->d_name)) {
                    error = EINVAL;
                    break;
                }
                const size_t n = std::strlen(entry->d_name);
                if (len + 1 + n >= capacity) {
                    error = ENAMETOOLONG;
                    break;
                }
                // 先删除书籍，由阅读模块保留记录，再处理其余文件和子目录。
                const bool book = books_directory && entry->d_type != DT_DIR &&
                                  DetectFormatByPath(entry->d_name) != BookFormat::kUnknown;
                if (!child || book) {
                    path[len] = '/';
                    std::memcpy(path + len + 1, entry->d_name, n + 1);
                    child = true;
                }
                if (!books_directory || book) {
                    break;
                }
            }
            if (closedir(dir) != 0 && error == 0) {
                error = errno;
            }
            if (SdFilesDeleteStopped(stop, bookshelf)) {
                return false;
            }
            if (error != 0) {
                return SdFilesDeleteError("directory", error);
            }
            if (child) {
                ++depth;
                continue;
            }
        }
        if (SdFilesDeleteStopped(stop, bookshelf)) {
            return false;
        }
        if (exists) {
            bool removed = true;
            if (S_ISDIR(st.st_mode)) {
                if (bookshelf && !recursive) {
                    return SdFilesDeleteError("type", EINVAL);
                }
                removed = rmdir(path) == 0 || (bookshelf && errno == ENOENT);
            } else if (bookshelf && !S_ISREG(st.st_mode)) {
                removed = true;
            } else if (std::strncmp(path, SD_PATH_BOOKS "/", sizeof(SD_PATH_BOOKS)) == 0 &&
                       DetectFormatByPath(path) != BookFormat::kUnknown) {
                removed = BookSession::DeleteFile(path);
            } else if (std::strncmp(path, SD_PATH_WALLPAPER "/", sizeof(SD_PATH_WALLPAPER)) == 0) {
                removed = WallpaperDeleteWallpaperFile(path);
            } else {
                bool preserved = false;
                removed = SdDataPreserveOrphanBookSidecar(path, preserved) &&
                          (preserved || unlink(path) == 0 || (bookshelf && errno == ENOENT));
            }
            if (!removed) {
                return SdFilesDeleteError("remove", errno ? errno : EIO);
            }
            ++deleted;
        }
        if (std::strlen(path) == root_len) {
            return true;
        }
        *std::strrchr(path, '/') = '\0';
        --depth;
        vTaskDelay(1);
    }
}

SdFileStatus SdFileRelocate(const char* path, const char* destination) {
    if (!SdFilesUnderMount(path) || !SdFilesUnderMount(destination) ||
        !std::strcmp(path, SD_MOUNT_POINT) || !std::strcmp(destination, SD_MOUNT_POINT)) {
        return SdFileStatus::Invalid;
    }
    const size_t length = std::strlen(path);
    if (strncasecmp(destination, path, length) == 0 && destination[length] == '/') {
        return SdFileStatus::Invalid;
    }
    if (!SdCardManager::GetInstance().IsMounted()) {
        return SdFileStatus::NotReady;
    }
    ApTransferFileOperationGuard guard;
    if (ApTransferPathBusy(path) || ApTransferPathBusy(destination)) {
        return SdFileStatus::Busy;
    }
    struct stat st;
    if (stat(destination, &st) == 0) {
        return SdFileStatus::Exists;
    }
    if (errno != ENOENT) {
        return SdFileStatus::Failed;
    }
    if (!BookSession::RelocateLibraryPath(path, destination)) {
        if (errno == EBUSY) {
            return SdFileStatus::Busy;
        }
        if (errno == EEXIST) {
            return SdFileStatus::Exists;
        }
        return SdFileStatus::Failed;
    }
    InvalidateBookLibraryCache();
    return SdFileStatus::Ok;
}

bool SdFileIsTransferName(const char* name) {
    return name != nullptr && strncasecmp(name, ".cz-", 4) == 0;
}

bool SdFileIsValidName(const char* name) {
    return SdIsValidFileName(name) && !SdFileIsTransferName(name);
}

static int SdFilesCompareEntries(const void* left, const void* right) {
    const auto* a = static_cast<const SdFileEntry*>(left);
    const auto* b = static_cast<const SdFileEntry*>(right);
    if (a->directory != b->directory) {
        return a->directory ? -1 : 1;
    }
    return strcasecmp(a->name, b->name);
}

SdFileStatus SdFileList(const char* directory, SdFileEntry* items, int capacity, int* count, bool* truncated,
                       const std::atomic<bool>* stop) {
    if (count != nullptr) {
        *count = 0;
    }
    if (truncated != nullptr) {
        *truncated = false;
    }
    if (!SdFilesUnderMount(directory) || items == nullptr || count == nullptr || capacity < 1) {
        return SdFileStatus::Invalid;
    }
    if (!SdCardManager::GetInstance().IsMounted()) {
        return SdFileStatus::NotReady;
    }
    ApTransferFileOperationGuard guard;
    DIR* dir = opendir(directory);
    if (dir == nullptr) {
        return SdFileStatus::Missing;
    }
    int found = 0;
    bool overflow = false;
    bool failed = false;
    const int limit = std::min(capacity, kSdFileListMax);
    while (true) {
        if (SdFilesStopped(stop)) {
            failed = true;
            break;
        }
        errno = 0;
        dirent* entry = readdir(dir);
        if (entry == nullptr) {
            failed = errno != 0;
            break;
        }
        if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0 ||
            SdFileIsTransferName(entry->d_name)) {
            continue;
        }
        if (found >= limit) {
            overflow = true;
            break;
        }
        const size_t name_len = std::strlen(entry->d_name);
        if (name_len == 0 || name_len >= sizeof(items[found].name)) {
            overflow = true;
            continue;
        }
        char child[SD_FILE_PATH_CAPACITY];
        const int written = std::snprintf(child, sizeof(child), "%s/%s", directory, entry->d_name);
        if (written < 0 || static_cast<size_t>(written) >= sizeof(child)) {
            overflow = true;
            continue;
        }
        struct stat st;
        if (stat(child, &st) != 0) {
            failed = true;
            break;
        }
        std::memcpy(items[found].name, entry->d_name, name_len + 1);
        items[found].directory = S_ISDIR(st.st_mode);
        items[found].size = items[found].directory ? 0 : static_cast<uint64_t>(st.st_size);
        ++found;
    }
    if (closedir(dir) != 0) {
        failed = true;
    }
    if (failed) {
        return SdFileStatus::Failed;
    }
    std::qsort(items, static_cast<size_t>(found), sizeof(SdFileEntry), SdFilesCompareEntries);
    *count = found;
    if (truncated != nullptr) {
        *truncated = overflow;
    }
    return SdFileStatus::Ok;
}

SdFileStatus SdFileMakeDir(const char* parent, const char* name) {
    char path[SD_FILE_PATH_CAPACITY];
    if (!SdFilesJoinChild(path, sizeof(path), parent, name)) {
        return SdFileStatus::Invalid;
    }
    if (!SdCardManager::GetInstance().IsMounted()) {
        return SdFileStatus::NotReady;
    }
    ApTransferFileOperationGuard guard;
    if (ApTransferPathBusy(path)) {
        return SdFileStatus::Busy;
    }
    if (mkdir(path, 0775) != 0) {
        return SdFileStatus::Failed;
    }
    return SdFileStatus::Ok;
}

SdFileStatus SdFileDelete(const char* path, bool recursive, uint32_t* deleted, const std::atomic<bool>* stop,
                          SdFileDeletePolicy policy) {
    if (deleted != nullptr) {
        *deleted = 0;
    }
    if (!SdFilesUnderMount(path) || std::strcmp(path, SD_MOUNT_POINT) == 0) {
        return SdFileStatus::Invalid;
    }
    const bool bookshelf = policy == SdFileDeletePolicy::Bookshelf;
    if (bookshelf && std::strncmp(path, SD_PATH_BOOKS "/", sizeof(SD_PATH_BOOKS)) != 0) {
        return SdFileStatus::Invalid;
    }
    if (!SdCardManager::GetInstance().IsMounted()) {
        return SdFileStatus::NotReady;
    }
    ApTransferFileOperationGuard guard;
    if (ApTransferPathBusy(path)) {
        return SdFileStatus::Busy;
    }
    char buffer[SD_FILE_PATH_CAPACITY];
    if (std::snprintf(buffer, sizeof(buffer), "%s", path) >= static_cast<int>(sizeof(buffer))) {
        return SdFileStatus::Invalid;
    }
    uint32_t removed = 0;
    const bool ok = SdFilesDeleteTree(buffer, sizeof(buffer), recursive, removed, stop, bookshelf);
    if (removed > 0) {
        InvalidateBookLibraryCache();
    }
    if (deleted != nullptr) {
        *deleted = removed;
    }
    if (ok) {
        return SdFileStatus::Ok;
    }
    return removed > 0 ? SdFileStatus::Partial : SdFileStatus::Failed;
}

SdFileStatus SdFileRename(const char* path, const char* name) {
    if (!SdFilesUnderMount(path) || std::strcmp(path, SD_MOUNT_POINT) == 0) {
        return SdFileStatus::Invalid;
    }
    char parent[SD_FILE_PATH_CAPACITY];
    if (std::snprintf(parent, sizeof(parent), "%s", path) >= static_cast<int>(sizeof(parent))) {
        return SdFileStatus::Invalid;
    }
    char* slash = std::strrchr(parent, '/');
    if (slash == nullptr) {
        return SdFileStatus::Invalid;
    }
    *slash = '\0';
    char destination[SD_FILE_PATH_CAPACITY];
    if (!SdFilesJoinChild(destination, sizeof(destination), parent, name)) {
        return SdFileStatus::Invalid;
    }
    return SdFileRelocate(path, destination);
}

SdFileStatus SdFileMove(const char* path, const char* destination_dir) {
    if (!SdFilesUnderMount(path) || !SdFilesUnderMount(destination_dir) || std::strcmp(path, SD_MOUNT_POINT) == 0) {
        return SdFileStatus::Invalid;
    }
    const char* base = std::strrchr(path, '/');
    base = base != nullptr ? base + 1 : path;
    char destination[SD_FILE_PATH_CAPACITY];
    if (!SdFilesJoinChild(destination, sizeof(destination), destination_dir, base)) {
        return SdFileStatus::Invalid;
    }
    return SdFileRelocate(path, destination);
}
