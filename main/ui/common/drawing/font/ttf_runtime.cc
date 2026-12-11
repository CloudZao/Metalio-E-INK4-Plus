#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <ft2build.h>
#include FT_ADVANCES_H
#include FT_MODULE_H
#include "ttf_runtime.h"
#include "infra/diagnostics/firmware_memory.h"
#include "infra/tasks/task_create.h"
#include "boards/common/storage/sd_access.h"
#include "ttf_face.h"

static constexpr const char* TAG = "ttf_runtime";
static constexpr size_t kMetricCount = 2048;
static constexpr size_t kAdvanceCount = 65536;               // BMP 码点的准确步进缓存
static constexpr uint16_t kAdvanceUnknown = UINT16_MAX;      // 尚未测量，回退完整字形度量
static constexpr uint16_t kAdvanceMissing = UINT16_MAX - 1;  // 字体缺字，保留 LVGL 回退行为
static constexpr size_t kBitmapCount = 1024;
static constexpr size_t kBitmapBudget = 1024 * 1024;
static constexpr size_t kBitmapMinimum = 384 * 1024;
static constexpr size_t kUiBitmapBudget = 128 * 1024; // 系统字体按字号保留的位图缓存
static constexpr size_t kCacheWays = 4;
static constexpr size_t kPrewarmBatch = 32;
static constexpr uint32_t kWorkerStack = 48 * 1024;
static constexpr int64_t kErrorLogIntervalUs = 5 * 1000 * 1000;
enum class TtfRuntimeOperation {
    kOpen,     // 打开字体
    kMetrics,  // 查询字形度量
    kAdvance,  // 仅查询分页步进，不加载字形轮廓
    kBitmap,   // 读取字形位图
    kPrewarm,  // 批量预热码点
    kClose,    // 关闭字体
};

struct TtfRuntimeMetric {
    uint32_t codepoint = UINT32_MAX;  // 缓存码点；UINT32_MAX 表示无效
    uint32_t glyph = 0;               // 0 表示源字体缺字
    uint16_t advance = 0;             // 水平步进像素
    uint16_t width = 0, height = 0;   // 栅格化后的字形边界
    int16_t left = 0, bottom = 0;     // 相对基线的偏移
};

struct TtfRuntimeBitmap {
    uint32_t glyph = 0;              // 缓存字形索引
    uint16_t width = 0, height = 0;  // 紧密排列的 A8 位图尺寸
    uint64_t position = 0;           // 环形缓冲中的单调写入位置
};

struct TtfRuntimeRequest {
    TtfRuntimeOperation operation;                 // 同步字体操作
    const char* path = nullptr;                    // 仅打开时使用
    int size_px = 0;                               // 目标像素字号
    uint32_t glyph = 0;                            // 度量时为码点，绘制时为字形索引
    TtfRuntimeMetric* metric = nullptr;            // 度量输出
    lv_draw_buf_t* bitmap = nullptr;               // 调用方提供的 A8 缓冲
    const uint32_t* codepoints = nullptr;          // 预热时使用的码点列表
    size_t count = 0;                              // 待预热码点数量
    const std::atomic<bool>* cancelled = nullptr;  // 可中断的页面预热请求
    int error = 0; // 当前请求的原始错误码
    bool ok = false;                               // 操作结果
};

