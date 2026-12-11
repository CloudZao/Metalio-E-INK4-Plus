// xtensa-g++：本文件在 -Os 下可能 ICE（cfgcleanup try_forward_edges）
#pragma GCC optimize("O1")

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_memory_utils.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <zlib.h>
#include "jpeg/jpeg_rom.h"
#include "image_stream.h"
#include "infra/diagnostics/firmware_memory.h"
#include "image_geometry.h"

static constexpr const char* TAG = "ImgStream";
static constexpr size_t kChunkIo = 8 * 1024;
static constexpr size_t kMaxPngOutput = 1024 * 1024;  // 缩放后 L8 最大字节数

struct ImageStreamPngWorkspace {
    uint8_t io[kChunkIo];                    // 压缩输入块
    uint8_t palette[256 * 4];                // RGBA 调色板
    alignas(16) uint8_t inflate[64 * 1024];  // zlib 状态及 32 KiB 窗口的固定内存池
    size_t used = 0;                         // zlib 内存池游标
};

static constexpr size_t kPngWorkspaceBytes = sizeof(ImageStreamPngWorkspace);  // 固定解压工作区，像素行另按实际宽度分配
static StaticSemaphore_t s_png_mutex_storage;

static SemaphoreHandle_t PngMutex() {
    static SemaphoreHandle_t mutex = xSemaphoreCreateMutexStatic(&s_png_mutex_storage);
    return mutex;
}

struct ImageStreamPngLock {
    SemaphoreHandle_t mutex;  // 当前请求独占的工作区锁

    ~ImageStreamPngLock() {
        xSemaphoreGive(mutex);
    }
};

static voidpf PngZalloc(voidpf opaque, uInt count, uInt size) {
    auto* work = static_cast<ImageStreamPngWorkspace*>(opaque);
    if (size != 0 && count > sizeof(work->inflate) / size) {
        return nullptr;
    }
    const size_t bytes = static_cast<size_t>(count) * size;
    const size_t offset = (work->used + 15) & ~size_t(15);
    if (offset > sizeof(work->inflate) || bytes > sizeof(work->inflate) - offset) {
        return nullptr;
    }
    void* ptr = work->inflate + offset;
    std::memset(ptr, 0, bytes);
    work->used = offset + bytes;
    return ptr;
}

static void PngZfree(voidpf, voidpf) {
    // 单次 inflate 生命周期结束后整体释放固定工作区。
}

static bool AllocRasterL8(RasterImage& out, int w, int h) {
    out.Reset();
    if (w <= 0 || h <= 0) {
        return false;
    }
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    try {
        out.pixels.assign(n, 0xFF);
    } catch (const std::bad_alloc&) {
        return false;
    }
    if (out.pixels.size() != n) {
        out.Reset();
        return false;
    }
    out.width = static_cast<uint16_t>(w);
    out.height = static_cast<uint16_t>(h);
    out.BindDsc();
    return true;
}

static uint32_t RdBe32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

#if IMAGE_HAS_ROM_JPEG

struct ImageStreamJpegCtx {
    ImageDecodeInput input{};  // 借用文件或外部流，不持有业务读取器
    FILE* file = nullptr;      // 文件入口保留原有内存预算、输出尺寸与 I/O 错误处理
    RasterImage* out = nullptr;
    ImageDecodeCancelled cancelled = nullptr;  // 文件调用方取消条件
    void* user = nullptr;                      // 取消条件上下文
    ImageDecodeError* error = nullptr;         // 文件调用方错误输出
    int src_w = 0;
    int src_h = 0;
    int scale = 0;
    int dec_w = 0;
    int dec_h = 0;
    int out_w = 0;
    int out_h = 0;
};

static bool JpegCancelled(const ImageStreamJpegCtx& ctx) {
    return ctx.cancelled && ctx.cancelled(ctx.user);
}

static UINT JpegInFunc(JDEC* jd, BYTE* buff, UINT nbyte) {
    auto* ctx = static_cast<ImageStreamJpegCtx*>(jd->device);
    if (ctx == nullptr || JpegCancelled(*ctx) || !ctx->input.read) {
        return 0;
    }
    const size_t count = ctx->input.read(ctx->input.context, buff, nbyte);
    return count <= nbyte ? static_cast<UINT>(count) : 0;
}

