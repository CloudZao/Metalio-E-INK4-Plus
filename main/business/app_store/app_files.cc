#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <vector>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#ifdef ESP_PLATFORM
#include <sdkconfig.h>
#endif
#include "app_files.h"
#include "app_store.h"
#include "boards/common/storage/sd_access.h"
#include "business/reader/book_library.h"
#include "business/transfer/sd_files.h"
#include "infra/storage/sd_file_commit.h"
#include "infra/storage/sd_paths.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/system_state.h"

static constexpr const char* TAG = "AppFiles";
struct AppFileJob {
    std::atomic<bool> cancelled {false}; // 取消不销毁工作任务持有的数据
    std::atomic<bool> running {true}; // 包含文件关闭及临时文件清理
    std::mutex mutex; // 仅保护结果快照，不跨文件 I/O 持有
    uint32_t id = 0; // 本次会话不复用
    uint32_t operation = 0; // xz_app_file_operation_t
    uint32_t flags = 0; // 写入方式
    uint32_t length = 0; // 本次读写容量
    uint32_t cursor = 0; // 目录起始游标
    uint64_t offset = 0; // 文件读写位置
    std::string path; // 已校验的相对路径
    std::string destination; // 已校验的目标路径
    std::vector<uint8_t> data; // 已复制的写入内容或读取结果
    std::vector<xz_app_file_entry_t> entries; // 至多一页属性结果
    xz_app_file_status_t status {sizeof(status), XZ_APP_FILE_RUNNING}; // mutex 保护
    bool books = false; // 路径相对共享书库
    bool exclusive = false; // 已预留串行文件访问
    bool visible = true; // UI 线程撤销后不可再读取句柄
};

struct AppFiles {
    std::string root; // 已安装应用的绝对目录，不输出日志
    bool closed = false; // 仅 UI 线程修改
    uint32_t next_id = 0; // 仅 UI 线程修改
    std::shared_ptr<AppFileJob> job; // 最后一个任务，运行中不替换
    std::atomic<bool> exclusive {false}; // 文件读写、重命名、删除与下载互斥
};

struct AppFileWork {
    std::shared_ptr<AppFiles> owner; // 不引用界面或 ELF
    std::shared_ptr<AppFileJob> job; // 工作期间持有输入及结果
};

static std::atomic<unsigned> s_file_workers {0};

static bool FilesUnavailable() {
    const auto phase = SystemState::GetInstance().Phase();
    return phase == SystemPhase::Updating || phase == SystemPhase::Restarting || SdAccessIsQuiescing();
}

static int FileError() {
    if (errno == ENOENT) return XZ_APP_ERR_NOT_FOUND;
    if (errno == EEXIST || errno == ENOTEMPTY) return XZ_APP_ERR_EXISTS;
    if (errno == EISDIR || errno == ENOTDIR) return XZ_APP_ERR_INVALID;
    if (errno == ENOSPC || errno == EFBIG) return XZ_APP_ERR_LIMIT;
    return XZ_APP_ERR_IO;
}

static bool FilePath(const char* input, std::string& output, bool root_allowed, bool books) {
    if (!input) return false;
    const size_t length = strnlen(input, 241);
    if (!length) {
        output.clear();
        return root_allowed;
    }
    if (length > 240 || !SdIsValidRelativePath(input, 240)) return false;
    output.assign(input, length);
    size_t start = 0;
    do {
        const size_t end = output.find('/', start);
        std::string part = output.substr(start, end == std::string::npos ? end : end - start);
        if (books && (part.front() == ' ' || !SdFileIsValidName(part.c_str()))) return false;
        for (char& c : part) {
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        }
        // 宿主事务文件不属于 ELF 可管理的用户内容。
        if (part.starts_with(".xz-") || part.ends_with(".cloud-backup")) return false;
        if (end == std::string::npos) break;
        start = end + 1;
    } while (start < output.size());
    return true;
}