struct TtfRuntime {
    bool system_ui = false;                                // 系统界面使用较小的可选缓存
    lv_font_t font{};                                       // 提供给正文渲染和 LVGL 的字体
    lv_font_t layout_font{};                                // 仅提供准确步进的分页字体视图
    uint16_t* advances = nullptr;                           // BMP 步进缓存，可选 PSRAM 128 KiB
    FT_Library library = nullptr;                           // 仅字体任务访问
    FT_Face face = nullptr;                                 // 仅字体任务访问
    uint32_t loaded_glyph = 0;                              // FreeType 当前已加载的字形
    bool rendered = false;                                  // 当前字形是否已生成位图
    std::atomic<bool> io_failed{false};                     // 本次 FreeType 操作的文件读取状态
    QueueHandle_t queue = nullptr;                          // 同步请求队列
    SemaphoreHandle_t done = nullptr;                       // 单个请求的完成通知
    TaskHandle_t task = nullptr;                            // 使用独立大栈的字体任务
    std::unique_ptr<FirmwareCacheReclaimer> reclaimer; // 关闭字体前注销回收入口
    std::mutex mutex;                                       // 串行化 UI 和排版任务的请求与缓存访问
    TtfRuntimeMetric* metrics = nullptr;                    // PSRAM 中的有界字形度量缓存
    TtfRuntimeBitmap* bitmaps = nullptr;                    // PSRAM 中的位图缓存索引
    std::atomic<bool> reclaim_pending{false}; // 在持锁工作结束后归还可选位图
    uint8_t* pixels = nullptr;                              // 有容量上限的 A8 环形缓冲
    size_t bitmap_budget = 0;                              // 实际持有的位图缓存容量
    uint8_t metric_next[kMetricCount / kCacheWays]{};       // 每组度量缓存的轮换淘汰位置
    uint8_t bitmap_slot_next[kBitmapCount / kCacheWays]{};  // 每组位图缓存的轮换淘汰位置
    uint64_t bitmap_next = 0;                               // 下一次位图写入的单调位置
    int64_t error_log_us = -kErrorLogIntervalUs;            // 上次错误日志时间
    unsigned suppressed_errors = 0;                         // 当前限频窗口内抑制的错误数量
};

static void* AllocateFontMemory(FT_Memory, long bytes) {
    if (bytes <= 0) {
        return nullptr;
    }
    return FirmwareAllocatePsram(static_cast<size_t>(bytes));
}

static void FreeFontMemory(FT_Memory, void* memory) {
    heap_caps_free(memory);
}

