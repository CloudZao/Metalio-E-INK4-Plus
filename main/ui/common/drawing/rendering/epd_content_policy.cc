#include <algorithm>
#include <vector>
#include "src/draw/lv_draw_private.h"
#include "src/draw/sw/blend/lv_draw_sw_blend_private.h"
#include "src/draw/sw/blend/lv_draw_sw_blend_to_argb8888.h"
#include "src/draw/sw/blend/lv_draw_sw_blend_to_i1.h"
#include "src/draw/sw/blend/lv_draw_sw_blend_to_l8.h"
#include "src/misc/lv_area_private.h"
#include "epd_content_policy.h"
#include "ui/common/drawing/ui_theme.h"

static EpdContentRole ContentRole(lv_obj_t* object);

struct EpdContentPolicyEntry {
    lv_obj_t* object;
    EpdContentRole role;
    bool has_gray;
};

static std::vector<EpdContentPolicyEntry> entries;

// Central policy switches: fast list/reading entry preferences can be added
// here without changing decoding, storage, or any individual image renderer.
static bool GrayRole(EpdContentRole role) {
    switch (role) {
        case EpdContentRole::Monochrome:
        case EpdContentRole::FastMonochrome:
        case EpdContentRole::UiMonochrome:
            return false;
        default:
            return true;
    }
}

static bool ImageHasGray(lv_obj_t* object) {
    if (!lv_obj_check_type(object, &lv_image_class)) {
        return true;
    }
    const void* source = lv_image_get_src(object);
    if (!source || lv_image_src_get_type(source) != LV_IMAGE_SRC_VARIABLE) {
        return true;
    }
    const auto* image = static_cast<const lv_image_dsc_t*>(source);
    if (image->header.cf != LV_COLOR_FORMAT_L8) {
        return true;
    }
    if (!image->data || image->header.stride < image->header.w ||
        image->data_size < size_t(image->header.stride) * image->header.h) {
        return false;
    }
    for (unsigned y = 0; y < image->header.h; ++y) {
        for (unsigned x = 0; x < image->header.w; ++x) {
            const auto pixel = image->data[size_t(y) * image->header.stride + x];
            if (pixel != 0 && pixel != 255) {
                return true;
            }
        }
    }
    return false;
}

static void Deleted(lv_event_t* event) {
    auto* object = static_cast<lv_obj_t*>(lv_event_get_target(event));
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [object](const EpdContentPolicyEntry& e) { return e.object == object; }),
                  entries.end());
}

static bool OpaqueCover(lv_obj_t* object, const lv_area_t& area) {
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN) || lv_obj_get_style_opa(object, LV_PART_MAIN) != LV_OPA_COVER ||
        lv_obj_get_style_bg_opa(object, LV_PART_MAIN) != LV_OPA_COVER ||
        lv_obj_get_style_radius(object, LV_PART_MAIN) != 0 || lv_obj_get_style_bitmap_mask_src(object, LV_PART_MAIN)) {
        return false;
    }
    lv_area_t box;
    lv_obj_get_coords(object, &box);
    return lv_area_is_in(&area, &box, 0);
}

static bool CoveredByChildren(lv_obj_t* parent, uint32_t first, const lv_area_t& area) {
    for (uint32_t i = first; i < lv_obj_get_child_count(parent); ++i) {
        if (OpaqueCover(lv_obj_get_child(parent, i), area)) {
            return true;
        }
    }
    return false;
}

static bool Visible(lv_obj_t* object, lv_display_t* display) {
    if (!lv_obj_is_visible(object)) {
        return false;
    }
    auto* screen = lv_obj_get_screen(object);
    if (screen != lv_display_get_screen_active(display) && screen != lv_display_get_layer_top(display) &&
        screen != lv_display_get_layer_sys(display)) {
        return false;
    }
    lv_area_t area;
    lv_obj_get_coords(object, &area);
    for (auto* node = object; node; node = lv_obj_get_parent(node)) {
        if (lv_obj_get_style_opa(node, LV_PART_MAIN) <= LV_OPA_MIN) {
            return false;
        }
        auto* parent = lv_obj_get_parent(node);
        if (!parent) {
            break;
        }
        if (!lv_obj_has_flag(parent, LV_OBJ_FLAG_OVERFLOW_VISIBLE)) {
            lv_area_t clip;
            lv_obj_get_coords(parent, &clip);
            if (!lv_area_intersect(&area, &area, &clip)) {
                return false;
            }
        }
    }
    for (auto* node = object; lv_obj_get_parent(node); node = lv_obj_get_parent(node)) {
        auto* parent = lv_obj_get_parent(node);
        if (CoveredByChildren(parent, lv_obj_get_index(node) + 1, area)) {
            return false;
        }
    }
    if (screen == lv_display_get_screen_active(display) &&
        CoveredByChildren(lv_display_get_layer_top(display), 0, area)) {
        return false;
    }
    if (screen != lv_display_get_layer_sys(display) && CoveredByChildren(lv_display_get_layer_sys(display), 0, area)) {
        return false;
    }
    return true;
}

