#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <esp_heap_caps.h>
#include <sys/stat.h>
#include "boards/common/storage/sd_access.h"
#include "infra/diagnostics/firmware_memory.h"
#include "ttf_face.h"

static constexpr size_t kReadBlock = 4096;  // 单个字体读窗口的字节数
static constexpr size_t kReadBlocks = 512;  // 同一源字体最多共享 2 MiB 原始文件缓存
static constexpr size_t kCacheWays = 4;     // 每组窗口采用最近最少使用淘汰

struct TtfFaceReadBlock {
    size_t offset = SIZE_MAX;  // 文件起点；SIZE_MAX 表示无效
    uint64_t used = 0;         // 最近访问次序
};

struct TtfFaceFontSource {
    bool transient = false;                 // 界面字体按次读文件，允许待机和虚拟 U 盘卸载
    unsigned generation = 0;                // 阻止旧字体对象读取重新挂载后的同名文件
    FILE* file = nullptr;                    // 同一字体不同字号共享的 SD 文件
    std::string path;                        // 源文件完整路径
    size_t size = 0;                         // 文件字节数
    time_t modified = 0;                     // 用于识别同名源文件替换
    uint8_t* bytes = nullptr;                // 有界读窗口的 PSRAM 数据
    size_t block_count = 0;                  // 实际分配的窗口数量
    size_t position = SIZE_MAX;              // 文件句柄的已知读取位置
    uint64_t clock = 0;                      // 窗口访问次序
    TtfFaceReadBlock* blocks = nullptr;      // 按实际窗口数量分配的四路组相联索引
    std::mutex mutex;                        // 串行化多个 FreeType 文件流的定位和读取
    std::atomic<bool> reclaim_pending{false}; // 读取结束后归还被占用的可选窗口
    FirmwareCacheReclaimer* reclaimer = nullptr; // 由源字体析构注销并释放

    ~TtfFaceFontSource() {
        delete reclaimer;
        if (file) {
            std::fclose(file);
        }
        heap_caps_free(bytes);
        heap_caps_free(blocks);
    }
};

struct TtfFaceTransientRead {
    std::optional<SdAccessTransaction> transaction; // 首次读卡时申请，关闭文件后归还
    FILE* file = nullptr;
    size_t position = SIZE_MAX; // 当前文件句柄的已知位置

    ~TtfFaceTransientRead() {
        if (file) {
            std::fclose(file);
        }
    }
};

struct TtfFaceFontStream {
    FT_StreamRec stream{};                      // FreeType 文件流，descriptor 指回本包装对象
    std::shared_ptr<TtfFaceFontSource> source;  // 随最后一个字号关闭释放文件和缓存
    std::atomic<bool>* io_failed = nullptr;     // 当前字体实例的读取错误标记
    std::optional<TtfFaceTransientRead> glyph_read; // 字形请求的惰性文件读取会话
};

static std::mutex source_mutex;
static std::weak_ptr<TtfFaceFontSource> last_ui_source;
static std::weak_ptr<TtfFaceFontSource> last_reader_source;

static void ReleaseReadCache(TtfFaceFontSource& source) {
    heap_caps_free(source.bytes);
    source.bytes = nullptr;
    heap_caps_free(source.blocks);
    source.blocks = nullptr;
    source.block_count = 0;
}

static void ReclaimReadCache(void* context) {
    auto& source = *static_cast<TtfFaceFontSource*>(context);
    source.reclaim_pending.store(true);
    std::unique_lock<std::mutex> lock(source.mutex, std::try_to_lock);
    if (lock.owns_lock() && source.reclaim_pending.exchange(false)) {
        ReleaseReadCache(source);
    }
}

static size_t ReadFileAt(FILE* file, size_t& position, size_t offset, uint8_t* buffer, size_t count) {
    if (position != offset) {
        if (std::fseek(file, static_cast<long>(offset), SEEK_SET) != 0) {
            position = SIZE_MAX;
            return 0;
        }
    }
    const size_t got = std::fread(buffer, 1, count, file);
    position = std::ferror(file) ? SIZE_MAX : offset + got;
    return got;
}

