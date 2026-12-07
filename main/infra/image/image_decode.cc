#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include "jpeg/progressive_jpeg.h"
#include "image_decode.h"
#include "infra/diagnostics/firmware_memory.h"
#include "infra/image/image_geometry.h"
#include "image_stream.h"

#ifndef CONFIG_IDF_TARGET_ESP32
#include "infra/image/jpeg/jpeg_to_image.h"

#endif

static constexpr const char* TAG = "ImageDecode";

static bool LooksLikeJpeg(const uint8_t* data, size_t len) {
    return len >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF;
}

static bool LooksLikePng(const uint8_t* data, size_t len) {
    static const uint8_t kSig[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    return len >= 8 && std::memcmp(data, kSig, 8) == 0;
}

static bool LooksLikeA2i1(const uint8_t* data, size_t len) {
    return len >= 20 && data[0] == 'A' && data[1] == '2' && data[2] == 'I' && data[3] == '1';
}

static bool LooksLikeEbgr(const uint8_t* data, size_t len) {
    return len >= 8 && data[0] == 'E' && data[1] == 'B' && data[2] == 'G' && data[3] == 'R';
}

static bool DecodeA2i1ToL8(const uint8_t* data, size_t len, int max_w, int max_h, RasterImage& out) {
    // A2I1: magic + w/h/stride/res(2) + 8B palette + bitmap (1=白 0=黑, MSB left)
    if (!ValidateA2i1Bytes(data, len)) {
        return false;
    }
    const uint16_t src_w = static_cast<uint16_t>(data[4] | (data[5] << 8));
    const uint16_t src_h = static_cast<uint16_t>(data[6] | (data[7] << 8));
    const uint16_t stride = static_cast<uint16_t>(data[8] | (data[9] << 8));
    const uint8_t* bits = data + 20;

    int dst_w = src_w;
    int dst_h = src_h;
    if (dst_w > max_w || dst_h > max_h) {
        const float sx = static_cast<float>(max_w) / static_cast<float>(dst_w);
        const float sy = static_cast<float>(max_h) / static_cast<float>(dst_h);
        const float s = sx < sy ? sx : sy;
        dst_w = std::max(1, static_cast<int>(dst_w * s));
        dst_h = std::max(1, static_cast<int>(dst_h * s));
    }
    out.pixels.assign(static_cast<size_t>(dst_w) * dst_h, 0xFF);
    out.width = static_cast<uint16_t>(dst_w);
    out.height = static_cast<uint16_t>(dst_h);
    for (int y = 0; y < dst_h; ++y) {
        const int sy = int64_t(y) * src_h / dst_h;
        const uint8_t* row = bits + static_cast<size_t>(sy) * stride;
        for (int x = 0; x < dst_w; ++x) {
            const int sx = int64_t(x) * src_w / dst_w;
            const uint8_t byte = row[sx >> 3];
            const bool white = (byte & (0x80 >> (sx & 7))) != 0;
            const uint8_t* palette = data + 12 + (white ? 4 : 0);
            const unsigned gray = (palette[1] * 30 + palette[2] * 59 + palette[3] * 11) / 100;
            out.pixels[static_cast<size_t>(y) * dst_w + x] =
                (gray * palette[0] + 255 * (255 - palette[0]) + 127) / 255;
        }
    }
    out.BindDsc();
    return true;
}

static bool DecodeEbgrToL8(const uint8_t* data, size_t len, int max_w, int max_h, RasterImage& out) {
    if (!LooksLikeEbgr(data, len)) {
        return false;
    }
    const int src_w = data[4] | (data[5] << 8);
    const int src_h = data[6] | (data[7] << 8);
    if (src_w <= 0 || src_h <= 0) {
        return false;
    }
    const size_t need = 8u + static_cast<size_t>(src_w) * src_h;
    if (len < need) {
        return false;
    }
    int dst_w = src_w;
    int dst_h = src_h;
    if (dst_w > max_w || dst_h > max_h) {
        const float sx = static_cast<float>(max_w) / static_cast<float>(dst_w);
        const float sy = static_cast<float>(max_h) / static_cast<float>(dst_h);
        const float s = sx < sy ? sx : sy;
        dst_w = std::max(1, static_cast<int>(dst_w * s));
        dst_h = std::max(1, static_cast<int>(dst_h * s));
    }
    out.pixels.assign(static_cast<size_t>(dst_w) * dst_h, 0xFF);
    out.width = static_cast<uint16_t>(dst_w);
    out.height = static_cast<uint16_t>(dst_h);
    const uint8_t* gray = data + 8;
    for (int y = 0; y < dst_h; ++y) {
        const int sy = int64_t(y) * src_h / dst_h;
        for (int x = 0; x < dst_w; ++x) {
            const int sx = int64_t(x) * src_w / dst_w;
            const uint8_t g = gray[static_cast<size_t>(sy) * src_w + sx];
            out.pixels[static_cast<size_t>(y) * dst_w + x] = g;
        }
    }
    out.BindDsc();
    return true;
}

static void Rgb565ToL8Scaled(const uint8_t* rgb565, int src_w, int src_h, size_t stride, int max_w, int max_h,
                             RasterImage& out) {
    if (src_w <= 0 || src_h <= 0) {
        out.Reset();
        return;
    }
    int dst_w = src_w;
    int dst_h = src_h;
    if (dst_w > max_w || dst_h > max_h) {
        const float sx = static_cast<float>(max_w) / static_cast<float>(dst_w);
        const float sy = static_cast<float>(max_h) / static_cast<float>(dst_h);
        const float s = sx < sy ? sx : sy;
        dst_w = std::max(1, static_cast<int>(dst_w * s));
        dst_h = std::max(1, static_cast<int>(dst_h * s));
    }

    out.pixels.assign(static_cast<size_t>(dst_w) * dst_h, 0xFF);
    out.width = static_cast<uint16_t>(dst_w);
    out.height = static_cast<uint16_t>(dst_h);

    for (int y = 0; y < dst_h; ++y) {
        const int sy = int64_t(y) * src_h / dst_h;
        const uint8_t* row = rgb565 + static_cast<size_t>(sy) * stride;
        for (int x = 0; x < dst_w; ++x) {
            const int sx = int64_t(x) * src_w / dst_w;
            const uint16_t pix = static_cast<uint16_t>(row[sx * 2] | (row[sx * 2 + 1] << 8));
            const uint8_t r = static_cast<uint8_t>(((pix >> 11) & 0x1F) * 255 / 31);
            const uint8_t g = static_cast<uint8_t>(((pix >> 5) & 0x3F) * 255 / 63);
            const uint8_t b = static_cast<uint8_t>((pix & 0x1F) * 255 / 31);
            const uint8_t gray = static_cast<uint8_t>((r * 30 + g * 59 + b * 11) / 100);
            out.pixels[static_cast<size_t>(y) * dst_w + x] = gray;
        }
    }
    out.BindDsc();
}

bool DecodeImageToL8(const uint8_t* data, size_t len, int max_w, int max_h, RasterImage& out,
                     ImageDecodeCancelled cancelled, void* context, ImageDecodeError* error) try {
    out.Reset();
    if (error) {
        *error = ImageDecodeError::kInvalidData;
    }
    auto finish = [error](bool ok) {
        if (ok && error) {
            *error = ImageDecodeError::kNone;
        }
        return ok;
    };
    if (cancelled != nullptr && cancelled(context)) {
        if (error) {
            *error = ImageDecodeError::kCancelled;
        }
        return false;
    }
    const bool original_size = max_w == 0 && max_h == 0;
    if (data == nullptr || len == 0 || (!original_size && (max_w <= 0 || max_h <= 0))) {
        if (error) {
            *error = ImageDecodeError::kInvalidArgument;
        }
        return false;
    }
    FirmwareMemoryDemand demand(size_t(std::max(0, max_w)) * std::max(0, max_h) * 2 + 256 * 1024);
    if (LooksLikePng(data, len)) {
        return DecodePngMemoryToL8(data, len, max_w, max_h, out, cancelled, context, error);
    }
    const bool a2l8 = len >= 4 && std::memcmp(data, "A2L8", 4) == 0;
    const bool known = a2l8 || LooksLikeJpeg(data, len) ||
                       (len >= 4 && (!std::memcmp(data, "A2I1", 4) || !std::memcmp(data, "EBGR", 4)));
    if (!known) {
        if (error) {
            *error = ImageDecodeError::kUnsupported;
        }
        ESP_LOGW(TAG, "unknown image format (%u bytes)", static_cast<unsigned>(len));
        return false;
    }
    if (original_size && !PeekRasterSize(data, len, &max_w, &max_h)) {
        return false;
    }

    if (a2l8) {
        if (!ValidateA2l8Bytes(data, len)) {
            return false;
        }
        const int width = data[4] | (data[5] << 8), height = data[6] | (data[7] << 8);
        const double scale = std::min({1.0, double(max_w) / width, double(max_h) / height});
        out.width = std::max(1, int(width * scale));
        out.height = std::max(1, int(height * scale));
        out.pixels.resize(size_t(out.width) * out.height);
        for (int y = 0; y < out.height; ++y) {
            for (int x = 0; x < out.width; ++x) {
                out.pixels[size_t(y) * out.width + x] =
                    data[8 + size_t(int64_t(y) * height / out.height) * width + int64_t(x) * width / out.width];
            }
        }
        out.BindDsc();
        return finish(true);
    }
    if (LooksLikeA2i1(data, len)) {
        return finish(DecodeA2i1ToL8(data, len, max_w, max_h, out));
    }
    if (LooksLikeEbgr(data, len)) {
        return finish(DecodeEbgrToL8(data, len, max_w, max_h, out));
    }

    if (LooksLikeJpeg(data, len)) {
        if (IsProgressiveJpeg(data, len)) {
            return DecodeProgressiveJpeg(data, len, max_w, max_h, out, cancelled, context, error);
        }
        #ifndef CONFIG_IDF_TARGET_ESP32
        uint8_t* rgb565 = nullptr;
        size_t out_len = 0, w = 0, h = 0, stride = 0;
        // 解码阶段按 max 缩小（最多约 1/8）+ PSRAM，避免大封面全尺寸 RGB565 OOM
        const esp_err_t status = jpeg_to_image_fit(data, len, max_w, max_h, &rgb565, &out_len, &w, &h, &stride);
        std::unique_ptr<uint8_t, decltype(&heap_caps_free)> decoded(rgb565, heap_caps_free);
        if (status != ESP_OK || !decoded) {
            if (error) {
                switch (status) {
                    case ESP_ERR_NO_MEM:
                        *error = ImageDecodeError::kNoMemory;
                        break;
                    case ESP_ERR_NOT_SUPPORTED:
                        *error = ImageDecodeError::kUnsupported;
                        break;
                    case ESP_ERR_INVALID_ARG:
                        *error = ImageDecodeError::kInvalidArgument;
                        break;
                    case ESP_ERR_INVALID_RESPONSE:
                        *error = ImageDecodeError::kInvalidData;
                        break;
                    default:
                        *error = ImageDecodeError::kFailed;
                        break;
                }
            }
            return false;
        }
        Rgb565ToL8Scaled(decoded.get(), static_cast<int>(w), static_cast<int>(h), stride, max_w, max_h, out);
        return finish(!out.empty());
        #else
        if (error) {
            *error = ImageDecodeError::kUnsupported;
        }
        ESP_LOGW(TAG, "jpeg not supported on esp32");
        return false;
        #endif
    }

    return false;
} catch (const std::bad_alloc&) {
    if (error) {
        *error = ImageDecodeError::kNoMemory;
    }
    out.Reset();
    ESP_LOGW(TAG, "image decode allocation failed");
    return false;
}

bool DecodeImageFileToL8(const char* path, int max_w, int max_h, RasterImage& out, ImageDecodeCancelled cancelled,
                         void* context, ImageDecodeError* error, StorageError* storage_error) {
    StorageError local_error;
    const bool report_error = storage_error == nullptr;
    if (!storage_error) {
        storage_error = &local_error;
    }
    *storage_error = {};
    struct StorageReporter {
        StorageError* error;
        bool enabled;
        ImageDecodeCancelled cancelled;
        void* context;
        ~StorageReporter() {
            if (enabled && error->code != StorageErrorCode::NotFound && !(cancelled && cancelled(context))) {
                LogStorageError("ImageFile", *error);
            }
        }
    } reporter{storage_error, report_error, cancelled, context};
    out.Reset();
    if (error) {
        *error = ImageDecodeError::kInvalidData;
    }
    if (cancelled != nullptr && cancelled(context)) {
        if (error) {
            *error = ImageDecodeError::kCancelled;
        }
        return false;
    }
    const bool original_size = max_w == 0 && max_h == 0;
    if (!path || !path[0] || (!original_size && (max_w <= 0 || max_h <= 0))) {
        if (error) {
            *error = ImageDecodeError::kInvalidArgument;
        }
        return false;
    }
    const size_t working_bytes = size_t(std::max(0, max_w)) * std::max(0, max_h) * 2 + 256 * 1024;
    FirmwareMemoryDemand demand(working_bytes);
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path, "rb"), std::fclose);
    if (!file) {
        CaptureStorageError(storage_error, StorageStage::Open, errno);
        if (error) {
            *error = ImageDecodeError::kFileIo;
        }
        return false;
    }
    FILE* fp = file.get();
    uint8_t signature[8];
    const size_t signature_size = std::fread(signature, 1, sizeof(signature), fp);
    if (std::ferror(fp)) {
        CaptureStorageError(storage_error, StorageStage::Read, errno);
        if (error) {
            *error = ImageDecodeError::kFileIo;
        }
        return false;
    }
    if (LooksLikePng(signature, signature_size)) {
        file.reset();
        return DecodePngFileToL8(path, max_w, max_h, out, cancelled, context, nullptr, error, storage_error);
    }
    if (signature_size >= 8 && (!std::memcmp(signature, "A2L8", 4) || !std::memcmp(signature, "A2I1", 4) ||
                                !std::memcmp(signature, "EBGR", 4))) {
        file.reset();
        if (original_size) {
            max_w = signature[4] | unsigned(signature[5]) << 8;
            max_h = signature[6] | unsigned(signature[7]) << 8;
        }
        std::vector<uint8_t> alpha;
        if (!DecodeImageFileOverlay(path, max_w, max_h, out, alpha, cancelled, context, error, storage_error)) {
            return false;
        }
        if (!alpha.empty()) {
            for (size_t i = 0; i < out.pixels.size(); ++i) {
                out.pixels[i] = (out.pixels[i] * alpha[i] + 255 * (255 - alpha[i]) + 127) / 255;
            }
        }
        return true;
    }
    if (!LooksLikeJpeg(signature, signature_size)) {
        if (error) {
            *error = ImageDecodeError::kUnsupported;
        }
        return false;
    }
    if (std::ferror(fp) || std::fseek(fp, 0, SEEK_END) != 0) {
        CaptureStorageError(storage_error, StorageStage::Seek, errno);
        if (error) {
            *error = ImageDecodeError::kFileIo;
        }
        return false;
    }
    const long sz = std::ftell(fp);
    if (sz < 0) {
        CaptureStorageError(storage_error, StorageStage::Seek, errno);
    }
    if (sz <= 0 || sz > INT_MAX) {
        if (error && sz != 0) {
            *error = sz < 0 ? ImageDecodeError::kFileIo : ImageDecodeError::kUnsupported;
        }
        return false;
    }
    const bool progressive = IsProgressiveJpegFile(fp, static_cast<size_t>(sz), cancelled, context, storage_error);
    if (*storage_error) {
        if (error) {
            *error = ImageDecodeError::kFileIo;
        }
        return false;
    }
    if (progressive) {
        return DecodeProgressiveJpegFile(fp, static_cast<size_t>(sz), max_w, max_h, out, cancelled, context, error, storage_error);
    }
    if (cancelled && cancelled(context)) {
        if (error) {
            *error = ImageDecodeError::kCancelled;
        }
        return false;
    }
    const auto rewind_file = [&] {
        if (std::fseek(fp, 0, SEEK_SET) == 0) {
            return true;
        }
        CaptureStorageError(storage_error, StorageStage::Seek, errno);
        if (error) {
            *error = ImageDecodeError::kFileIo;
        }
        return false;
    };
    // 压缩输入与解码工作区同时驻留；预算不足时直接复用文件流解码。
    if (sz > 4 * 1024 * 1024 || !FirmwarePsramCanAllocate(static_cast<size_t>(sz), working_bytes)) {
        if (!rewind_file()) {
            return false;
        }
        return DecodeJpegFileToL8(fp, max_w, max_h, out, cancelled, context, error, storage_error);
    }
    if (!rewind_file()) {
        return false;
    }
    std::unique_ptr<uint8_t, decltype(&heap_caps_free)> buf(
        static_cast<uint8_t*>(heap_caps_malloc(static_cast<size_t>(sz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
        heap_caps_free);
    if (!buf || (cancelled != nullptr && cancelled(context))) {
        if (!buf && !(cancelled && cancelled(context))) {
            if (!rewind_file()) {
                return false;
            }
            return DecodeJpegFileToL8(fp, max_w, max_h, out, cancelled, context, error, storage_error);
        }
        if (error) {
            *error = cancelled && cancelled(context) ? ImageDecodeError::kCancelled : ImageDecodeError::kNoMemory;
        }
        return false;
    }
    size_t read = 0;
    while (read < static_cast<size_t>(sz)) {
        if (cancelled != nullptr && cancelled(context)) {
            break;
        }
        const size_t count = std::min<size_t>(16 * 1024, static_cast<size_t>(sz) - read);
        const size_t n = std::fread(buf.get() + read, 1, count, fp);
        read += n;
        if (n != count) {
            break;
        }
    }
    if (read != static_cast<size_t>(sz)) {
        const bool io_failed = std::ferror(fp) != 0;
        if (io_failed && !(cancelled && cancelled(context))) {
            CaptureStorageError(storage_error, StorageStage::Read, errno);
        }
        if (error) {
            *error = cancelled && cancelled(context) ? ImageDecodeError::kCancelled :
                     io_failed ? ImageDecodeError::kFileIo : ImageDecodeError::kInvalidData;
        }
        return false;
    }
    file.reset();
    ImageDecodeError result = ImageDecodeError::kNone;
    const bool ok = DecodeImageToL8(buf.get(), static_cast<size_t>(sz), max_w, max_h, out, cancelled, context, &result);
    buf.reset();
    if (!ok && result == ImageDecodeError::kNoMemory && !(cancelled && cancelled(context))) {
        out.Reset();
        std::vector<uint8_t>().swap(out.pixels);
        file.reset(std::fopen(path, "rb"));
        if (!file) {
            CaptureStorageError(storage_error, StorageStage::Open, errno);
            if (error) {
                *error = ImageDecodeError::kFileIo;
            }
            return false;
        }
        return DecodeJpegFileToL8(file.get(), max_w, max_h, out, cancelled, context, error, storage_error);
    }
    if (error) {
        *error = result;
    }
    if (!ok && (cancelled == nullptr || !cancelled(context))) {
        ESP_LOGW(TAG, "operation=decode_file result=failed bytes=%ld", sz);
    }
    return ok;
}

bool PeekA2i1Size(const uint8_t* data, size_t len, int* w, int* h) {
    if (w == nullptr || h == nullptr || !LooksLikeA2i1(data, len) || len < 10) {
        return false;
    }
    const int sw = data[4] | (data[5] << 8);
    const int sh = data[6] | (data[7] << 8);
    if (sw <= 0 || sh <= 0) {
        return false;
    }
    *w = sw;
    *h = sh;
    return true;
}

// 若对边都有明显白边（旧版 90° 烤进去的留白），裁到墨迹包围盒，便于再次旋转铺满
void TrimRasterLetterbox(RasterImage& img) {
    if (img.empty()) {
        return;
    }
    const int w = img.width;
    const int h = img.height;
    int min_x = w;
    int min_y = h;
    int max_x = -1;
    int max_y = -1;
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = img.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int x = 0; x < w; ++x) {
            if (row[x] >= 0xF0) {
                continue;
            }
            if (x < min_x) {
                min_x = x;
            }
            if (y < min_y) {
                min_y = y;
            }
            if (x > max_x) {
                max_x = x;
            }
            if (y > max_y) {
                max_y = y;
            }
        }
    }
    if (max_x < 0) {
        return;
    }
    const int top = min_y;
    const int bot = h - 1 - max_y;
    const int left = min_x;
    const int right = w - 1 - max_x;
    const bool vert_box = top > h / 20 && bot > h / 20;
    const bool horz_box = left > w / 20 && right > w / 20;
    if (!vert_box && !horz_box) {
        return;
    }
    const int nw = max_x - min_x + 1;
    const int nh = max_y - min_y + 1;
    if (nw >= w && nh >= h) {
        return;
    }
    RasterImage cropped;
    cropped.pixels.resize(static_cast<size_t>(nw) * static_cast<size_t>(nh));
    cropped.width = static_cast<uint16_t>(nw);
    cropped.height = static_cast<uint16_t>(nh);
    for (int y = 0; y < nh; ++y) {
        std::memcpy(
            cropped.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(nw),
            img.pixels.data() + static_cast<size_t>(min_y + y) * static_cast<size_t>(w) + static_cast<size_t>(min_x),
            static_cast<size_t>(nw));
    }
    img = std::move(cropped);
    img.BindDsc();
}