static void BlendI1ImageMask(const lv_draw_sw_blend_fill_dsc_t& fill) {
    const unsigned source_luminance = lv_color_luminance(fill.color);
    const unsigned offset = static_cast<unsigned>(fill.relative_area.x1) & 7u;
    auto* dest = static_cast<uint8_t*>(fill.dest_buf);
    const auto* mask = fill.mask_buf;
    for (int32_t y = 0; y < fill.dest_h; ++y) {
        for (int32_t x = 0; x < fill.dest_w; ++x) {
            const unsigned alpha = fill.opa >= LV_OPA_MAX ? mask[x] : LV_OPA_MIX2(mask[x], fill.opa);
            if (alpha == 0) {
                continue;
            }
            const unsigned bit = offset + static_cast<unsigned>(x);
            const uint8_t bit_mask = static_cast<uint8_t>(0x80u >> (bit & 7u));
            auto& pixel = dest[bit / 8];
            const unsigned background_luminance = (pixel & bit_mask) ? 255u : 0u;
            // 与 ARGB 图像一致：先在灰度域混合，再按 I1 阈值落墨。
            unsigned mixed_luminance = source_luminance;
            if (alpha < LV_OPA_MAX) {
                mixed_luminance = (source_luminance * alpha + background_luminance * (255u - alpha)) >> 8;
            }
            if (mixed_luminance > LV_DRAW_SW_I1_LUM_THRESHOLD) {
                pixel |= bit_mask;
            } else {
                pixel &= static_cast<uint8_t>(~bit_mask);
            }
        }
        dest += fill.dest_stride;
        mask += fill.mask_stride;
    }
}