static UINT JpegOutFunc(JDEC* jd, void* bitmap, JRECT* rect) {
    auto* ctx = static_cast<ImageStreamJpegCtx*>(jd->device);
    if (ctx == nullptr || ctx->out == nullptr || ctx->out->empty() || ctx->dec_w <= 0 || ctx->dec_h <= 0 ||
        JpegCancelled(*ctx)) {
        return 0;
    }
    const BYTE* src = static_cast<const BYTE*>(bitmap);
    const int rw = rect->right - rect->left + 1;
    if (ctx->file) {
        const int top = (int64_t(rect->top) * ctx->out_h + ctx->dec_h - 1) / ctx->dec_h;
        const int bottom =
            std::min<int64_t>(ctx->out_h, ((int64_t(rect->bottom) + 1) * ctx->out_h + ctx->dec_h - 1) / ctx->dec_h);
        const int left = (int64_t(rect->left) * ctx->out_w + ctx->dec_w - 1) / ctx->dec_w;
        const int right =
            std::min<int64_t>(ctx->out_w, ((int64_t(rect->right) + 1) * ctx->out_w + ctx->dec_w - 1) / ctx->dec_w);
        for (int y = top; y < bottom; ++y) {
            const int sy = int64_t(y) * ctx->dec_h / ctx->out_h - rect->top;
            for (int x = left; x < right; ++x) {
                const int sx = int64_t(x) * ctx->dec_w / ctx->out_w - rect->left;
                const BYTE* pixel = src + (size_t(sy) * rw + sx) * 3;
                const uint8_t gray = (pixel[0] * 30 + pixel[1] * 59 + pixel[2] * 11) / 100;
                ctx->out->pixels[size_t(y) * ctx->out_w + x] = gray;
            }
        }
        return 1;
    }
    // 保留源像素正向映射的最终覆盖结果，只采样每个目标位置的最后一个源像素。
    const int top = int64_t(rect->top) * ctx->out_h / ctx->dec_h;
    const int bottom = (int64_t(rect->bottom) + 1) * ctx->out_h / ctx->dec_h;
    const int left = int64_t(rect->left) * ctx->out_w / ctx->dec_w;
    const int right = (int64_t(rect->right) + 1) * ctx->out_w / ctx->dec_w;
    const int x_step = ctx->dec_w / ctx->out_w;
    const int x_remainder_step = ctx->dec_w % ctx->out_w;
    const int64_t first_x = (int64_t(left) + 1) * ctx->dec_w - 1;
    for (int y = top; y < bottom; ++y) {
        const int sy = ((int64_t(y) + 1) * ctx->dec_h - 1) / ctx->out_h - rect->top;
        int sx = first_x / ctx->out_w - rect->left;
        int remainder = first_x % ctx->out_w;
        const BYTE* row = src + size_t(sy) * rw * 3;
        uint8_t* target = ctx->out->pixels.data() + size_t(y) * ctx->out_w;
        for (int x = left; x < right; ++x) {
            const BYTE* pixel = row + size_t(sx) * 3;
            target[x] = (pixel[0] * 30 + pixel[1] * 59 + pixel[2] * 11) / 100;
            sx += x_step;
            remainder += x_remainder_step;
            if (remainder >= ctx->out_w) {
                remainder -= ctx->out_w;
                ++sx;
            }
        }
    }
    return 1;
}