void OrientRasterImage(const RasterImage& src, uint8_t rotation, bool mirror, RasterImage& out) {
    if (src.empty()) {
        out.Reset();
        return;
    }
    rotation &= 3u;
    if (&src == &out && rotation == 0 && !mirror) {
        return;
    }
    const int width = src.width, height = src.height;
    RasterImage transformed;
    transformed.width = rotation & 1u ? height : width;
    transformed.height = rotation & 1u ? width : height;
    transformed.pixels.resize(src.pixels.size());
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int mx = mirror ? width - 1 - x : x;
            int dx = mx, dy = y;
            if (rotation == 1) {
                dx = height - 1 - y;
                dy = mx;
            } else if (rotation == 2) {
                dx = width - 1 - mx;
                dy = height - 1 - y;
            } else if (rotation == 3) {
                dx = y;
                dy = width - 1 - mx;
            }
            transformed.pixels[static_cast<size_t>(dy) * transformed.width + dx] =
                src.pixels[static_cast<size_t>(y) * width + x];
        }
    }
    out = std::move(transformed);
    out.BindDsc();
}

bool ScaleRasterToFit(const RasterImage& src, int max_w, int max_h, RasterImage& out) try {
    int dst_w = 0, dst_h = 0;
    if (src.empty() || !FitImageSize(src.width, src.height, max_w, max_h, &dst_w, &dst_h)) {
        out.Reset();
        return false;
    }
    if (dst_w == src.width && dst_h == src.height) {
        if (&out != &src) {
            out = src;
        }
        out.BindDsc();
        return true;
    }

    RasterImage tmp;
    tmp.pixels.assign(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h), 0xFF);
    tmp.width = static_cast<uint16_t>(dst_w);
    tmp.height = static_cast<uint16_t>(dst_h);
    for (int y = 0; y < dst_h; ++y) {
        const int sy = int64_t(y) * src.height / dst_h;
        for (int x = 0; x < dst_w; ++x) {
            const int sx = int64_t(x) * src.width / dst_w;
            tmp.pixels[static_cast<size_t>(y) * dst_w + x] = src.pixels[static_cast<size_t>(sy) * src.width + sx];
        }
    }
    out = std::move(tmp);
    out.BindDsc();
    return !out.empty();
} catch (const std::bad_alloc&) {
    out.Reset();
    ESP_LOGW(TAG, "image scaling allocation failed");
    return false;
}