// 仅黑白 UI 和需要反色的图像逐行转换，灰度内容直接交给 LVGL 混合。
static void Blend(lv_draw_task_t* task, const lv_draw_sw_blend_dsc_t* dsc) {
    if (dsc->opa <= LV_OPA_MIN || (dsc->mask_buf && dsc->mask_res == LV_DRAW_SW_MASK_RES_TRANSP)) {
        return;
    }
    lv_area_t area;
    if (!lv_area_intersect(&area, dsc->blend_area, &task->clip_area)) {
        return;
    }
    if (dsc->src_buf && !lv_area_intersect(&area, &area, dsc->src_area)) {
        return;
    }
    if (dsc->mask_buf && dsc->mask_area && !lv_area_intersect(&area, &area, dsc->mask_area)) {
        return;
    }
    auto* layer = task->target_layer;
    const bool argb = layer->color_format == LV_COLOR_FORMAT_ARGB8888;
    const bool binary = layer->color_format == LV_COLOR_FORMAT_I1;
    const auto* base = static_cast<const lv_draw_dsc_base_t*>(task->draw_dsc);
    const auto role = ContentRole(base->obj);
    const bool themed = role == EpdContentRole::UiMonochrome || role == EpdContentRole::UiAntialias;
    const bool invert = task->type == LV_DRAW_TASK_TYPE_IMAGE && themed && UiThemeIsDark();
    const bool preserve = binary || argb || task->type == LV_DRAW_TASK_TYPE_LAYER || GrayRole(role);
    lv_area_t relative = area;
    lv_area_move(&relative, -layer->buf_area.x1, -layer->buf_area.y1);
    const int width = lv_area_get_width(&area), height = lv_area_get_height(&area);
    auto* dest = static_cast<uint8_t*>(lv_draw_layer_go_to_xy(layer, relative.x1, relative.y1));
    const uint8_t* mask = dsc->mask_res == LV_DRAW_SW_MASK_RES_FULL_COVER ? nullptr : dsc->mask_buf;
    int mask_stride = 0;
    if (mask) {
        mask_stride = dsc->mask_stride ? dsc->mask_stride : lv_area_get_width(dsc->mask_area);
        mask += size_t(area.y1 - dsc->mask_area->y1) * mask_stride + area.x1 - dsc->mask_area->x1;
    }
    const int dest_stride = layer->draw_buf->header.stride;
    static std::vector<uint8_t> mask_row;
    if (mask && !preserve) {
        mask_row.resize(width);
    }
    const auto row_mask = [&](int y) -> const uint8_t* {
        if (!mask) {
            return nullptr;
        }
        const auto* input = mask + size_t(y) * mask_stride;
        if (preserve) {
            return input;
        }
        const uint8_t threshold = task->type == LV_DRAW_TASK_TYPE_LABEL ? 0 : 127;
        for (int x = 0; x < width; ++x) {
            mask_row[x] = input[x] > threshold ? 255 : 0;
        }
        return mask_row.data();
    };
    if (!dsc->src_buf) {
        lv_draw_sw_blend_fill_dsc_t fill{};
        fill.dest_buf = dest;
        fill.dest_w = width;
        fill.dest_h = height;
        fill.dest_stride = dest_stride;
        fill.color = dsc->color;
        fill.opa = dsc->opa;
        fill.relative_area = relative;
        fill.mask_buf = mask;
        fill.mask_stride = mask_stride;
        if (!preserve) {
            fill.color = lv_color_luminance(dsc->color) > 16 ? lv_color_white() : lv_color_black();
            fill.opa = LV_OPA_COVER;
        }
        if (binary && task->type == LV_DRAW_TASK_TYPE_IMAGE && mask) {
            BlendI1ImageMask(fill);
        } else if (binary) {
            lv_draw_sw_blend_color_to_i1(&fill);
        } else if (argb) {
            lv_draw_sw_blend_color_to_argb8888(&fill);
        } else if (preserve || !mask) {
            lv_draw_sw_blend_color_to_l8(&fill);
        } else {
            fill.dest_h = 1;
            fill.mask_stride = width;
            for (int y = 0; y < height; ++y) {
                fill.dest_buf = dest + size_t(y) * dest_stride;
                fill.mask_buf = row_mask(y);
                lv_draw_sw_blend_color_to_l8(&fill);
            }
        }
        return;
    }

    lv_draw_sw_blend_image_dsc_t image{};
    image.dest_w = width;
    image.dest_stride = dest_stride;
    image.relative_area = relative;
    image.opa = preserve ? dsc->opa : static_cast<lv_opa_t>(LV_OPA_COVER);
    image.blend_mode = preserve ? dsc->blend_mode : LV_BLEND_MODE_NORMAL;
    const auto blend_image = [&] {
        if (binary) {
            lv_draw_sw_blend_image_to_i1(&image);
        } else if (argb) {
            lv_draw_sw_blend_image_to_argb8888(&image);
        } else {
            lv_draw_sw_blend_image_to_l8(&image);
        }
    };
    const int sx = area.x1 - dsc->src_area->x1;
    const int sy = area.y1 - dsc->src_area->y1;
    const auto* source = static_cast<const uint8_t*>(dsc->src_buf) + size_t(sy) * dsc->src_stride;
    if (preserve && !invert) {
        image.dest_buf = dest;
        image.dest_h = height;
        if (!binary && !argb && task->type == LV_DRAW_TASK_TYPE_LAYER) {
            image.opa = LV_OPA_COVER;
        }
        image.src_stride = dsc->src_stride;
        image.src_color_format = dsc->src_color_format;
        image.src_buf = source + ((sx * lv_color_format_get_bpp(dsc->src_color_format)) >> 3);
        image.src_area = *dsc->src_area;
        lv_area_move(&image.src_area, -layer->buf_area.x1, -layer->buf_area.y1);
        image.mask_buf = mask;
        image.mask_stride = mask_stride;
        blend_image();
        return;
    }

    static std::vector<uint8_t> row;
    row.resize(size_t(width) * 2);
    image.dest_h = 1;
    image.src_buf = row.data();
    image.src_stride = width * 2;
    image.src_color_format = LV_COLOR_FORMAT_AL88;
    image.mask_stride = width;
    for (int y = 0; y < height; ++y) {
        const auto* input = source + size_t(y) * dsc->src_stride;
        for (int x = 0; x < width; ++x) {
            const int i = sx + x;
            unsigned lum = 255, alpha = 255, r = 0, g = 0, b = 0;
            switch (dsc->src_color_format) {
                case LV_COLOR_FORMAT_L8:
                    lum = input[i];
                    break;
                case LV_COLOR_FORMAT_AL88:
                    lum = input[i * 2];
                    alpha = input[i * 2 + 1];
                    break;
                case LV_COLOR_FORMAT_I1:
                    lum = ((input[i / 8] >> (7 - i % 8)) & 1) * 255;
                    break;
                case LV_COLOR_FORMAT_RGB565: {
                    const unsigned p = input[i * 2] | (unsigned(input[i * 2 + 1]) << 8);
                    r = ((p >> 11) & 31) * 255 / 31;
                    g = ((p >> 5) & 63) * 255 / 63;
                    b = (p & 31) * 255 / 31;
                    lum = (r * 77 + g * 150 + b * 29) >> 8;
                    break;
                }
                case LV_COLOR_FORMAT_RGB888:
                    b = input[i * 3];
                    g = input[i * 3 + 1];
                    r = input[i * 3 + 2];
                    lum = (r * 77 + g * 150 + b * 29) >> 8;
                    break;
                case LV_COLOR_FORMAT_ARGB8888:
                    b = input[i * 4];
                    g = input[i * 4 + 1];
                    r = input[i * 4 + 2];
                    lum = (r * 77 + g * 150 + b * 29) >> 8;
                    alpha = input[i * 4 + 3];
                    break;
                case LV_COLOR_FORMAT_A8:
                    lum = lv_color_luminance(dsc->color);
                    alpha = input[i];
                    break;
                default:
                    LV_LOG_WARN("Unsupported L8 source format");
                    break;
            }
            // 图片只转换本次绘制源像素，原图、透明度和蒙版保持不变。
            if (invert) {
                lum = 255 - lum;
            }
            if (!preserve) {
                lum = lum > 16 ? 255 : 0;
            }
            row[x * 2] = lum;
            row[x * 2 + 1] = preserve ? alpha : (alpha > 127 ? 255 : 0);
        }
        image.dest_buf = dest + size_t(y) * dest_stride;
        image.mask_buf = row_mask(y);
        blend_image();
    }
}

