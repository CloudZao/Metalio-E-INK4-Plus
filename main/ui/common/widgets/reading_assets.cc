#include <array>
#include <lvgl.h>
#include "ui/common/drawing/rendering/home_icon_source.h"
#include "ui/common/widgets/reading_assets.h"

void ReadingSetSurface(lv_obj_t* panel, ReadingSurface surface) {
    static constexpr std::array<int, 3> ink = {4, 3, 2}; // 各区域相对于常规灰底的黑度，单位为四分之一
    const auto index = static_cast<size_t>(surface);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    if constexpr (BOARD_DISPLAY_GRAY_LEVELS <= 2) {
        alignas(4) static constexpr auto dots = [] {
            std::array<std::array<uint8_t, 16>, ink.size()> pixels{};
            for (size_t i = 0; i < ink.size(); ++i) {
                const int density = kShelfTopDensity * ink[i] / 4;
                for (int y = 0; y < 4; ++y) {
                    for (int x = 0; x < 4; ++x) {
                        pixels[i][y * 4 + x] = ShelfDitherInk(x, y, density) ? 255 : 0;
                    }
                }
            }
            return pixels;
        }();
        static const auto masks = [] {
            std::array<lv_image_dsc_t, dots.size()> images{};
            for (size_t i = 0; i < images.size(); ++i) {
                images[i].header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .flags = 0,
                                    .w = 4, .h = 4, .stride = 4, .reserved_2 = 0};
                images[i].data_size = dots[i].size();
                images[i].data = dots[i].data();
            }
            return images;
        }();
        lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
        lv_obj_set_style_bg_image_src(panel, &masks[index], 0);
        lv_obj_set_style_bg_image_tiled(panel, true, 0);
        lv_obj_set_style_bg_image_recolor(panel, UiColorForeground(), 0);
        lv_obj_set_style_bg_image_recolor_opa(panel, LV_OPA_COVER, 0);
    } else {
        constexpr uint8_t standard_ink = 255 - 0xad;
        const uint8_t density = standard_ink * ink[index] / 4;
        const uint8_t value = UiThemeIsDark() ? density : 255 - density;
        lv_obj_set_style_bg_color(panel, lv_color_make(value, value, value), 0);
    }
}

lv_obj_t* ReadingImage(lv_obj_t* parent, const lv_image_dsc_t& source) {
    auto* image = lv_image_create(parent);
    lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(image, LV_OBJ_FLAG_SCROLLABLE);
    if (HomeIconDecoderReady()) {
        lv_image_set_src(image, &source);
        lv_obj_set_style_image_recolor(image, UiColorForeground(), 0);
        lv_obj_set_style_image_recolor_opa(image, LV_OPA_COVER, 0);
    }
    return image;
}

lv_obj_t* ReadingLine(lv_obj_t* parent, const char* text, UiFontRole role, int x, int y, int w, int h,
                      lv_text_align_t align) {
    const auto* font = UiFont(role);
    auto* label = lv_label_create(parent);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_style_text_align(label, align, 0);
    lv_obj_set_size(label, w, font->line_height);
    lv_obj_set_pos(label, x, y + (h - font->line_height) / 2);
    lv_label_set_text(label, text);
    return label;
}