bool ValidateA2i1Bytes(const uint8_t* data, size_t len) {
    if (!LooksLikeA2i1(data, len)) {
        return false;
    }
    const uint16_t src_w = static_cast<uint16_t>(data[4] | (data[5] << 8));
    const uint16_t src_h = static_cast<uint16_t>(data[6] | (data[7] << 8));
    const uint16_t stride = static_cast<uint16_t>(data[8] | (data[9] << 8));
    if (src_w == 0 || src_h == 0 || stride == 0) {
        return false;
    }
    const size_t min_stride = (static_cast<size_t>(src_w) + 7u) / 8u;
    if (stride < min_stride) {
        return false;
    }
    const size_t need = 20u + static_cast<size_t>(stride) * static_cast<size_t>(src_h);
    return len >= need;
}

bool ValidateA2l8Bytes(const uint8_t* data, size_t len) {
    if (!data || len < 8 || std::memcmp(data, "A2L8", 4)) {
        return false;
    }
    const unsigned width = data[4] | (unsigned(data[5]) << 8), height = data[6] | (unsigned(data[7]) << 8);
    return width && height && size_t(width) * height <= len - 8;
}

bool EncodeL8ToA2l8(const RasterImage& image, std::vector<uint8_t>& out) {
    out.clear();
    const size_t pixels = size_t(image.width) * image.height;
    if (!pixels || image.pixels.size() < pixels) {
        return false;
    }
    out.resize(8 + pixels);
    std::memcpy(out.data(), "A2L8", 4);
    out[4] = image.width & 255;
    out[5] = image.width >> 8;
    out[6] = image.height & 255;
    out[7] = image.height >> 8;
    std::memcpy(out.data() + 8, image.pixels.data(), pixels);
    return true;
}