static bool ResolveFilePath(const char* input, std::string& relative, bool root_allowed, bool& books) {
    static constexpr char prefix[] = "books:/";
    books = input && std::strncmp(input, prefix, sizeof(prefix) - 1) == 0;
    return FilePath(books ? input + sizeof(prefix) - 1 : input, relative, root_allowed, books);
}

static std::string FileAbsolute(const AppFiles& state, const std::string& path, bool books) {
    if (books) return path.empty() ? SD_PATH_BOOKS : SD_PATH_BOOKS "/" + path;
    return path.empty() ? state.root : state.root + "/" + path;
}

static bool UserObject(const std::string& relative, const struct stat& info, bool books) {
    // 安装根目录的文件由商店管理；业务文件必须放在子目录中。
    return S_ISDIR(info.st_mode) || ((books || relative.find('/') != std::string::npos) && S_ISREG(info.st_mode));
}

static xz_app_file_entry_t FileEntry(const char* name, const struct stat& info) {
    xz_app_file_entry_t entry {};
    entry.struct_size = sizeof(entry);
    entry.directory = S_ISDIR(info.st_mode);
    entry.size = entry.directory ? 0 : static_cast<uint64_t>(info.st_size);
    entry.modified = info.st_mtime;
    std::snprintf(entry.name, sizeof(entry.name), "%s", name);
    return entry;
}

static int FileCommit(const std::string& temporary, const std::string& path, bool overwrite) {
    const auto result = SdCommitFile(temporary, path, overwrite);
    if (result == SdCommitResult::Ok) return XZ_APP_OK;
    return result == SdCommitResult::Conflict ? XZ_APP_ERR_EXISTS : XZ_APP_ERR_IO;
}

static int CloseWrittenFile(FILE*& file) {
    int result = XZ_APP_OK;
    if (fflush(file) != 0 || fsync(fileno(file)) != 0) result = FileError();
    const int code = errno;
    const int closed = fclose(file);
    file = nullptr;
    if (closed != 0 && result == XZ_APP_OK) return FileError();
    errno = code;
    return result;
}

static void RemoveTemporary(const std::string& path) {
    if (unlink(path.c_str()) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "operation=cleanup stage=temporary result=failed errno=%d", errno);
    }
}

static int BookFileResult(SdFileStatus status) {
    switch (status) {
        case SdFileStatus::Ok: return XZ_APP_OK;
        case SdFileStatus::NotReady: return XZ_APP_ERR_NOT_READY;
        case SdFileStatus::Busy: return XZ_APP_ERR_BUSY;
        case SdFileStatus::Invalid: return XZ_APP_ERR_INVALID;
        case SdFileStatus::Exists: return XZ_APP_ERR_EXISTS;
        case SdFileStatus::Missing: return XZ_APP_ERR_NOT_FOUND;
        case SdFileStatus::Memory: return XZ_APP_ERR_MEMORY;
        default: return FileError();
    }
}

