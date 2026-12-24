#include <cstring>
#include <memory>
#include <new>
#include <string>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <lvgl.h>
#include "src/draw/lv_image_decoder_private.h"
#include <zlib.h>
#include "home_icon_source.h"

static const char* TAG = "FixedIcon";
static constexpr uint16_t kPackedA1 = LV_IMAGE_FLAGS_USER8 | LV_IMAGE_FLAGS_USER7;
static constexpr uint16_t kPackedA8 = kPackedA1 | LV_IMAGE_FLAGS_USER6;

struct HomeIconDecoderSession {
    uint8_t* pixels; // 临时 A8 绘制缓冲，A1 数据在其中原地展开
    lv_draw_buf_t image; // 解码后的整图视图，关闭会话时释放
};

static lv_result_t Info(lv_image_decoder_t*, lv_image_decoder_dsc_t* dsc, lv_image_header_t* header) {
    if (dsc->src_type != LV_IMAGE_SRC_VARIABLE) {
        return LV_RESULT_INVALID;
    }
    const auto* source = static_cast<const lv_image_dsc_t*>(dsc->src);
    const auto& h = source->header;
    if (h.cf != LV_COLOR_FORMAT_RAW || (h.flags != kPackedA1 && h.flags != kPackedA8) ||
        !h.w || !h.h || !source->data || !source->data_size ||
        h.stride != (h.flags == kPackedA8 ? h.w : (h.w + 7) / 8)) {
        return LV_RESULT_INVALID;
    }
    *header = source->header;
    // 两种压缩蒙版均直接解码到同一块临时绘制缓冲。
    header->cf = LV_COLOR_FORMAT_A8;
    header->stride = source->header.w;
    header->flags = 0;
    return LV_RESULT_OK;
}

static lv_result_t Open(lv_image_decoder_t*, lv_image_decoder_dsc_t* dsc) {
    auto* session = static_cast<HomeIconDecoderSession*>(
        heap_caps_calloc(1, sizeof(HomeIconDecoderSession), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!session) {
        ESP_LOGE(TAG, "operation=decode stage=session result=no_memory");
        return LV_RESULT_INVALID;
    }
    const auto* source = static_cast<const lv_image_dsc_t*>(dsc->src);
    const size_t size = size_t(dsc->header.stride) * source->header.h;
    session->pixels = static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!session->pixels) {
        ESP_LOGE(TAG, "operation=decode stage=pixels result=no_memory bytes=%u", unsigned(size));
        heap_caps_free(session);
        return LV_RESULT_INVALID;
    }
    const uLongf expected = size_t(source->header.stride) * source->header.h;
    uLongf decoded_size = expected;
    const int result = uncompress(session->pixels, &decoded_size, source->data, source->data_size);
    if (result != Z_OK || decoded_size != expected) {
        ESP_LOGE(TAG, "operation=decode stage=inflate result=%d bytes=%lu expected=%lu", result,
                 static_cast<unsigned long>(decoded_size), static_cast<unsigned long>(expected));
        heap_caps_free(session->pixels);
        heap_caps_free(session);
        return LV_RESULT_INVALID;
    }
    // 倒序展开，避免覆盖尚未读取的位；每行末尾的填充位不参与绘制。
    if (source->header.flags == kPackedA1) {
        for (int y = source->header.h - 1; y >= 0; --y) {
            for (int x = source->header.w - 1; x >= 0; --x) {
                const uint8_t bit = (session->pixels[size_t(y) * source->header.stride + x / 8] >> (7 - x % 8)) & 1;
                session->pixels[size_t(y) * dsc->header.stride + x] = bit ? 255 : 0;
            }
        }
    }
    session->image.header = dsc->header;
    session->image.data = session->pixels;
    session->image.data_size = size;
    session->image.unaligned_data = session->pixels;
    session->image.handlers = lv_draw_buf_get_image_handlers();
    dsc->user_data = session;
    dsc->args.no_cache = true;
    dsc->decoded = &session->image;
    return LV_RESULT_OK;
}

static void Close(lv_image_decoder_t*, lv_image_decoder_dsc_t* dsc) {
    auto* session = static_cast<HomeIconDecoderSession*>(dsc->user_data);
    if (session) {
        heap_caps_free(session->pixels);
    }
    heap_caps_free(session);
    dsc->user_data = nullptr;
    dsc->decoded = nullptr;
}