bool PeekRasterSize(const uint8_t* data, size_t len, int* width, int* height) {
    if (!data || !width || !height) {
        return false;
    }
    if (len >= 8 && (!std::memcmp(data, "A2L8", 4) || !std::memcmp(data, "EBGR", 4))) {
        *width = data[4] | (data[5] << 8);
        *height = data[6] | (data[7] << 8);
        return *width > 0 && *height > 0;
    }
    if (PeekA2i1Size(data, len, width, height)) {
        return true;
    }
    if (len >= 24 && LooksLikePng(data, len)) {
        const auto be32 = [](const uint8_t* p) {
            return unsigned(p[0]) << 24 | unsigned(p[1]) << 16 | unsigned(p[2]) << 8 | p[3];
        };
        const unsigned w = be32(data + 16), h = be32(data + 20);
        if (!w || !h || w > 65535 || h > 65535) {
            return false;
        }
        *width = w;
        *height = h;
        return true;
    }
    if (LooksLikeJpeg(data, len)) {
        size_t pos = 2;
        while (pos + 3 < len) {
            if (data[pos++] != 255) {
                return false;
            }
            while (pos < len && data[pos] == 255) {
                ++pos;
            }
            if (pos >= len) {
                return false;
            }
            const unsigned marker = data[pos++];
            if (marker == 0xd9 || marker == 0xda) {
                return false;
            }
            if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) {
                continue;
            }
            if (pos + 2 > len) {
                return false;
            }
            const unsigned size = (unsigned(data[pos]) << 8) | data[pos + 1];
            if (size < 2 || size > len - pos) {
                return false;
            }
            if ((marker >= 0xc0 && marker <= 0xc3) || (marker >= 0xc5 && marker <= 0xc7) ||
                (marker >= 0xc9 && marker <= 0xcb) || (marker >= 0xcd && marker <= 0xcf)) {
                if (size < 8) {
                    return false;
                }
                *height = (data[pos + 3] << 8) | data[pos + 4];
                *width = (data[pos + 5] << 8) | data[pos + 6];
                return *width > 0 && *height > 0;
            }
            pos += size;
        }
    }
    return false;
}

bool PeekRasterFileSize(const char* path, int* width, int* height) {
    if (!path) {
        return false;
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path, "rb"), std::fclose);
    if (!file) {
        return false;
    }
    return ReadImageDimensions([](void* context, uint8_t* bytes,
                                  size_t count) { return std::fread(bytes, 1, count, static_cast<FILE*>(context)); },
                               file.get(), width, height);
}