static int RunFileJob(AppFiles& state, AppFileJob& job, const char*& stage) {
    stage = "sd_access";
    if (job.cancelled.load()) return XZ_APP_ERR_CANCELLED;
    if (FilesUnavailable()) return XZ_APP_ERR_NOT_READY;
    SdAccessTransaction transaction;
    if (!transaction) return job.cancelled.load() ? XZ_APP_ERR_CANCELLED : XZ_APP_ERR_NOT_READY;
    if (job.cancelled.load()) return XZ_APP_ERR_CANCELLED;
    const std::string path = FileAbsolute(state, job.path, job.books);
    stage = "stat";
    struct stat info {};
    const bool exists = stat(path.c_str(), &info) == 0;
    if (!exists && errno != ENOENT) return FileError();
    if (exists && !UserObject(job.path, info, job.books)) return XZ_APP_ERR_INVALID;
    if (job.operation == XZ_APP_FILE_MKDIR) {
        stage = "mkdir";
        if (exists) return S_ISDIR(info.st_mode) ? XZ_APP_OK : XZ_APP_ERR_EXISTS;
        return mkdir(path.c_str(), 0755) == 0 ? XZ_APP_OK : FileError();
    }
    if (job.operation == XZ_APP_FILE_STAT) {
        if (!exists) return XZ_APP_ERR_NOT_FOUND;
        const auto slash = job.path.find_last_of('/');
        job.entries.push_back(FileEntry(job.path.substr(slash == std::string::npos ? 0 : slash + 1).c_str(), info));
        job.status.size = job.entries[0].size;
        return XZ_APP_OK;
    }
    if (job.operation == XZ_APP_FILE_LIST) {
        if (!exists) return XZ_APP_ERR_NOT_FOUND;
        if (!S_ISDIR(info.st_mode)) return XZ_APP_ERR_INVALID;
        stage = "list";
        const auto close_directory = [](DIR* directory) {
            if (closedir(directory) != 0) ESP_LOGW(TAG, "operation=list stage=close result=failed errno=%d", errno);
        };
        std::unique_ptr<DIR, decltype(close_directory)> directory(opendir(path.c_str()), close_directory);
        if (!directory) return FileError();
        uint32_t cursor = 0;
        for (;;) {
            if (job.cancelled.load()) return XZ_APP_ERR_CANCELLED;
            errno = 0;
            auto* entry = readdir(directory.get());
            if (!entry) return errno ? FileError() : XZ_APP_OK;
            if (!std::strcmp(entry->d_name, ".") || !std::strcmp(entry->d_name, "..") ||
                std::strlen(entry->d_name) >= sizeof(xz_app_file_entry_t::name)) continue;
            const auto relative = job.path.empty() ? std::string(entry->d_name) : job.path + "/" + entry->d_name;
            std::string checked;
            if (!FilePath(relative.c_str(), checked, false, job.books)) continue;
            if (stat(FileAbsolute(state, relative, job.books).c_str(), &info) != 0) {
                if (errno == ENOENT) continue; // 目录可能正与一次下载提交并行查询
                return FileError();
            }
            if (!UserObject(relative, info, job.books)) continue;
            if (cursor++ < job.cursor) continue;
            if (job.entries.size() == 16) {
                job.status.next_cursor = cursor - 1;
                return XZ_APP_OK;
            }
            job.entries.push_back(FileEntry(entry->d_name, info));
        }
    }
    if (job.operation == XZ_APP_FILE_REMOVE) {
        if (!exists) return XZ_APP_ERR_NOT_FOUND;
        stage = "remove";
        if (job.books) {
            return BookFileResult(SdFileDelete(path.c_str(), false, nullptr, &job.cancelled));
        }
        return (S_ISDIR(info.st_mode) ? rmdir(path.c_str()) : unlink(path.c_str())) == 0 ? XZ_APP_OK : FileError();
    }
    if (job.operation == XZ_APP_FILE_RENAME) {
        if (!exists) return XZ_APP_ERR_NOT_FOUND;
        const std::string destination = FileAbsolute(state, job.destination, job.books);
        stage = "rename";
        if (job.books) return BookFileResult(SdFileRelocate(path.c_str(), destination.c_str()));
        struct stat target {};
        if (stat(destination.c_str(), &target) == 0) return XZ_APP_ERR_EXISTS;
        if (errno != ENOENT) return FileError();
        if (S_ISREG(info.st_mode) && job.destination.find('/') == std::string::npos) return XZ_APP_ERR_INVALID;
        return rename(path.c_str(), destination.c_str()) == 0 ? XZ_APP_OK : FileError();
    }
    if ((!job.books && job.path.find('/') == std::string::npos) || (exists && !S_ISREG(info.st_mode))) return XZ_APP_ERR_INVALID;
    const bool write = job.operation == XZ_APP_FILE_WRITE;
    const bool replace = write && (job.flags & XZ_APP_FILE_TRUNCATE);
    if (!replace && !exists) return XZ_APP_ERR_NOT_FOUND;
    if (job.offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max())) return XZ_APP_ERR_LIMIT;
    const std::string temporary = replace ? path.substr(0, path.find_last_of('/')) + "/.xz-write.part" : "";
    stage = "open";
    FILE* file = fopen(replace ? temporary.c_str() : path.c_str(), replace ? "wb" : write ? "r+b" : "rb");
    if (!file) return FileError();
    int result = XZ_APP_OK;
    stage = "seek";
    if (fseeko(file, static_cast<off_t>(job.offset), SEEK_SET) != 0) {
        result = FileError();
    } else {
        stage = write ? "write" : "read";
        uint32_t done = 0;
        while (done < job.length) {
            if (job.cancelled.load()) {
                result = XZ_APP_ERR_CANCELLED;
                break;
            }
            const size_t count = std::min<uint32_t>(4096, job.length - done);
            const size_t bytes = write ? fwrite(job.data.data() + done, 1, count, file) :
                                        fread(job.data.data() + done, 1, count, file);
            done += bytes;
            if (bytes != count) {
                if (write || ferror(file)) result = FileError();
                break;
            }
        }
        job.status.bytes = done;
        if (!write) job.data.resize(done);
        if (result == XZ_APP_OK && fstat(fileno(file), &info) != 0) result = FileError();
        if (result == XZ_APP_OK) job.status.size = info.st_size;
    }
    const int code = result != XZ_APP_OK ? errno : 0;
    if (write) {
        const int closed = CloseWrittenFile(file);
        if (result == XZ_APP_OK) {
            result = closed;
            if (closed != XZ_APP_OK) stage = "flush_close";
        }
    } else if (fclose(file) != 0 && result == XZ_APP_OK) {
        result = FileError();
    }
    if (replace) {
        if (result == XZ_APP_OK && job.cancelled.load()) result = XZ_APP_ERR_CANCELLED;
        if (result == XZ_APP_OK) {
            stage = "commit";
            result = FileCommit(temporary, path, true);
        }
        if (result != XZ_APP_OK) RemoveTemporary(temporary);
    }
    if (result != XZ_APP_OK && code) errno = code;
    return result;
}