static size_t ReadFile(TtfFaceFontStream& stream, size_t offset, uint8_t* buffer, size_t count) {
    auto& source = *stream.source;
    if (!source.transient) {
        return ReadFileAt(source.file, source.position, offset, buffer, count);
    }
    TtfFaceTransientRead single_read;
    auto& read = stream.glyph_read ? *stream.glyph_read : single_read;
    if (!read.transaction) {
        read.transaction.emplace();
        if (!*read.transaction || source.generation != SdAccessMountGeneration()) {
            return 0;
        }
        FILE* file = std::fopen(source.path.c_str(), "rb");
        if (!file) {
            return 0;
        }
        struct stat info{};
        // FAT VFS 的 fstat 不提供修改时间，按路径核对大小和修改时间。
        if (stat(source.path.c_str(), &info) != 0 || info.st_size != static_cast<off_t>(source.size) ||
            info.st_mtime != source.modified) {
            std::fclose(file);
            return 0;
        }
        read.file = file;
    }
    return read.file ? ReadFileAt(read.file, read.position, offset, buffer, count) : 0;
}

static unsigned long Read(FT_Stream stream, unsigned long offset, unsigned char* buffer, unsigned long count) {
    auto* owner = static_cast<TtfFaceFontStream*>(stream->descriptor.pointer);
    if (owner->source->transient &&
        owner->source->generation != SdAccessMountGeneration()) {
        if (owner->io_failed) {
            owner->io_failed->store(true, std::memory_order_release);
        }
        return count ? 0 : 1;
    }
    if (offset > stream->size) {
        if (owner->io_failed) {
            owner->io_failed->store(true, std::memory_order_release);
        }
        return count == 0 ? 1 : 0;
    }
    if (count == 0) {
        return 0;
    }
    auto& source = *owner->source;
    std::lock_guard<std::mutex> lock(source.mutex);
    const size_t wanted = std::min<unsigned long>(count, stream->size - offset);
    size_t got = 0;
    if (!source.bytes) {
        got = ReadFile(*owner, offset, buffer, wanted);
    } else {
        while (got < wanted) {
            const size_t position = offset + got;
            const size_t base = position / kReadBlock * kReadBlock;
            const uint32_t hash = static_cast<uint32_t>(base / kReadBlock) * 2654435761u;
            const size_t first = ((static_cast<uint64_t>(hash) * (source.block_count / kCacheWays)) >> 32) * kCacheWays;
            size_t slot = first;
            bool cached = false;
            for (size_t i = first; i < first + kCacheWays; ++i) {
                if (source.blocks[i].offset == base) {
                    slot = i;
                    cached = true;
                    break;
                }
                if (source.blocks[i].used < source.blocks[slot].used) {
                    slot = i;
                }
            }
            if (!cached) {
                source.blocks[slot].offset = SIZE_MAX;
                source.blocks[slot].used = 0;
                const size_t size = std::min(kReadBlock, source.size - base);
                if (ReadFile(*owner, base, source.bytes + slot * kReadBlock, size) != size) {
                    FILE* file = owner->glyph_read ? owner->glyph_read->file : source.file;
                    if (file) {
                        std::clearerr(file);
                    }
                    got += ReadFile(*owner, position, buffer + got, wanted - got);
                    break;
                }
                source.blocks[slot].offset = base;
            }
            source.blocks[slot].used = ++source.clock;
            const size_t within = position - base;
            const size_t size = std::min(wanted - got, kReadBlock - within);
            std::memcpy(buffer + got, source.bytes + slot * kReadBlock + within, size);
            got += size;
        }
    }
    if (got < count && owner->io_failed) {
        owner->io_failed->store(true, std::memory_order_release);
    }
    if (source.reclaim_pending.exchange(false)) {
        ReleaseReadCache(source);
    }
    return static_cast<unsigned long>(got);
}

static void Close(FT_Stream stream) {
    delete static_cast<TtfFaceFontStream*>(stream->descriptor.pointer);
}

TtfFaceGlyphReadScope::TtfFaceGlyphReadScope(FT_Face face) {
    if (face && face->stream && face->stream->read == Read) {
        auto* stream = static_cast<TtfFaceFontStream*>(face->stream->descriptor.pointer);
        if (stream->source->transient && !stream->glyph_read) {
            stream_ = stream;
            stream_->glyph_read.emplace();
        }
    }
}

TtfFaceGlyphReadScope::~TtfFaceGlyphReadScope() {
    if (stream_) {
        stream_->glyph_read.reset();
    }
}