bool HomeIconDecoderReady() {
    static lv_image_decoder_t* decoder = nullptr;
    if (decoder) {
        return true;
    }
    decoder = lv_image_decoder_create();
    if (!decoder) {
        ESP_LOGE(TAG, "operation=register result=no_memory");
        return false;
    }
    lv_image_decoder_set_info_cb(decoder, Info);
    lv_image_decoder_set_open_cb(decoder, Open);
    lv_image_decoder_set_close_cb(decoder, Close);
    return true;
}

struct HomeIconDecoderFullIcon {
    std::string path;           // 当前资源路径，相同天气不重复解码
    lv_image_dsc_t image{};     // 控件借用的完整 A8 图像
    uint8_t* pixels = nullptr;  // 当前控件持有的透明度数据

    ~HomeIconDecoderFullIcon() {
        lv_image_cache_drop(&image);
        heap_caps_free(pixels);
    }
};

static bool DecodeFullIcon(const char* path, HomeIconDecoderFullIcon& icon) {
    lv_image_decoder_dsc_t decoder{};
    lv_image_decoder_args_t args{};
    args.no_cache = true;
    if (lv_image_decoder_open(&decoder, HomeIconSource(path), &args) != LV_RESULT_OK) {
        return false;
    }

    struct CloseDecoder {
        lv_image_decoder_dsc_t* decoder;

        ~CloseDecoder() {
            lv_image_decoder_close(decoder);
        }
    } close{&decoder};

    const int w = decoder.header.w, h = decoder.header.h;
    const bool alpha_only = decoder.header.cf == LV_COLOR_FORMAT_A8;
    const int bytes = alpha_only ? 1 : 4;
    if (w <= 0 || h <= 0 || (!alpha_only && decoder.header.cf != LV_COLOR_FORMAT_ARGB8888)) {
        return false;
    }
    icon.pixels = static_cast<uint8_t*>(heap_caps_malloc(size_t(w) * h, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!icon.pixels) {
        return false;
    }
    const lv_area_t full{0, 0, w - 1, h - 1};
    lv_area_t area{LV_COORD_MIN, LV_COORD_MIN, LV_COORD_MIN, LV_COORD_MIN};
    int next_y = 0;
    const bool complete = decoder.decoded != nullptr;
    while (next_y < h) {
        if (complete) {
            area = full;
        } else if (lv_image_decoder_get_area(&decoder, &full, &area) != LV_RESULT_OK) {
            return false;
        }
        const auto* tile = decoder.decoded;
        if (!tile || !tile->data || tile->header.cf != decoder.header.cf || tile->header.stride < w * bytes ||
            area.x1 != 0 || area.x2 != w - 1 || area.y1 != next_y || area.y2 < area.y1 || area.y2 >= h) {
            return false;
        }
        for (int y = area.y1; y <= area.y2; ++y) {
            const uint8_t* row = tile->data + size_t(y - area.y1) * tile->header.stride;
            if (alpha_only) {
                std::memcpy(icon.pixels + size_t(y) * w, row, w);
                continue;
            }
            for (int x = 0; x < w; ++x) {
                const uint8_t* pixel = row + x * 4;
                if (pixel[3] && (pixel[0] || pixel[1] || pixel[2])) {
                    return false;
                }
                icon.pixels[size_t(y) * w + x] = pixel[3];
            }
        }
        next_y = area.y2 + 1;
    }
    icon.image.header.magic = LV_IMAGE_HEADER_MAGIC;
    icon.image.header.cf = LV_COLOR_FORMAT_A8;
    icon.image.header.w = w;
    icon.image.header.h = h;
    icon.image.header.stride = w;
    icon.image.data = icon.pixels;
    icon.image.data_size = size_t(w) * h;
    icon.path = path;
    return true;
}

bool HomeIconSetFullSource(lv_obj_t* image, const char* path) try {
    auto* previous = static_cast<HomeIconDecoderFullIcon*>(lv_obj_get_user_data(image));
    if (previous && previous->path == path) {
        return true;
    }
    auto next = std::make_unique<HomeIconDecoderFullIcon>();
    if (!DecodeFullIcon(path, *next)) {
        return false;
    }
    lv_image_set_src(image, &next->image);
    if (!previous) {
        lv_obj_add_event_cb(
            image,
            [](lv_event_t* event) {
                auto* object = static_cast<lv_obj_t*>(lv_event_get_target(event));
                delete static_cast<HomeIconDecoderFullIcon*>(lv_obj_get_user_data(object));
            },
            LV_EVENT_DELETE, nullptr);
    }
    lv_obj_set_user_data(image, next.release());
    delete previous;
    return true;
} catch (const std::bad_alloc&) {
    return false;
}