static void FileWorker(void* context) {
    std::unique_ptr<AppFileWork> work(static_cast<AppFileWork*>(context));
    auto& job = *work->job;
    const bool mutation = job.operation == XZ_APP_FILE_MKDIR || job.operation == XZ_APP_FILE_RENAME ||
                          job.operation == XZ_APP_FILE_REMOVE;
    if (mutation) ESP_LOGI(TAG, "operation=%lu id=%lu result=started",
                          static_cast<unsigned long>(job.operation), static_cast<unsigned long>(job.id));
    const char* stage = "allocate";
    int result;
    try {
        result = RunFileJob(*work->owner, *work->job, stage);
        if (job.books && ((job.operation == XZ_APP_FILE_MKDIR && result == XZ_APP_OK) ||
                          (job.operation == XZ_APP_FILE_WRITE && (result == XZ_APP_OK || job.status.bytes)))) {
            InvalidateBookLibraryCache();
        }
    } catch (const std::bad_alloc&) {
        result = XZ_APP_ERR_MEMORY;
        errno = ENOMEM;
    } catch (...) {
        result = XZ_APP_ERR_IO;
        errno = 0;
    }
    const int code = result == XZ_APP_OK || result == XZ_APP_ERR_CANCELLED || result == XZ_APP_ERR_INVALID ? 0 : errno;
    if (mutation && result == XZ_APP_OK) ESP_LOGI(TAG, "operation=%lu id=%lu result=complete",
                                               static_cast<unsigned long>(job.operation), static_cast<unsigned long>(job.id));
    if (result == XZ_APP_ERR_NOT_READY) {
        ESP_LOGW(TAG, "operation=%lu id=%lu stage=%s result=unavailable errno=%d",
                 static_cast<unsigned long>(job.operation), static_cast<unsigned long>(job.id), stage, code);
    }
    if ((result == XZ_APP_ERR_IO || result == XZ_APP_ERR_MEMORY || result == XZ_APP_ERR_LIMIT) &&
        std::strcmp(stage, "commit") != 0) {
        ESP_LOGE(TAG, "operation=%lu id=%lu stage=%s result=%d errno=%d",
                 static_cast<unsigned long>(job.operation), static_cast<unsigned long>(job.id), stage, result, code);
    }
    {
        std::lock_guard<std::mutex> lock(job.mutex);
        job.status.result = result;
        job.status.error_code = code;
        job.status.entries = job.entries.size();
        job.status.state = result == XZ_APP_OK ? XZ_APP_FILE_COMPLETE :
            result == XZ_APP_ERR_CANCELLED ? XZ_APP_FILE_CANCELLED : XZ_APP_FILE_ERROR;
    }
    if (job.exclusive) work->owner->exclusive.store(false);
    job.running.store(false);
    work.reset();
    --s_file_workers;
    vTaskDeleteWithCaps(nullptr);
}