static std::shared_ptr<TtfFaceFontSource> OpenSource(const char* path, FT_Error* error, bool transient) {
    struct stat info{};
    const bool have_stat =
        stat(path, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0 && info.st_size <= LONG_MAX;
    std::lock_guard<std::mutex> lock(source_mutex);
    auto& last_source = transient ? last_ui_source : last_reader_source;
    if (auto source = last_source.lock(); have_stat && source && source->path == path && source->transient == transient &&
                                          (!transient || source->generation == SdAccessMountGeneration()) &&
                                          source->size == static_cast<size_t>(info.st_size) &&
                                          source->modified == info.st_mtime) {
        return source;
    }
    const size_t cache_budget = FirmwarePsramCacheBudget(0);
    constexpr size_t read_limit = kReadBlock * kReadBlocks;
    FirmwareMemoryDemand demand(std::min(cache_budget, read_limit));
    void* memory = FirmwareAllocatePsram(sizeof(TtfFaceFontSource));
    if (!memory) {
        return {};
    }
    auto source = std::shared_ptr<TtfFaceFontSource>(new (memory) TtfFaceFontSource, [](TtfFaceFontSource* value) {
        value->~TtfFaceFontSource();
        heap_caps_free(value);
    });
    source->transient = transient;
    source->generation = SdAccessMountGeneration();
    source->path = path;
    source->file = std::fopen(path, "rb");
    if (!source->file) {
        if (error) {
            *error = FT_Err_Cannot_Open_Resource;
        }
        return {};
    }
    if (have_stat) {
        source->size = info.st_size;
        source->modified = info.st_mtime;
    } else if (std::fseek(source->file, 0, SEEK_END) == 0) {
        const long end = std::ftell(source->file);
        if (end > 0) {
            source->size = end;
        }
    }
    if (!source->size) {
        if (error) {
            *error = FT_Err_Invalid_Stream_Read;
        }
        return {};
    }
    if (transient) {
        std::fclose(source->file);
        source->file = nullptr;
    }
    constexpr size_t group = kReadBlock * kCacheWays;
    const size_t file_budget = std::min({read_limit,
                                       (source->size + group - 1) / group * group,
                                       cache_budget / group * group});
    const size_t budgets[] = {file_budget, std::min<size_t>(file_budget, 256 * 1024),
                              std::min<size_t>(file_budget, 64 * 1024)};
    size_t previous = 0;
    for (size_t budget : budgets) {
        if (budget == previous) {
            continue;
        }
        previous = budget;
        const size_t slots = budget / kReadBlock;
        std::lock_guard<std::mutex> budget_lock(firmware_psram_budget_mutex);
        if (!FirmwarePsramCanAllocate(budget + slots * sizeof(TtfFaceReadBlock))) {
            continue;
        }
        source->bytes = static_cast<uint8_t*>(heap_caps_malloc(budget, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (source->bytes) {
            source->blocks = static_cast<TtfFaceReadBlock*>(
                heap_caps_malloc(slots * sizeof(TtfFaceReadBlock), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (source->blocks) {
                source->block_count = slots;
                std::fill_n(source->blocks, slots, TtfFaceReadBlock{});
                break;
            }
            ReleaseReadCache(*source);
        }
    }
    if (source->bytes) {
        source->reclaimer = new (std::nothrow) FirmwareCacheReclaimer(ReclaimReadCache, source.get());
        if (!source->reclaimer) {
            ReleaseReadCache(*source);
        }
    }
    last_source = source;
    return source;
}

bool TtfOpenFace(FT_Library library, const char* path, FT_Face* face, std::atomic<bool>* io_failed, FT_Error* error,
                 bool transient) {
    if (error) {
        *error = FT_Err_Out_Of_Memory;
    }
    try {
        auto file = OpenSource(path, error, transient);
        if (!file) {
            return false;
        }
        auto* source = new (std::nothrow) TtfFaceFontStream;
        if (!source) {
            return false;
        }
        source->source = std::move(file);
        source->io_failed = io_failed;
        source->stream.size = source->source->size;
        source->stream.descriptor.pointer = source;
        source->stream.read = Read;
        source->stream.close = Close;
        FT_Open_Args args{};
        args.flags = FT_OPEN_STREAM;
        args.stream = &source->stream;
        // FreeType 的失败路径也会关闭传入的文件流。
        const FT_Error result = FT_Open_Face(library, &args, 0, face);
        if (error) {
            *error = result;
        }
        return result == 0;
    } catch (const std::bad_alloc&) {
        return false;
    }
}