static bool DecodeJpegInput(ImageStreamJpegCtx& ctx, int max_w, int max_h, RasterImage& out) {
    constexpr size_t kPool = 32768;
    constexpr size_t kInternalPoolThreshold = kPool + kPool / 2; // 申请前内部空闲量须超过工作区的 1.5 倍
    constexpr size_t kMemoryReserve = kFirmwarePsramReserveBytes;  // 文件解码保留的 PSRAM
    constexpr size_t kOutputLimit = 8 * 1024 * 1024;    // 文件解码的工作区与结果上限
    if (ctx.file && heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < kMemoryReserve) {
        if (ctx.error) {
            *ctx.error = ImageDecodeError::kNoMemory;
        }
        return false;
    }
    void* pool = nullptr;
    {
        std::lock_guard<std::mutex> lock(firmware_internal_budget_mutex);
        if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) > kInternalPoolThreshold) {
            pool = heap_caps_malloc(kPool, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        }
    }
    if (!pool) {
        pool = heap_caps_malloc(kPool, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (pool == nullptr) {
        if (ctx.error) {
            *ctx.error = ImageDecodeError::kNoMemory;
        }
        ESP_LOGE(TAG, "decode=stream jpeg pool alloc fail");
        return false;
    }

    JDEC jdec{};
    JRESULT jr = jd_prepare(&jdec, JpegInFunc, pool, kPool, &ctx);
    if (jr != JDR_OK) {
        if (ctx.error) {
            *ctx.error = JpegCancelled(ctx)                   ? ImageDecodeError::kCancelled
                         : ctx.file && std::ferror(ctx.file)  ? ImageDecodeError::kFileIo
                         : (jr == JDR_MEM1 || jr == JDR_MEM2) ? ImageDecodeError::kNoMemory
                         : jr == JDR_FMT3                     ? ImageDecodeError::kUnsupported
                                                              : ImageDecodeError::kInvalidData;
        }
        ESP_LOGW(TAG, "decode=stream jpeg prepare err=%d%s", static_cast<int>(jr),
                 jr == JDR_FMT3 ? " (unsupported, e.g. progressive)" : "");
        heap_caps_free(pool);
        return false;
    }
    if (JpegCancelled(ctx)) {
        if (ctx.error) {
            *ctx.error = ImageDecodeError::kCancelled;
        }
        heap_caps_free(pool);
        out.Reset();
        return false;
    }

    ctx.src_w = static_cast<int>(jdec.width);
    ctx.src_h = static_cast<int>(jdec.height);

    // 先算目标拟合框，再选仍能盖住该框的最大 tjpgd scale（避免 1/8 解得比槽位还小）
    int fit_w = 0;
    int fit_h = 0;
    if (max_w == 0 && max_h == 0) {
        max_w = ctx.src_w;
        max_h = ctx.src_h;
    }
    if (!FitImageSize(ctx.src_w, ctx.src_h, max_w, max_h, &fit_w, &fit_h)) {
        heap_caps_free(pool);
        return false;
    }
    int scale = 0;
    for (int s = 0; s <= 3; ++s) {
        const int ow = std::max(1, ctx.src_w >> s);
        const int oh = std::max(1, ctx.src_h >> s);
        if (ow >= fit_w && oh >= fit_h) {
            scale = s;
        } else {
            break;
        }
    }
    ctx.scale = scale;
    ctx.dec_w = std::max(1, ctx.src_w >> scale);
    ctx.dec_h = std::max(1, ctx.src_h >> scale);
    FitImageSize(ctx.dec_w, ctx.dec_h, max_w, max_h, &ctx.out_w, &ctx.out_h);
    if (ctx.file) {
        ctx.out_w = fit_w;
        ctx.out_h = fit_h;
    }
    if (ctx.file) {
        const size_t bytes = size_t(ctx.out_w) * ctx.out_h;
        const size_t free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (free < kMemoryReserve || bytes > free - kMemoryReserve || bytes > kOutputLimit - kPool) {
            if (ctx.error) {
                *ctx.error = ImageDecodeError::kNoMemory;
            }
            heap_caps_free(pool);
            return false;
        }
    }
    if (!AllocRasterL8(out, ctx.out_w, ctx.out_h)) {
        if (ctx.error) {
            *ctx.error = ImageDecodeError::kNoMemory;
        }
        heap_caps_free(pool);
        return false;
    }
    ctx.out = &out;
    if (ctx.file && out.pixels.size() > 4096 && !esp_ptr_external_ram(out.pixels.data())) {
        if (ctx.error) {
            *ctx.error = ImageDecodeError::kNoMemory;
        }
        heap_caps_free(pool);
        out.Reset();
        return false;
    }

    ESP_LOGI(TAG, "decode=stream jpeg %dx%d scale=1/%d -> %dx%d", ctx.src_w, ctx.src_h, 1 << scale, ctx.out_w,
             ctx.out_h);
    jr = jd_decomp(&jdec, JpegOutFunc, static_cast<BYTE>(scale));
    heap_caps_free(pool);
    if (jr != JDR_OK) {
        if (ctx.error) {
            *ctx.error = JpegCancelled(ctx)                  ? ImageDecodeError::kCancelled
                         : ctx.file && std::ferror(ctx.file) ? ImageDecodeError::kFileIo
                                                             : ImageDecodeError::kInvalidData;
        }
        ESP_LOGW(TAG, "decode=stream jpeg decomp err=%d", static_cast<int>(jr));
        out.Reset();
        return false;
    }
    out.BindDsc();
    if (ctx.error) {
        *ctx.error = ImageDecodeError::kNone;
    }
    return true;
}

#endif

struct ImageStreamPngStream {
    uint32_t width = 0;
    uint32_t height = 0;
    uint8_t color_type = 0;
    uint8_t bit_depth = 8;                     // 原始通道位深
    ImageDecodeCancelled cancelled = nullptr;  // 文件或内存调用方取消条件
    void* cancel_context = nullptr;            // 取消条件状态
    ImageStreamPngWorkspace* work = nullptr;   // 借用独占的固定工作区
    bool z_end = false;                        // 已完整校验 zlib 流尾
    int bpp = 0;
    int row_bytes = 0;

    z_stream z{};
    bool z_init = false;
    uint8_t* prev = nullptr;
    uint8_t* cur = nullptr;
    uint8_t* pal = nullptr;                 // 索引色 PLTE，每项 RGBA
    int pal_n = 0;                          // 调色板有效项数
    uint16_t transparent[3] = {};           // tRNS 透明色键，按灰度或 RGB 通道保存
    bool has_transparent = false;           // 是否存在灰度或 RGB 透明色键
    std::vector<uint8_t>* alpha = nullptr;  // 叠加模式的透明度输出
    ImageDecodeError* error = nullptr;      // 调用方接收的失败原因
    uint32_t row_index = 0;
    size_t row_fill = 0;
};

static void PngStreamFree(ImageStreamPngStream& s) {
    if (s.z_init) {
        inflateEnd(&s.z);
        s.z_init = false;
    }
    s.prev = s.cur = s.pal = nullptr;
}

static uint8_t Paeth(uint8_t a, uint8_t b, uint8_t c) {
    const int p = static_cast<int>(a) + static_cast<int>(b) - static_cast<int>(c);
    const int pa = std::abs(p - static_cast<int>(a));
    const int pb = std::abs(p - static_cast<int>(b));
    const int pc = std::abs(p - static_cast<int>(c));
    if (pa <= pb && pa <= pc) {
        return a;
    }
    if (pb <= pc) {
        return b;
    }
    return c;
}

static bool PngUnfilterRow(uint8_t* row, const uint8_t* prev, int row_bytes, int bpp, uint8_t filter) {
    uint8_t* data = row + 1;
    const int n = row_bytes;
    switch (filter) {
        case 0:
            break;
        case 1:
            for (int i = bpp; i < n; ++i) {
                data[i] = static_cast<uint8_t>(data[i] + data[i - bpp]);
            }
            break;
        case 2:
            if (prev) {
                for (int i = 0; i < n; ++i) {
                    data[i] = static_cast<uint8_t>(data[i] + prev[i]);
                }
            }
            break;
        case 3:
            for (int i = 0; i < n; ++i) {
                const uint8_t left = (i >= bpp) ? data[i - bpp] : 0;
                const uint8_t up = prev ? prev[i] : 0;
                data[i] = static_cast<uint8_t>(data[i] + ((left + up) / 2));
            }
            break;
        case 4:
            for (int i = 0; i < n; ++i) {
                const uint8_t left = (i >= bpp) ? data[i - bpp] : 0;
                const uint8_t up = prev ? prev[i] : 0;
                const uint8_t up_left = (prev && i >= bpp) ? prev[i - bpp] : 0;
                data[i] = static_cast<uint8_t>(data[i] + Paeth(left, up, up_left));
            }
            break;
        default:
            return false;
    }
    return true;
}

static bool PngCancelled(const ImageStreamPngStream& s) {
    return s.cancelled != nullptr && s.cancelled(s.cancel_context);
}

static bool SamplePngRowToL8(const ImageStreamPngStream& s, const uint8_t* row_data, int src_y, RasterImage& out) {
    // 最近邻只选定一条源行，避免高度增加时反复覆盖同一目标行。
    const int dy = static_cast<int>((int64_t(src_y) * out.height + s.height - 1) / s.height);
    if (dy >= out.height || int64_t(dy) * s.height / out.height != src_y) {
        return true;
    }
    const int step = s.bit_depth / 8;
    for (int dx = 0; dx < out.width; ++dx) {
        const int sx = int64_t(dx) * s.width / out.width;
        const uint8_t* p = row_data + sx * s.bpp;
        const auto raw = [p, step](int channel) -> unsigned {
            const auto* value = p + channel * step;
            return step == 2 ? (unsigned(value[0]) << 8) | value[1] : value[0];
        };
        const auto sample = [&raw, step](int channel) -> unsigned {
            return step == 2 ? (raw(channel) + 128) / 257 : raw(channel);
        };
        unsigned gray = 128, alpha = 255;
        if (s.color_type == 3) {
            const unsigned index = p[0];
            if (s.pal == nullptr || index >= unsigned(s.pal_n)) {
                return false;
            }
            const uint8_t* color = s.pal + index * 4;
            gray = (color[0] * 30 + color[1] * 59 + color[2] * 11) / 100;
            alpha = color[3];
        } else if (s.color_type == 0 || s.color_type == 4) {
            gray = sample(0);
            if (s.color_type == 0 && s.has_transparent && raw(0) == s.transparent[0]) {
                alpha = 0;
            }
            if (s.color_type == 4) {
                alpha = sample(1);
            }
        } else {
            gray = (sample(0) * 30 + sample(1) * 59 + sample(2) * 11) / 100;
            if (s.color_type == 2 && s.has_transparent && raw(0) == s.transparent[0] && raw(1) == s.transparent[1] &&
                raw(2) == s.transparent[2]) {
                alpha = 0;
            }
            if (s.color_type == 6) {
                alpha = sample(3);
            }
        }
        const size_t index = size_t(dy) * out.width + dx;
        const uint8_t value = s.alpha ? gray : (gray * alpha + 255 * (255 - alpha) + 127) / 255;
        out.pixels[index] = value;
        if (s.alpha && !s.alpha->empty()) {
            (*s.alpha)[index] = alpha;
        }
    }
    return true;
}

static bool PngEmitFullRows(ImageStreamPngStream& s, RasterImage& out) {
    const size_t need = static_cast<size_t>(s.row_bytes) + 1;
    while (s.row_fill >= need && s.row_index < s.height) {
        const uint8_t filter = s.cur[0];
        if (!PngUnfilterRow(s.cur, s.row_index == 0 ? nullptr : s.prev, s.row_bytes, s.bpp, filter)) {
            ESP_LOGW(TAG, "decode=stream png bad filter %u", filter);
            return false;
        }
        if (!SamplePngRowToL8(s, s.cur + 1, static_cast<int>(s.row_index), out)) {
            return false;
        }
        std::memcpy(s.prev, s.cur + 1, static_cast<size_t>(s.row_bytes));
        s.row_index++;
        s.row_fill = 0;
    }
    return true;
}

static bool PngFeed(ImageStreamPngStream& s, const uint8_t* data, size_t len, bool finish, RasterImage& out) {
    if (!s.z_init) {
        s.z = {};
        s.z.zalloc = PngZalloc;
        s.z.zfree = PngZfree;
        s.z.opaque = s.work;
        const int status = inflateInit(&s.z);
        if (status != Z_OK) {
            if (s.error) {
                *s.error = status == Z_MEM_ERROR ? ImageDecodeError::kNoMemory : ImageDecodeError::kFailed;
            }
            return false;
        }
        s.z_init = true;
    }

    size_t in_off = 0;
    for (;;) {
        if (PngCancelled(s)) {
            return false;
        }
        if (s.z_end) {
            return in_off == len;
        }
        uint8_t excess;
        const bool rows_done = s.row_index >= s.height;
        const size_t capacity = rows_done ? 1 : (size_t(s.row_bytes) + 1 - s.row_fill);
        const size_t in_left = (data != nullptr && in_off < len) ? (len - in_off) : 0;
        s.z.next_in = (in_left > 0) ? const_cast<Bytef*>(data + in_off) : nullptr;
        s.z.avail_in = static_cast<uInt>(in_left);
        s.z.next_out = rows_done ? &excess : s.cur + s.row_fill;
        s.z.avail_out = static_cast<uInt>(capacity);
        const int zret = inflate(&s.z, finish ? Z_FINISH : Z_NO_FLUSH);
        const size_t took = in_left - s.z.avail_in;
        in_off += took;
        const size_t got = capacity - s.z.avail_out;
        if (rows_done && got != 0) {
            return false;
        }
        s.row_fill += got;

        if (zret != Z_OK && zret != Z_STREAM_END && zret != Z_BUF_ERROR) {
            if (s.error) {
                *s.error = zret == Z_MEM_ERROR ? ImageDecodeError::kNoMemory : ImageDecodeError::kInvalidData;
            }
            ESP_LOGW(TAG, "decode=stream png inflate err=%d", zret);
            return false;
        }
        if (!PngEmitFullRows(s, out)) {
            return false;
        }
        if (zret == Z_STREAM_END) {
            s.z_end = true;
            return s.row_index == s.height && s.row_fill == 0 && in_off == len;
        }
        if ((s.row_index & 31) == 0 && got != 0) {
            vTaskDelay(1);
        }
        if (in_off >= len && (!finish || got == 0)) {
            break;
        }
        if (got == 0 && took == 0) {
            return false;
        }
    }
    return true;
}

using ImageStreamPngReadFn = bool (*)(void* ctx, uint8_t* dst, size_t n);
using ImageStreamPngSkipFn = bool (*)(void* ctx, size_t n);

struct ImageStreamPngMem {
    const uint8_t* p = nullptr;  // PNG 输入数据
    size_t n = 0;                // 输入数据总字节数
    size_t off = 0;              // 当前读取偏移
};

static bool MemPngRead(void* ctx, uint8_t* dst, size_t n) {
    auto* m = static_cast<ImageStreamPngMem*>(ctx);
    if (m->off > m->n || n > m->n - m->off) {
        return false;
    }
    if (n > 0) {
        std::memcpy(dst, m->p + m->off, n);
    }
    m->off += n;
    return true;
}

static bool MemPngSkip(void* ctx, size_t n) {
    auto* m = static_cast<ImageStreamPngMem*>(ctx);
    if (m->off > m->n || n > m->n - m->off) {
        return false;
    }
    m->off += n;
    return true;
}

struct ImageStreamPngFile {
    FILE* file;                      // 当前输入文件
    StorageError* storage_error;      // 首次 I/O 失败的输出
    ImageDecodeCancelled cancelled;  // 调用方取消条件
    void* context;                   // 调用方状态
};

static bool FilePngRead(void* context, uint8_t* dst, size_t n) {
    auto* input = static_cast<ImageStreamPngFile*>(context);
    if (input->cancelled && input->cancelled(input->context)) {
        return false;
    }
    const auto count = std::fread(dst, 1, n, input->file);
    if (count != n && std::ferror(input->file)) {
        CaptureStorageError(input->storage_error, StorageStage::Read, errno);
    }
    return count == n;
}

static bool FilePngSkip(void* context, size_t n) {
    uint8_t buffer[256];
    while (n != 0) {
        const size_t count = std::min(n, sizeof(buffer));
        if (!FilePngRead(context, buffer, count)) {
            return false;
        }
        n -= count;
    }
    return true;
}

// 按行解压并缩放，仅保留当前行和上一行，避免分配完整 RGBA 图像。
static bool DecodePngRows(ImageStreamPngReadFn read, ImageStreamPngSkipFn skip, void* ctx, int max_w, int max_h,
                          RasterImage& out, ImageDecodeCancelled cancelled = nullptr, void* cancel_context = nullptr,
                          std::vector<uint8_t>* alpha = nullptr, ImageDecodeError* error = nullptr) {
    out.Reset();
    if (error) {
        *error = ImageDecodeError::kInvalidData;
    }
    const bool original_size = max_w == 0 && max_h == 0;
    FirmwareMemoryDemand demand(kPngWorkspaceBytes);
    std::vector<uint8_t>().swap(out.pixels);
    ImageStreamPngStream s{};
    s.alpha = alpha;
    s.error = error;
    if (alpha) {
        alpha->clear();
    }
    s.cancelled = cancelled;
    s.cancel_context = cancel_context;
    SemaphoreHandle_t mutex = PngMutex();
    if (mutex == nullptr) {
        if (error) {
            *error = ImageDecodeError::kNoMemory;
        }
        return false;
    }
    while (xSemaphoreTake(mutex, pdMS_TO_TICKS(20)) != pdTRUE) {
        if (PngCancelled(s)) {
            if (error) {
                *error = ImageDecodeError::kCancelled;
            }
            return false;
        }
    }
    ImageStreamPngLock lock{mutex};
    std::unique_ptr<ImageStreamPngWorkspace, decltype(&heap_caps_free)> work(nullptr, heap_caps_free);
    {
        std::lock_guard<std::mutex> budget_lock(firmware_psram_budget_mutex);
        if (FirmwarePsramCanAllocate(kPngWorkspaceBytes)) {
            work.reset(static_cast<ImageStreamPngWorkspace*>(
                heap_caps_aligned_calloc(16, 1, kPngWorkspaceBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
        }
    }
    if (!work || PngCancelled(s)) {
        if (error) {
            *error = PngCancelled(s) ? ImageDecodeError::kCancelled : ImageDecodeError::kNoMemory;
        }
        return false;
    }
    s.work = work.get();
    std::unique_ptr<uint8_t, decltype(&heap_caps_free)> row_buffer(nullptr, heap_caps_free);

    uint8_t sig[8];
    if (!read(ctx, sig, 8) || std::memcmp(sig, "\x89PNG\r\n\x1a\n", 8) != 0) {
        ESP_LOGW(TAG, "decode=stream png bad signature");
        return false;
    }

    uint8_t* io = work->io;

    const auto skip_bytes = [&](size_t bytes) {
        while (bytes != 0) {
            if (PngCancelled(s)) {
                return false;
            }
            const size_t count = std::min(bytes, kChunkIo);
            if (!skip(ctx, count)) {
                return false;
            }
            bytes -= count;
        }
        return true;
    };
    bool got_ihdr = false;
    bool done = false;
    bool ok = true;

    while (ok && !done) {
        if (PngCancelled(s)) {
            ok = false;
            break;
        }
        uint8_t hdr[8];
        if (!read(ctx, hdr, 8)) {
            ok = false;
            break;
        }
        const uint32_t len = RdBe32(hdr);
        if (len > INT_MAX || (!got_ihdr && std::memcmp(hdr + 4, "IHDR", 4) != 0)) {
            ok = false;
            break;
        }
        const char type[5] = {static_cast<char>(hdr[4]), static_cast<char>(hdr[5]), static_cast<char>(hdr[6]),
                              static_cast<char>(hdr[7]), 0};

        if (std::strcmp(type, "IHDR") == 0) {
            if (got_ihdr || len != 13 || !read(ctx, io, 13) || !skip_bytes(4)) {
                ok = false;
                break;
            }
            s.width = RdBe32(io);
            s.height = RdBe32(io + 4);
            s.bit_depth = io[8];
            s.color_type = io[9];
            const uint8_t interlace = io[12];
            if (interlace != 0 || io[10] != 0 || io[11] != 0) {
                if (error) {
                    *error = ImageDecodeError::kUnsupported;
                }
                ESP_LOGW(TAG, "decode=stream png interlaced unsupported");
                ok = false;
                break;
            }
            if ((s.bit_depth != 8 && s.bit_depth != 16) || (s.color_type == 3 && s.bit_depth != 8)) {
                if (error) {
                    *error = ImageDecodeError::kUnsupported;
                }
                ESP_LOGW(TAG, "decode=stream png bit_depth=%u unsupported", s.bit_depth);
                ok = false;
                break;
            }
            switch (s.color_type) {
                case 0:
                    s.bpp = 1;
                    break;
                case 2:
                    s.bpp = 3;
                    break;
                case 3:
                    s.bpp = 1;
                    break;
                case 4:
                    s.bpp = 2;
                    break;
                case 6:
                    s.bpp = 4;
                    break;
                default:
                    if (error) {
                        *error = ImageDecodeError::kUnsupported;
                    }
                    ESP_LOGW(TAG, "decode=stream png color_type=%u", s.color_type);
                    ok = false;
                    break;
            }
            if (!ok) {
                break;
            }
            s.bpp *= s.bit_depth / 8;
            const size_t row_bytes = static_cast<size_t>(s.width) * static_cast<size_t>(s.bpp);
            if (s.width == 0 || s.width > UINT16_MAX || s.height == 0 || s.height > INT_MAX) {
                if (error) {
                    *error = ImageDecodeError::kUnsupported;
                }
                ESP_LOGW(TAG, "decode=stream png size reject %ux%u row=%u", static_cast<unsigned>(s.width),
                         static_cast<unsigned>(s.height), static_cast<unsigned>(row_bytes));
                ok = false;
                break;
            }
            s.row_bytes = static_cast<int>(row_bytes);
            int dst_w = 0;
            int dst_h = 0;
            FitImageSize(static_cast<int>(s.width), static_cast<int>(s.height),
                         original_size ? static_cast<int>(s.width) : max_w,
                         original_size ? static_cast<int>(s.height) : max_h, &dst_w, &dst_h);
            const size_t output_bytes = size_t(dst_w) * dst_h;
            const bool size_rejected = dst_w <= 0 || dst_h <= 0 || dst_w > UINT16_MAX || dst_h > UINT16_MAX ||
                                       (!original_size && output_bytes > kMaxPngOutput);
            const size_t row_storage_bytes = row_bytes * 2 + 1;
            const size_t planes = alpha ? 2 : 1;
            if (size_rejected || output_bytes > (SIZE_MAX - row_storage_bytes) / planes) {
                if (error) {
                    *error = ImageDecodeError::kUnsupported;
                }
                ok = false;
                break;
            }
            const size_t needed = row_storage_bytes + output_bytes * planes;
            FirmwareMemoryDemand pixels_demand(needed);
            std::lock_guard<std::mutex> budget_lock(firmware_psram_budget_mutex);
            if (!FirmwarePsramCanAllocate(needed)) {
                if (error) {
                    *error = ImageDecodeError::kNoMemory;
                }
                ok = false;
                break;
            }
            row_buffer.reset(
                static_cast<uint8_t*>(heap_caps_malloc(row_bytes * 2 + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
            if (!row_buffer) {
                if (error) {
                    *error = ImageDecodeError::kNoMemory;
                }
                ok = false;
                break;
            }
            s.prev = row_buffer.get();
            s.cur = row_buffer.get() + row_bytes;
            std::memset(s.prev, 0, row_bytes);

            if (!AllocRasterL8(out, dst_w, dst_h) ||
                (output_bytes > 4096 && !esp_ptr_external_ram(out.pixels.data()))) {
                if (error) {
                    *error = ImageDecodeError::kNoMemory;
                }
                ESP_LOGW(TAG, "decode=stream png output reject %dx%d bytes=%u", dst_w, dst_h, unsigned(output_bytes));
                ok = false;
                break;
            }
            got_ihdr = true;
            if (alpha && (s.color_type == 4 || s.color_type == 6)) {
                alpha->assign(output_bytes, 255);
            }
            ESP_LOGI(TAG, "decode=stream png %ux%u type=%u depth=%u work=%u -> %dx%d", unsigned(s.width),
                     unsigned(s.height), s.color_type, s.bit_depth, unsigned(kPngWorkspaceBytes), dst_w, dst_h);
        } else if (std::strcmp(type, "PLTE") == 0) {
            if (s.z_init || len == 0 || (len % 3) != 0 || len > 256 * 3 || len > kChunkIo || !read(ctx, io, len) ||
                !skip_bytes(4)) {
                ok = false;
                break;
            }
            if (s.pal == nullptr) {
                s.pal = work->palette;
            }
            s.pal_n = static_cast<int>(len / 3);
            for (int i = 0; i < s.pal_n; ++i) {
                s.pal[i * 4 + 0] = io[i * 3 + 0];
                s.pal[i * 4 + 1] = io[i * 3 + 1];
                s.pal[i * 4 + 2] = io[i * 3 + 2];
                s.pal[i * 4 + 3] = 255;
            }
        } else if (std::strcmp(type, "tRNS") == 0) {
            if (s.z_init) {
                ok = false;
                break;
            }
            if (alpha && got_ihdr) {
                FirmwareMemoryDemand alpha_demand(out.pixels.size());
                std::lock_guard<std::mutex> budget_lock(firmware_psram_budget_mutex);
                if (alpha->capacity() < out.pixels.size() &&
                    !FirmwarePsramCanAllocate(out.pixels.size())) {
                    if (error) {
                        *error = ImageDecodeError::kNoMemory;
                    }
                    ok = false;
                    break;
                }
                alpha->assign(out.pixels.size(), 255);
            }
            if (s.color_type == 0 || s.color_type == 2) {
                const unsigned channels = s.color_type == 0 ? 1 : 3;
                if (len != channels * 2 || !read(ctx, io, len) || !skip_bytes(4)) {
                    ok = false;
                    break;
                }
                for (unsigned i = 0; i < channels; ++i) {
                    s.transparent[i] = static_cast<uint16_t>((static_cast<unsigned>(io[i * 2]) << 8) | io[i * 2 + 1]);
                }
                s.has_transparent = true;
            } else if (s.color_type == 3 && s.pal != nullptr && len > 0 && len <= static_cast<uint32_t>(s.pal_n) &&
                       len <= kChunkIo) {
                if (!read(ctx, io, len) || !skip_bytes(4)) {
                    ok = false;
                    break;
                }
                for (uint32_t i = 0; i < len; ++i) {
                    s.pal[i * 4 + 3] = io[i];
                }
            } else if (!skip_bytes(static_cast<size_t>(len) + 4)) {
                ok = false;
                break;
            }
        } else if (std::strcmp(type, "IDAT") == 0) {
            if (!got_ihdr || (s.color_type == 3 && s.pal_n <= 0)) {
                ok = false;
                break;
            }
            uint32_t left = len;
            while (left > 0) {
                if (PngCancelled(s)) {
                    ok = false;
                    break;
                }
                const size_t n = left > kChunkIo ? kChunkIo : left;
                if (!read(ctx, io, n)) {
                    ok = false;
                    break;
                }
                if (!PngFeed(s, io, n, false, out)) {
                    ok = false;
                    break;
                }
                left -= static_cast<uint32_t>(n);
            }
            if (!ok || !skip_bytes(4)) {
                ok = false;
                break;
            }
        } else if (std::strcmp(type, "IEND") == 0) {
            if (len != 0 || !skip_bytes(4)) {
                ok = false;
                break;
            }
            if (got_ihdr && !s.z_end) {
                ok = PngFeed(s, nullptr, 0, true, out);
            }
            done = true;
        } else if (!skip_bytes(static_cast<size_t>(len) + 4)) {
            ok = false;
            break;
        }
    }

    const uint32_t rows = s.row_index;
    const uint32_t h = s.height;
    PngStreamFree(s);

    if (!ok || !done || !got_ihdr || !s.z_end || PngCancelled(s) || out.empty() || rows != h) {
        if (error && PngCancelled(s)) {
            *error = ImageDecodeError::kCancelled;
        }
        if (alpha) {
            alpha->clear();
        }
        if (ok && got_ihdr && rows < h) {
            ESP_LOGW(TAG, "decode=stream png incomplete rows %u/%u", static_cast<unsigned>(rows),
                     static_cast<unsigned>(h));
        }
        out.Reset();
        std::vector<uint8_t>().swap(out.pixels);
        return false;
    }
    out.BindDsc();
    if (error) {
        *error = ImageDecodeError::kNone;
    }
    return true;
}

static bool InputPngRead(void* context, uint8_t* bytes, size_t size) {
    const auto& input = *static_cast<const ImageDecodeInput*>(context);
    size_t consumed = 0;
    while (consumed < size) {
        const size_t got = input.read(input.context, bytes + consumed, size - consumed);
        if (got == 0 || got > size - consumed) {
            return false;
        }
        consumed += got;
    }
    return true;
}

static bool InputPngSkip(void* context, size_t size) {
    const auto& input = *static_cast<const ImageDecodeInput*>(context);
    while (size != 0) {
        const size_t got = input.read(input.context, nullptr, size);
        if (got == 0 || got > size) {
            return false;
        }
        size -= got;
    }
    return true;
}

static bool DecodeJpegSource(const ImageDecodeInput& input, FILE* file, int max_w, int max_h, RasterImage& out,
                             ImageDecodeCancelled cancelled, void* context, ImageDecodeError* error) {
    out.Reset();
    if (error) {
        *error = ImageDecodeError::kInvalidArgument;
    }
    if (!input.read || !((max_w == 0 && max_h == 0) || (max_w > 0 && max_h > 0))) {
        return false;
    }
    if (cancelled && cancelled(context)) {
        if (error) {
            *error = ImageDecodeError::kCancelled;
        }
        return false;
    }
    #if IMAGE_HAS_ROM_JPEG
    ImageStreamJpegCtx ctx{};
    ctx.input = input;
    ctx.file = file;
    ctx.cancelled = cancelled;
    ctx.user = context;
    ctx.error = error;
    return DecodeJpegInput(ctx, max_w, max_h, out);
    #else
    (void)file;
    if (error) {
        *error = ImageDecodeError::kUnsupported;
    }
    return false;
    #endif
}

bool DecodeJpegStreamToL8(const ImageDecodeInput& input, int max_w, int max_h, RasterImage& out,
                          ImageDecodeCancelled cancelled, void* context, ImageDecodeError* error) {
    return DecodeJpegSource(input, nullptr, max_w, max_h, out, cancelled, context, error);
}

bool DecodePngStreamToL8(const ImageDecodeInput& input, int max_w, int max_h, RasterImage& out,
                         ImageDecodeCancelled cancelled, void* context, ImageDecodeError* error) {
    if (!input.read || !((max_w == 0 && max_h == 0) || (max_w > 0 && max_h > 0))) {
        out.Reset();
        if (error) {
            *error = ImageDecodeError::kInvalidArgument;
        }
        return false;
    }
    auto borrowed = input;
    return DecodePngRows(InputPngRead, InputPngSkip, &borrowed, max_w, max_h, out, cancelled, context, nullptr, error);
}

struct ImageStreamJpegFile {
    FILE* file;
    StorageError* storage_error;
};

static size_t ReadJpegFile(void* context, uint8_t* bytes, size_t size) {
    auto* input = static_cast<ImageStreamJpegFile*>(context);
    if (!bytes) {
        if (std::fseek(input->file, size, SEEK_CUR) == 0) {
            return size;
        }
        CaptureStorageError(input->storage_error, StorageStage::Seek, errno);
        return 0;
    }
    const auto count = std::fread(bytes, 1, size, input->file);
    if (count != size && std::ferror(input->file)) {
        CaptureStorageError(input->storage_error, StorageStage::Read, errno);
    }
    return count;
}

bool DecodeJpegFileToL8(FILE* input, int max_w, int max_h, RasterImage& out, ImageDecodeCancelled cancelled,
                        void* context, ImageDecodeError* error, StorageError* storage_error) {
    if (storage_error) {
        *storage_error = {};
    }
    if (!input) {
        out.Reset();
        if (error) {
            *error = ImageDecodeError::kInvalidArgument;
        }
        return false;
    }
    ImageStreamJpegFile source{input, storage_error};
    const bool ok = DecodeJpegSource({&source, ReadJpegFile}, input, max_w, max_h, out, cancelled, context, error);
    if (!ok && storage_error && *storage_error && error && !(cancelled && cancelled(context))) {
        *error = ImageDecodeError::kFileIo;
    }
    return ok;
}

bool DecodePngMemoryToL8(const uint8_t* data, size_t len, int max_w, int max_h, RasterImage& out,
                         ImageDecodeCancelled cancelled, void* context, ImageDecodeError* error) {
    if (data == nullptr || len < 8 || ((max_w != 0 || max_h != 0) && (max_w <= 0 || max_h <= 0))) {
        out.Reset();
        if (error) {
            *error = ImageDecodeError::kInvalidArgument;
        }
        return false;
    }
    ImageStreamPngMem mem{data, len, 0};
    return DecodePngRows(MemPngRead, MemPngSkip, &mem, max_w, max_h, out, cancelled, context, nullptr, error);
}

bool DecodePngFileToL8(const char* path, int max_w, int max_h, RasterImage& out, ImageDecodeCancelled cancelled,
                       void* context, std::vector<uint8_t>* alpha, ImageDecodeError* error, StorageError* storage_error) try {
    if (storage_error) {
        *storage_error = {};
    }
    out.Reset();
    if (alpha) {
        alpha->clear();
    }
    if (path == nullptr || ((max_w != 0 || max_h != 0) && (max_w <= 0 || max_h <= 0)) ||
        (cancelled && cancelled(context))) {
        if (error) {
            *error =
                cancelled && cancelled(context) ? ImageDecodeError::kCancelled : ImageDecodeError::kInvalidArgument;
        }
        return false;
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path, "rb"), std::fclose);
    if (!file) {
        CaptureStorageError(storage_error, StorageStage::Open, errno);
        if (error) {
            *error = ImageDecodeError::kFileIo;
        }
        return false;
    }
    ImageStreamPngFile input{file.get(), storage_error, cancelled, context};
    const bool ok =
        DecodePngRows(FilePngRead, FilePngSkip, &input, max_w, max_h, out, cancelled, context, alpha, error);
    if (!ok && error) {
        if (cancelled && cancelled(context)) {
            *error = ImageDecodeError::kCancelled;
        } else if (std::ferror(file.get())) {
            *error = ImageDecodeError::kFileIo;
        }
    }
    return ok;
} catch (const std::bad_alloc&) {
    out.Reset();
    if (alpha) {
        alpha->clear();
    }
    if (error) {
        *error = ImageDecodeError::kNoMemory;
    }
    return false;
}