std::shared_ptr<AppFiles> AppFilesCreate(const AppStoreItem& item) {
    #if defined(ESP_PLATFORM) && !CONFIG_FATFS_FS_LOCK
    ESP_LOGW(TAG, "operation=create stage=file_lock result=disabled");
    return {};
    #endif
    if (item.installed_name.empty() || item.installed_name.find('/') != std::string::npos ||
        !SdIsValidFileName(item.installed_name.c_str())) return {};
    auto state = std::make_shared<AppFiles>();
    state->root = std::string(SD_PATH_APPS) + "/" + item.installed_name;
    return state;
}

void AppFilesStop(const std::shared_ptr<AppFiles>& state, bool closed) {
    if (!state) return;
    if (state->job) state->job->cancelled.store(true);
    if (closed) state->closed = true;
}

int AppFilesStart(const std::shared_ptr<AppFiles>& state, const xz_app_file_config_t* config, uint32_t* id) {
    if (!state || state->closed || FilesUnavailable()) return XZ_APP_ERR_NOT_READY;
    if (!config || !id || config->struct_size < sizeof(*config)) return XZ_APP_ERR_INVALID;
    *id = 0;
    if (state->job && state->job->running.load()) return XZ_APP_ERR_BUSY;
    if (state->next_id == UINT32_MAX) return XZ_APP_ERR_LIMIT;
    if (config->operation < XZ_APP_FILE_STAT || config->operation > XZ_APP_FILE_REMOVE ||
        config->length > 64 * 1024 || (config->flags & ~XZ_APP_FILE_TRUNCATE) ||
        (config->flags && config->operation != XZ_APP_FILE_WRITE) || (config->flags && config->offset) ||
        (config->operation == XZ_APP_FILE_WRITE && config->length && !config->data)) return XZ_APP_ERR_INVALID;
    const bool query = config->operation == XZ_APP_FILE_STAT || config->operation == XZ_APP_FILE_LIST;
    if (!query && state->exclusive.load()) return XZ_APP_ERR_BUSY;
    try {
        auto job = std::make_shared<AppFileJob>();
        if (!ResolveFilePath(config->path, job->path, query, job->books)) return XZ_APP_ERR_INVALID;
        bool destination_books = false;
        if (config->operation == XZ_APP_FILE_RENAME &&
            (!ResolveFilePath(config->destination, job->destination, false, destination_books) ||
             destination_books != job->books)) {
            return XZ_APP_ERR_INVALID;
        }
        job->operation = config->operation;
        job->offset = config->offset;
        job->flags = config->flags;
        job->length = config->length;
        job->cursor = config->cursor;
        if (job->operation == XZ_APP_FILE_READ || job->operation == XZ_APP_FILE_WRITE) {
            job->data.resize(config->length);
            if (job->operation == XZ_APP_FILE_WRITE && config->length) std::memcpy(job->data.data(), config->data, config->length);
        }
        std::unique_ptr<AppFileWork> work(new AppFileWork {state, job});
        if (!query && state->exclusive.exchange(true)) return XZ_APP_ERR_BUSY;
        job->exclusive = !query;
        if (s_file_workers.fetch_add(1) >= 4) {
            --s_file_workers;
            if (job->exclusive) state->exclusive.store(false);
            return XZ_APP_ERR_BUSY;
        }
        job->id = ++state->next_id;
        if (FilesUnavailable()) {
            --s_file_workers;
            if (job->exclusive) state->exclusive.store(false);
            return XZ_APP_ERR_NOT_READY;
        }
        if (FirmwareCreateTask(FileWorker, "app_files", 8192, work.get(), 2, nullptr, tskNO_AFFINITY,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            --s_file_workers;
            if (job->exclusive) state->exclusive.store(false);
            ESP_LOGE(TAG, "operation=start stage=task result=no_memory");
            return XZ_APP_ERR_MEMORY;
        }
        work.release();
        state->job = job;
        *id = job->id;
        return XZ_APP_OK;
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=start stage=copy result=no_memory");
        return XZ_APP_ERR_MEMORY;
    }
}

static std::shared_ptr<AppFileJob> FindFileJob(const std::shared_ptr<AppFiles>& state, uint32_t id) {
    return state && !state->closed && state->job && state->job->visible && state->job->id == id ? state->job : nullptr;
}

static int CopyFileResult(void* output, uint32_t capacity, const void* source, size_t size) {
    if (!output || capacity < sizeof(uint32_t)) return XZ_APP_ERR_INVALID;
    std::memcpy(output, source, std::min<size_t>(capacity, size));
    return XZ_APP_OK;
}

int AppFilesStatus(const std::shared_ptr<AppFiles>& state, uint32_t id, xz_app_file_status_t* result) {
    const auto job = FindFileJob(state, id);
    if (!job) return XZ_APP_ERR_NOT_FOUND;
    if (!result) return XZ_APP_ERR_INVALID;
    std::lock_guard<std::mutex> lock(job->mutex);
    // 工作期间只返回固定快照，不读取任务正在生成的结果字段。
    const xz_app_file_status_t pending {sizeof(pending), XZ_APP_FILE_RUNNING};
    return job->running.load() ? CopyFileResult(result, result->struct_size, &pending, sizeof(pending)) :
                                CopyFileResult(result, result->struct_size, &job->status, sizeof(job->status));
}

int AppFilesData(const std::shared_ptr<AppFiles>& state, uint32_t id, void* buffer, uint32_t capacity) {
    const auto job = FindFileJob(state, id);
    if (!job) return XZ_APP_ERR_NOT_FOUND;
    if (job->running.load()) return XZ_APP_ERR_NOT_READY;
    if (job->status.result != XZ_APP_OK) return job->status.result;
    if (job->operation != XZ_APP_FILE_READ) return XZ_APP_ERR_INVALID;
    if (!buffer) return job->data.size();
    if (capacity < job->data.size()) return XZ_APP_ERR_LIMIT;
    if (!job->data.empty()) std::memcpy(buffer, job->data.data(), job->data.size());
    return job->data.size();
}

int AppFilesEntry(const std::shared_ptr<AppFiles>& state, uint32_t id, uint32_t index, xz_app_file_entry_t* result) {
    const auto job = FindFileJob(state, id);
    if (!job) return XZ_APP_ERR_NOT_FOUND;
    if (!result) return XZ_APP_ERR_INVALID;
    if (job->running.load()) return XZ_APP_ERR_NOT_READY;
    if (job->status.result != XZ_APP_OK) return job->status.result;
    if (index >= job->entries.size()) return XZ_APP_ERR_NOT_FOUND;
    return CopyFileResult(result, result->struct_size, &job->entries[index], sizeof(*result));
}

int AppFilesSdPath(const std::shared_ptr<AppFiles>& state, const char* path, char* buffer, uint32_t capacity) {
    if (!state || state->closed) return XZ_APP_ERR_NOT_READY;
    if (!buffer || !capacity) return XZ_APP_ERR_INVALID;
    try {
        std::string relative;
        bool books = false;
        if (!ResolveFilePath(path, relative, false, books) || (!books && relative.find('/') == std::string::npos)) {
            return XZ_APP_ERR_INVALID;
        }
        const std::string resolved = FileAbsolute(*state, relative, books).substr(std::strlen(SD_APP_ROOT) + 1);
        if (resolved.size() > 240 || capacity <= resolved.size()) return XZ_APP_ERR_LIMIT;
        std::memcpy(buffer, resolved.c_str(), resolved.size() + 1);
        return resolved.size();
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=resolve stage=path result=no_memory");
        return XZ_APP_ERR_MEMORY;
    }
}

int AppFilesClose(const std::shared_ptr<AppFiles>& state, uint32_t id) {
    const auto job = FindFileJob(state, id);
    if (!job) return XZ_APP_ERR_NOT_FOUND;
    job->cancelled.store(true);
    job->visible = false;
    return XZ_APP_OK;
}

bool AppFilesBusy() { return s_file_workers.load() != 0; }

int AppFileDownload::Create(const std::shared_ptr<AppFiles>& state, const char* path, bool overwrite,
                            std::shared_ptr<AppFileDownload>& result) {
    if (!state || state->closed) return XZ_APP_ERR_NOT_READY;
    std::string relative;
    bool books = false;
    if (!ResolveFilePath(path, relative, false, books) || (!books && relative.find('/') == std::string::npos)) {
        return XZ_APP_ERR_INVALID;
    }
    auto download = std::make_shared<AppFileDownload>();
    download->target_ = FileAbsolute(*state, relative, books);
    download->books_ = books;
    download->temporary_ = download->target_.substr(0, download->target_.find_last_of('/')) + "/.xz-download.part";
    download->overwrite_ = overwrite;
    if (state->exclusive.exchange(true)) return XZ_APP_ERR_BUSY;
    download->owner_ = state;
    result = std::move(download);
    return XZ_APP_OK;
}

AppFileDownload::~AppFileDownload() {
    Close();
}

void AppFileDownload::Close() {
    if (file_ && fclose(file_) != 0) ESP_LOGW(TAG, "operation=download stage=close result=failed errno=%d", errno);
    file_ = nullptr;
    if (transaction_ && !temporary_.empty()) RemoveTemporary(temporary_);
    temporary_.clear();
    transaction_.reset();
    if (owner_) owner_->exclusive.store(false);
    owner_.reset();
}

int AppFileDownload::Open() {
    transaction_ = std::make_unique<SdAccessTransaction>();
    if (!*transaction_) {
        transaction_.reset();
        return XZ_APP_ERR_NOT_READY;
    }
    struct stat info {};
    if (stat(target_.c_str(), &info) == 0) {
        if (!overwrite_ || !S_ISREG(info.st_mode)) return XZ_APP_ERR_EXISTS;
    } else if (errno != ENOENT) return FileError();
    file_ = fopen(temporary_.c_str(), "wb");
    return file_ ? XZ_APP_OK : FileError();
}

int AppFileDownload::Write(const void* data, size_t size) {
    return file_ && fwrite(data, 1, size, file_) == size ? XZ_APP_OK : FileError();
}

int AppFileDownload::Finish() {
    if (!file_) return XZ_APP_ERR_NOT_READY;
    const int result = CloseWrittenFile(file_);
    if (result != XZ_APP_OK) {
        ESP_LOGE(TAG, "operation=download stage=flush_close result=%d errno=%d", result, errno);
        return result;
    }
    const int committed = FileCommit(temporary_, target_, overwrite_);
    if (committed == XZ_APP_OK) {
        temporary_.clear();
        if (books_) InvalidateBookLibraryCache();
    }
    return committed;
}