static void* ReallocateFontMemory(FT_Memory, long previous_bytes, long bytes, void* memory) {
    if (bytes <= 0) {
        heap_caps_free(memory);
        return nullptr;
    }
    FirmwareMemoryDemand demand(bytes > previous_bytes ? static_cast<size_t>(bytes) : 0);
    std::lock_guard<std::mutex> lock(firmware_psram_budget_mutex);
    if (bytes > previous_bytes && !FirmwarePsramCanAllocate(static_cast<size_t>(bytes))) {
        return nullptr;
    }
    return heap_caps_realloc(memory, static_cast<size_t>(bytes), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static FT_MemoryRec_ s_font_memory = {nullptr, AllocateFontMemory, FreeFontMemory, ReallocateFontMemory};

static void ReportError(TtfRuntime& font, const char* operation, FT_Error error, uint32_t glyph = 0) {
    if (SdAccessIsQuiescing()) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (now - font.error_log_us < kErrorLogIntervalUs) {
        ++font.suppressed_errors;
        return;
    }
    ESP_LOGW(TAG, "%s failed error=0x%x glyph=%lu suppressed=%u", operation, static_cast<unsigned>(error),
             static_cast<unsigned long>(glyph), font.suppressed_errors);
    font.error_log_us = now;
    font.suppressed_errors = 0;
}

static size_t CacheIndex(uint32_t key, size_t count) {
    const uint32_t hash = key * 2654435761u;
    return ((static_cast<uint64_t>(hash) * (count / kCacheWays)) >> 32) * kCacheWays;
}

static bool LoadGlyph(TtfRuntime& font, uint32_t glyph, bool render) {
    font.io_failed.store(false);
    FT_Error error = 0;
    if (font.loaded_glyph != glyph) {
        font.loaded_glyph = 0;
        font.rendered = false;
        // 绘制所需的轮廓与边界；分页步进优先从字体度量表读取。
        error = FT_Load_Glyph(font.face, glyph, FT_LOAD_BITMAP_METRICS_ONLY | FT_LOAD_TARGET_NORMAL);
        if (error == 0 && !font.io_failed.load()) {
            font.loaded_glyph = glyph;
        }
    }
    if (error == 0 && !font.io_failed.load() && render && !font.rendered) {
        // 位图字体的 metrics-only 加载不持有像素，需重新读取该字形。
        if (font.face->glyph->format == FT_GLYPH_FORMAT_BITMAP) {
            error = FT_Load_Glyph(font.face, glyph, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL);
        } else {
            error = FT_Render_Glyph(font.face->glyph, FT_RENDER_MODE_NORMAL);
        }
        font.rendered = error == 0 && !font.io_failed.load();
    }
    if (font.io_failed.load()) {
        error = FT_Err_Invalid_Stream_Read;
    }
    if (error != 0) {
        font.loaded_glyph = 0;
        font.rendered = false;
        ReportError(font, render ? "render glyph" : "load metrics", error, glyph);
        return false;
    }
    return true;
}

static TtfRuntimeMetric* FindMetric(TtfRuntime& font, uint32_t codepoint) {
    const size_t base = CacheIndex(codepoint, kMetricCount);
    for (size_t i = 0; i < kCacheWays; ++i) {
        auto& metric = font.metrics[base + i];
        if (metric.codepoint == codepoint) {
            return &metric;
        }
    }
    return nullptr;
}

static void CacheAdvance(TtfRuntime& font, const TtfRuntimeMetric& metric) {
    if (!font.advances || metric.codepoint >= kAdvanceCount) {
        return;
    }
    if (metric.glyph == 0) {
        font.advances[metric.codepoint] = kAdvanceMissing;
    } else if (metric.advance < kAdvanceMissing) {
        font.advances[metric.codepoint] = metric.advance;
    }
}

static bool FastAdvance(TtfRuntime& font, uint32_t glyph, uint16_t& advance) {
    FT_Fixed value = 0;
    if (FT_Get_Advance(font.face, glyph, FT_LOAD_NO_HINTING | FT_ADVANCE_FLAG_FAST_ONLY, &value) != 0 ||
        font.io_failed.load()) {
        return false;
    }
    advance = std::clamp<int64_t>((static_cast<int64_t>(value) + 0x8000) >> 16, 0, kAdvanceMissing - 1);
    return true;
}

static TtfRuntimeMetric* LoadMetric(TtfRuntime& font, uint32_t codepoint) {
    if (auto* cached = FindMetric(font, codepoint)) {
        return cached;
    }
    font.io_failed.store(false);
    const auto glyph = FT_Get_Char_Index(font.face, codepoint);
    if (font.io_failed.load()) {
        ReportError(font, "lookup character", FT_Err_Invalid_Stream_Read);
        return nullptr;
    }
    TtfRuntimeMetric value{};
    value.codepoint = codepoint;
    value.glyph = glyph;
    if (glyph != 0) {
        if (!LoadGlyph(font, glyph, false)) {
            return nullptr;
        }
        const auto slot = font.face->glyph;
        if (slot->bitmap.width > UINT16_MAX || slot->bitmap.rows > UINT16_MAX) {
            ReportError(font, "glyph bounds", FT_Err_Invalid_Pixel_Size, glyph);
            return nullptr;
        }
        value.advance = std::clamp<long>((slot->advance.x + 32) >> 6, 0, UINT16_MAX);
        uint16_t advance = 0;
        if (font.advances && codepoint < kAdvanceCount && font.advances[codepoint] < kAdvanceMissing) {
            value.advance = font.advances[codepoint];
        } else if (FastAdvance(font, glyph, advance)) {
            value.advance = advance;
        }
        if (font.io_failed.load()) {
            return nullptr;
        }
        value.width = slot->bitmap.width;
        value.height = slot->bitmap.rows;
        value.left = slot->bitmap_left;
        value.bottom = slot->bitmap_top - static_cast<int>(slot->bitmap.rows);
    }
    const size_t base = CacheIndex(codepoint, kMetricCount);
    size_t slot = base + font.metric_next[base / kCacheWays]++ % kCacheWays;
    for (size_t i = 0; i < kCacheWays; ++i) {
        if (font.metrics[base + i].codepoint == UINT32_MAX) {
            slot = base + i;
            break;
        }
    }
    auto& metric = font.metrics[slot];
    metric = value;
    CacheAdvance(font, value);
    return &metric;
}

static bool LoadAdvance(TtfRuntime& font, uint32_t codepoint, TtfRuntimeMetric& metric) {
    if (const auto* cached = FindMetric(font, codepoint)) {
        metric = *cached;
        return true;
    }
    font.io_failed.store(false);
    metric.codepoint = codepoint;
    metric.glyph = FT_Get_Char_Index(font.face, codepoint);
    if (font.io_failed.load()) {
        return false;
    }
    if (metric.glyph == 0 || FastAdvance(font, metric.glyph, metric.advance)) {
        CacheAdvance(font, metric);
        return true;
    }
    if (font.io_failed.load()) {
        return false;
    }
    const auto* full = LoadMetric(font, codepoint);
    if (!full) {
        return false;
    }
    metric = *full;
    return true;
}

static const TtfRuntimeBitmap* FindBitmap(TtfRuntime& font, uint32_t glyph) {
    if (glyph == 0 || !font.pixels) {
        return nullptr;
    }
    const size_t base = CacheIndex(glyph, kBitmapCount);
    for (size_t i = 0; i < kCacheWays; ++i) {
        const auto& bitmap = font.bitmaps[base + i];
        if (bitmap.glyph == glyph && font.bitmap_next - bitmap.position <= font.bitmap_budget) {
            return &bitmap;
        }
    }
    return nullptr;
}

static bool CopyBitmap(TtfRuntime& font, uint32_t glyph, const uint8_t* pixels, uint32_t width, uint32_t height,
                       lv_draw_buf_t& output) {
    const uint32_t stride =
        output.header.stride ? output.header.stride : lv_draw_buf_width_to_stride(width, LV_COLOR_FORMAT_A8);
    const size_t bytes = static_cast<size_t>(stride) * height;
    if (stride < width || bytes > output.data_size) {
        char operation[112];
        std::snprintf(operation, sizeof(operation), "bitmap buffer %ux%u stride=%lu capacity=%lu",
                      static_cast<unsigned>(width), static_cast<unsigned>(height), static_cast<unsigned long>(stride),
                      static_cast<unsigned long>(output.data_size));
        ReportError(font, operation, FT_Err_Array_Too_Large, glyph);
        return false;
    }
    std::memset(output.data, 0, bytes);
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(output.data + y * stride, pixels + y * width, width);
    }
    output.header.w = width;
    output.header.h = height;
    output.header.stride = stride;
    output.header.cf = LV_COLOR_FORMAT_A8;
    return true;
}

static void ReleaseRuntimeBitmaps(TtfRuntime& font) {
    if (!font.pixels) {
        return;
    }
    heap_caps_free(font.pixels);
    font.pixels = nullptr;
    font.bitmap_budget = 0;
    font.bitmap_next = 0;
    std::fill_n(font.bitmaps, kBitmapCount, TtfRuntimeBitmap{});
}

static void ReclaimRuntimeFont(void* context) {
    auto& font = *static_cast<TtfRuntime*>(context);
    font.reclaim_pending.store(true);
    std::unique_lock<std::mutex> lock(font.mutex, std::try_to_lock);
    if (lock.owns_lock() && font.reclaim_pending.exchange(false)) {
        ReleaseRuntimeBitmaps(font);
    }
}

static void CopyFontBitmapRows(const FT_Bitmap& source, uint8_t* destination, size_t stride) {
    for (unsigned y = 0; y < source.rows; ++y) {
        const auto* row = source.pitch >= 0 ? source.buffer + y * source.pitch
                                            : source.buffer + (source.rows - 1 - y) * -source.pitch;
        auto* target = destination + y * stride;
        if (source.pixel_mode == FT_PIXEL_MODE_GRAY) {
            std::memcpy(target, row, source.width);
        } else {
            for (unsigned x = 0; x < source.width; ++x) {
                target[x] = (row[x / 8] & (0x80 >> (x % 8))) ? 255 : 0;
            }
        }
    }
}

static bool RenderBitmap(TtfRuntime& font, uint32_t glyph, lv_draw_buf_t* output) {
    if (!font.pixels && font.reclaimer) {
        const size_t budget = font.system_ui ? kUiBitmapBudget : kBitmapMinimum;
        FirmwarePrefetchScope cache(budget);
        if (cache.Valid()) {
            std::lock_guard<std::mutex> budget_lock(firmware_psram_budget_mutex);
            font.pixels = FirmwarePsramCanAllocate(budget)
                ? static_cast<uint8_t*>(heap_caps_malloc(budget, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) : nullptr;
            if (font.pixels) {
                font.bitmap_budget = budget;
            }
        }
    }
    if (!font.pixels && !output) {
        return true;
    }
    if (const auto* cached = FindBitmap(font, glyph)) {
        return !output || CopyBitmap(font, glyph, font.pixels + cached->position % font.bitmap_budget, cached->width,
                                     cached->height, *output);
    }
    if (!LoadGlyph(font, glyph, true)) {
        return false;
    }
    const auto& source = font.face->glyph->bitmap;
    if (source.pixel_mode != FT_PIXEL_MODE_GRAY && source.pixel_mode != FT_PIXEL_MODE_MONO) {
        ReportError(font, "pixel format", FT_Err_Unimplemented_Feature, glyph);
        return false;
    }
    const size_t bytes = static_cast<size_t>(source.width) * source.rows;
    if (bytes == 0) {
        return true;
    }
    if (!font.pixels) {
        const uint32_t stride = output->header.stride ? output->header.stride
                                                      : lv_draw_buf_width_to_stride(source.width, LV_COLOR_FORMAT_A8);
        if (stride < source.width || size_t(stride) * source.rows > output->data_size) {
            ReportError(font, "uncached bitmap bounds", FT_Err_Array_Too_Large, glyph);
            return false;
        }
        std::memset(output->data, 0, size_t(stride) * source.rows);
        CopyFontBitmapRows(source, output->data, stride);
        output->header.w = source.width;
        output->header.h = source.rows;
        output->header.stride = stride;
        output->header.cf = LV_COLOR_FORMAT_A8;
        return true;
    }
    if (bytes > font.bitmap_budget || source.width > UINT16_MAX || source.rows > UINT16_MAX) {
        ReportError(font, "bitmap bounds", FT_Err_Invalid_Pixel_Size, glyph);
        return false;
    }
    const size_t offset = font.bitmap_next % font.bitmap_budget;
    if (offset + bytes > font.bitmap_budget) {
        font.bitmap_next += font.bitmap_budget - offset;
    }
    const size_t base = CacheIndex(glyph, kBitmapCount);
    size_t slot = base + font.bitmap_slot_next[base / kCacheWays]++ % kCacheWays;
    for (size_t i = 0; i < kCacheWays; ++i) {
        const auto& entry = font.bitmaps[base + i];
        if (entry.glyph == 0 || font.bitmap_next - entry.position > font.bitmap_budget) {
            slot = base + i;
            break;
        }
    }
    auto& cached = font.bitmaps[slot];
    cached = {glyph, static_cast<uint16_t>(source.width), static_cast<uint16_t>(source.rows), font.bitmap_next};
    auto* destination = font.pixels + font.bitmap_next % font.bitmap_budget;
    CopyFontBitmapRows(source, destination, source.width);
    font.bitmap_next += bytes;
    return !output || CopyBitmap(font, glyph, destination, source.width, source.rows, *output);
}

static bool Execute(TtfRuntime& font, TtfRuntimeRequest& request) {
    if (request.operation == TtfRuntimeOperation::kClose) {
        if (font.face) {
            FT_Done_Face(font.face);
        }
        if (font.library) {
            FT_Done_Library(font.library);
        }
        font.face = nullptr;
        font.library = nullptr;
        return true;
    }
    // 已打开字体的度量查询须完成开书收尾，不能因待机而退化为缺字宽度。
    if (SdAccessIsQuiescing() && request.operation != TtfRuntimeOperation::kMetrics &&
        request.operation != TtfRuntimeOperation::kAdvance) {
        return false;
    }
    if (request.operation == TtfRuntimeOperation::kOpen) {
        FT_Error error = FT_New_Library(&s_font_memory, &font.library);
        if (error != 0) {
            font.library = nullptr;
            request.error = error;
            ReportError(font, "initialize FreeType", error);
            return false;
        }
        FT_Add_Default_Modules(font.library);
        if (!TtfOpenFace(font.library, request.path, &font.face, &font.io_failed, &error, font.system_ui)) {
            request.error = error;
            ReportError(font, "open font", error);
            return false;
        }
        error = FT_Set_Pixel_Sizes(font.face, 0, request.size_px);
        if (error != 0) {
            request.error = error;
            ReportError(font, "set size", error);
            return false;
        }
        const int ascender = font.face->size->metrics.ascender >> 6;
        const int descender = std::max<int>(0, -(font.face->size->metrics.descender >> 6));
        font.font.line_height = std::max(1, ascender + descender);
        font.font.base_line = descender;
        font.font.underline_position = -2;
        font.font.underline_thickness = 1;
        return true;
    }
    const bool glyph_request =
        request.operation == TtfRuntimeOperation::kMetrics || request.operation == TtfRuntimeOperation::kBitmap;
    TtfFaceGlyphReadScope read_scope(font.system_ui && glyph_request ? font.face : nullptr);
    if (request.operation == TtfRuntimeOperation::kMetrics) {
        const auto* metric = LoadMetric(font, request.glyph);
        if (!metric) {
            return false;
        }
        *request.metric = *metric;
        return true;
    }
    if (request.operation == TtfRuntimeOperation::kAdvance) {
        return LoadAdvance(font, request.glyph, *request.metric);
    }
    if (request.operation == TtfRuntimeOperation::kPrewarm) {
        int64_t yielded_us = esp_timer_get_time();
        for (size_t i = 0; i < request.count; ++i) {
            if ((SdAccessIsQuiescing()) || (request.cancelled && request.cancelled->load())) {
                return false;
            }
            const auto* metric = LoadMetric(font, request.codepoints[i]);
            if (!metric) {
                return false;
            }
            if (metric->glyph != 0 && !RenderBitmap(font, metric->glyph, nullptr)) {
                return false;
            }
            if (esp_timer_get_time() - yielded_us >= 20000) {
                vTaskDelay(1);
                yielded_us = esp_timer_get_time();
            }
        }
        return true;
    }
    return RenderBitmap(font, request.glyph, request.bitmap);
}

static void Worker(void* context) {
    auto& font = *static_cast<TtfRuntime*>(context);
    TtfRuntimeRequest* request = nullptr;
    while (xQueueReceive(font.queue, &request, portMAX_DELAY) == pdTRUE) {
        request->ok = Execute(font, *request);
        xSemaphoreGive(font.done);
    }
    vTaskDeleteWithCaps(nullptr);
}

static bool Send(TtfRuntime& font, TtfRuntimeRequest& request) {
    auto* pointer = &request;
    if (xQueueSend(font.queue, &pointer, portMAX_DELAY) != pdTRUE ||
        xSemaphoreTake(font.done, portMAX_DELAY) != pdTRUE) {
        ReportError(font, "worker synchronization", FT_Err_Invalid_Argument);
        return false;
    }
    if (font.reclaim_pending.exchange(false)) {
        ReleaseRuntimeBitmaps(font);
    }
    return request.ok;
}

static bool GetMetrics(const lv_font_t* lv_font, lv_font_glyph_dsc_t* output, uint32_t codepoint, uint32_t /*next*/) {
    auto& font = *static_cast<TtfRuntime*>(const_cast<void*>(lv_font->dsc));
    const bool tab = codepoint == '\t';
    if (tab) {
        codepoint = ' ';
    }
    std::lock_guard<std::mutex> lock(font.mutex);
    TtfRuntimeMetric value{};
    const TtfRuntimeMetric* metric = FindMetric(font, codepoint);
    if (!metric) {
        TtfRuntimeRequest request{TtfRuntimeOperation::kMetrics};
        request.glyph = codepoint;
        request.metric = &value;
        if (!Send(font, request)) {
            return false;
        }
        metric = &value;
    }
    if (metric->glyph == 0) {
        return false;
    }
    *output = {};
    output->adv_w = metric->advance;
    if (tab) {
        output->adv_w = std::min<unsigned>(UINT16_MAX, output->adv_w * 2u);
    }
    output->box_w = metric->width;
    output->box_h = metric->height;
    output->ofs_x = metric->left;
    output->ofs_y = metric->bottom;
    output->format = LV_FONT_GLYPH_FORMAT_A8;
    output->gid.index = metric->glyph;
    return true;
}

static bool GetLayoutMetrics(const lv_font_t* lv_font, lv_font_glyph_dsc_t* output, uint32_t codepoint, uint32_t next) {
    auto& font = *static_cast<TtfRuntime*>(const_cast<void*>(lv_font->dsc));
    const bool tab = codepoint == '\t';
    const uint32_t key = tab ? ' ' : codepoint;
    if (font.advances && key < kAdvanceCount) {
        std::lock_guard<std::mutex> lock(font.mutex);
        uint16_t advance = font.advances[key];
        if (advance == kAdvanceUnknown) {
            TtfRuntimeMetric metric{};
            TtfRuntimeRequest request{TtfRuntimeOperation::kAdvance};
            request.glyph = key;
            request.metric = &metric;
            if (!Send(font, request)) {
                return false;
            }
            advance = metric.glyph == 0 ? kAdvanceMissing : metric.advance;
        }
        if (advance == kAdvanceMissing) {
            return false;
        }
        if (advance != kAdvanceUnknown) {
            *output = {};
            output->adv_w = tab ? std::min<unsigned>(UINT16_MAX, advance * 2u) : advance;
            output->format = LV_FONT_GLYPH_FORMAT_A8;
            return true;
        }
    }
    return GetMetrics(lv_font, output, codepoint, next);
}

static const void* GetBitmap(lv_font_glyph_dsc_t* dsc, lv_draw_buf_t* output) {
    if (!output || !output->data || dsc->req_raw_bitmap || dsc->box_w == 0 || dsc->box_h == 0) {
        return nullptr;
    }
    auto& font = *static_cast<TtfRuntime*>(const_cast<void*>(dsc->resolved_font->dsc));
    std::lock_guard<std::mutex> lock(font.mutex);
    bool ok = false;
    if (const auto* cached = FindBitmap(font, dsc->gid.index)) {
        ok = CopyBitmap(font, dsc->gid.index, font.pixels + cached->position % font.bitmap_budget, cached->width,
                        cached->height, *output);
    } else {
        TtfRuntimeRequest request{TtfRuntimeOperation::kBitmap};
        request.glyph = dsc->gid.index;
        request.bitmap = output;
        ok = Send(font, request);
    }
    if (!ok) {
        return nullptr;
    }
    lv_draw_buf_flush_cache(output, nullptr);
    return output;
}

TtfRuntime* TtfRuntimeOpen(const char* path, int size_px, TtfRuntimeUse use, int* error) {
    if (error) {
        *error = FT_Err_Out_Of_Memory;
    }
    if (!path || size_px < 20 || size_px > 80) {
        if (error) {
            *error = FT_Err_Invalid_Argument;
        }
        return nullptr;
    }
    const bool system_ui = use == TtfRuntimeUse::SystemUi;
    const size_t working_bytes = sizeof(TtfRuntime) + kMetricCount * sizeof(TtfRuntimeMetric) +
                                 kBitmapCount * sizeof(TtfRuntimeBitmap) + kWorkerStack;
    FirmwareMemoryDemand demand(working_bytes + 512 * 1024);
    if (!FirmwarePsramCanAllocate(working_bytes)) {
        ESP_LOGW(TAG, "operation=open result=memory_reserve");
        return nullptr;
    }
    void* memory = FirmwareAllocatePsram(sizeof(TtfRuntime));
    auto* font = memory ? new (memory) TtfRuntime : nullptr;
    if (!font) {
        ESP_LOGE(TAG, "font context allocation failed size=%d", size_px);
        return nullptr;
    }
    font->system_ui = system_ui;
    font->metrics = static_cast<TtfRuntimeMetric*>(
        FirmwareAllocatePsram(kMetricCount * sizeof(TtfRuntimeMetric)));
    font->bitmaps = static_cast<TtfRuntimeBitmap*>(
        FirmwareAllocatePsram(kBitmapCount * sizeof(TtfRuntimeBitmap)));
    font->queue = xQueueCreate(1, sizeof(TtfRuntimeRequest*));
    font->done = xSemaphoreCreateBinary();
    if (!font->metrics || !font->bitmaps || !font->queue || !font->done) {
        ESP_LOGE(TAG, "font metrics or synchronization allocation failed size=%d", size_px);
        TtfRuntimeClose(font);
        return nullptr;
    }
    std::fill_n(font->metrics, kMetricCount, TtfRuntimeMetric{});
    std::fill_n(font->bitmaps, kBitmapCount, TtfRuntimeBitmap{});
    // FreeType 栅格化统一放在独立 PSRAM 栈，避免增加 UI 和所有排版任务的栈。
    if (FirmwareCreateTask(Worker, system_ui ? "ui_ttf" : "book_ttf", kWorkerStack, font, tskIDLE_PRIORITY + 2, &font->task, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "font worker creation failed stack=%lu", static_cast<unsigned long>(kWorkerStack));
        TtfRuntimeClose(font);
        return nullptr;
    }
    TtfRuntimeRequest request{TtfRuntimeOperation::kOpen};
    request.path = path;
    request.size_px = size_px;
    if (!Send(*font, request)) {
        if (error) {
            *error = request.error ? request.error : -1;
        }
        if (!SdAccessIsQuiescing()) {
            ESP_LOGW(TAG, "font load failed size=%d", size_px);
        }
        TtfRuntimeClose(font);
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> budget_lock(firmware_psram_budget_mutex);
        font->bitmap_budget = system_ui ? kUiBitmapBudget : kBitmapMinimum;
        if (!system_ui && FirmwarePsramCanAllocate(kBitmapBudget)) {
            font->bitmap_budget = kBitmapBudget;
        }
        if (FirmwarePsramCanAllocate(font->bitmap_budget)) {
            font->pixels = static_cast<uint8_t*>(
                heap_caps_malloc(font->bitmap_budget, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
        if (!font->pixels) {
            font->bitmap_budget = 0;
        }
        if (!system_ui && FirmwarePsramCanAllocate(kAdvanceCount * sizeof(uint16_t))) {
            font->advances = static_cast<uint16_t*>(
                heap_caps_malloc(kAdvanceCount * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
    }
    if (font->advances) {
        std::memset(font->advances, 0xFF, kAdvanceCount * sizeof(uint16_t));
    }
    if (error) {
        *error = 0;
    }
    font->font.dsc = font;
    font->font.get_glyph_dsc = GetMetrics;
    font->font.get_glyph_bitmap = GetBitmap;
    font->layout_font = font->font;
    font->layout_font.get_glyph_dsc = GetLayoutMetrics;
    font->layout_font.get_glyph_bitmap = nullptr;
    font->reclaimer.reset(new (std::nothrow) FirmwareCacheReclaimer(ReclaimRuntimeFont, font));
    if (!font->reclaimer) {
        ReleaseRuntimeBitmaps(*font);
        ESP_LOGD(TAG, "operation=open stage=register_cache result=no_memory");
    }
    return font;
}

void TtfRuntimeClose(TtfRuntime* font) {
    if (!font) {
        return;
    }
    font->reclaimer.reset();
    if (font->task) {
        TtfRuntimeRequest request{TtfRuntimeOperation::kClose};
        Send(*font, request);
        vTaskDeleteWithCaps(font->task);
    }
    if (font->queue) {
        vQueueDelete(font->queue);
    }
    if (font->done) {
        vSemaphoreDelete(font->done);
    }
    heap_caps_free(font->advances);
    heap_caps_free(font->metrics);
    heap_caps_free(font->bitmaps);
    heap_caps_free(font->pixels);
    font->~TtfRuntime();
    heap_caps_free(font);
}

const lv_font_t* TtfRuntimeFont(const TtfRuntime* font) {
    return font ? &font->font : nullptr;
}

const lv_font_t* TtfRuntimeLayoutFont(const TtfRuntime* font) {
    return font ? (font->advances ? &font->layout_font : &font->font) : nullptr;
}

bool TtfRuntimePrewarm(TtfRuntime* font, const uint32_t* codepoints, size_t count, const std::atomic<bool>* cancelled) {
    if (!font || (!codepoints && count != 0)) {
        return false;
    }
    for (size_t begin = 0; begin < count; begin += kPrewarmBatch) {
        std::lock_guard<std::mutex> lock(font->mutex);
        if ((SdAccessIsQuiescing()) || (cancelled && cancelled->load())) {
            return false;
        }
        const size_t batch = std::min(kPrewarmBatch, count - begin);
        bool ready = true;
        for (size_t i = 0; i < batch; ++i) {
            const auto* metric = FindMetric(*font, codepoints[begin + i]);
            if (!metric || (metric->glyph != 0 && metric->width != 0 && metric->height != 0 &&
                            !FindBitmap(*font, metric->glyph))) {
                ready = false;
                break;
            }
        }
        if (ready) {
            continue;
        }
        TtfRuntimeRequest request{TtfRuntimeOperation::kPrewarm};
        request.codepoints = codepoints + begin;
        request.count = batch;
        request.cancelled = cancelled;
        if (!Send(*font, request)) {
            return false;
        }
    }
    return true;
}