static EpdContentRole ContentRole(lv_obj_t* object) {
    bool found = false;
    auto role = EpdContentRole::Monochrome;
    for (auto* node = object; node; node = lv_obj_get_parent(node)) {
        for (const auto& entry : entries) {
            if (entry.object == node) {
                if (entry.role == EpdContentRole::FastMonochrome) {
                    return entry.role;
                }
                if (!found) {
                    role = entry.role;
                    found = true;
                }
                break;
            }
        }
    }
    return role;
}

void EpdSetContentRole(lv_obj_t* object, EpdContentRole role) {
    if (!object) {
        return;
    }
    for (auto& entry : entries) {
        if (entry.object == object) {
            entry.role = role;
            entry.has_gray = GrayRole(role) && ImageHasGray(object);
            lv_obj_invalidate(object);
            return;
        }
    }
    entries.push_back({object, role, GrayRole(role) && ImageHasGray(object)});
    lv_obj_add_event_cb(object, Deleted, LV_EVENT_DELETE, nullptr);
    lv_obj_invalidate(object);
}

bool EpdVisibleContentNeedsGray(lv_display_t* display) {
    for (const auto& entry : entries) {
        if (entry.has_gray && GrayRole(ContentRole(entry.object)) && Visible(entry.object, display)) {
            return true;
        }
    }
    return false;
}

bool EpdContentBlendInit() {
    lv_draw_sw_custom_blend_handler_t handler{LV_COLOR_FORMAT_L8, Blend};
    if (!lv_draw_sw_register_blend_handler(&handler)) {
        return false;
    }
    // 圆角区域使用 ARGB 中间图层，也需遵循主题反色和黑白策略。
    handler.dest_cf = LV_COLOR_FORMAT_ARGB8888;
    if (!lv_draw_sw_register_blend_handler(&handler)) {
        return false;
    }
    handler.dest_cf = LV_COLOR_FORMAT_I1;
    return lv_draw_sw_register_blend_handler(&handler);
}
