#pragma once
#include <lvgl.h>
// 固定图标按原尺寸保存为 A1 透明蒙版，前景色由控件样式统一指定。
static const uint8_t kSheetTocPixels[] = {
    0,60,0,0,124,0,0,126,0,0,126,0,0,254,0,0,255,0,1,239,0,1,231,128,
    1,231,128,3,199,128,3,195,192,3,195,192,7,131,192,7,129,224,7,129,224,15,255,224,
    15,255,240,31,255,240,31,255,248,30,0,120,60,0,120,60,0,60,60,0,60,120,0,60,
    120,0,30,120,0,30,240,0,30,
};
static const lv_image_dsc_t* SheetTocIcon() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 24;
        d.header.h = 27;
        d.header.stride = 3;
        d.data_size = sizeof(kSheetTocPixels);
        d.data = kSheetTocPixels;
        return d;
    }();
    return &icon;
}
static const uint8_t kSheetFontPixels[] = {
    56,0,0,0,124,63,255,224,254,63,255,240,254,63,255,240,254,63,255,240,124,0,0,0,
    56,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,56,0,0,0,124,0,0,0,
    254,63,255,240,254,63,255,240,254,63,255,240,124,31,255,224,56,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,48,0,0,0,124,0,0,0,252,63,255,224,254,63,255,240,
    254,63,255,240,124,63,255,224,56,0,0,0,0,0,0,0,
};
static const lv_image_dsc_t* SheetFontIcon() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 28;
        d.header.h = 28;
        d.header.stride = 4;
        d.data_size = sizeof(kSheetFontPixels);
        d.data = kSheetFontPixels;
        return d;
    }();
    return &icon;
}
static const uint8_t kSheetSettingsPixels[] = {
    0,224,56,3,3,248,254,3,7,255,255,3,7,159,207,3,7,3,7,3,7,0,7,3,
    6,0,7,3,14,0,3,131,14,31,195,195,60,63,225,227,252,120,241,251,240,112,112,123,
    224,96,56,59,224,224,56,59,224,96,48,59,240,112,48,123,248,120,0,251,60,63,1,227,
    30,31,131,195,14,3,3,131,6,0,3,3,7,0,7,3,7,0,7,3,7,159,199,3,
    7,255,255,3,3,253,254,3,0,240,120,3,0,0,0,3,
};
static const lv_image_dsc_t* SheetSettingsIcon() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 30;
        d.header.h = 28;
        d.header.stride = 4;
        d.data_size = sizeof(kSheetSettingsPixels);
        d.data = kSheetSettingsPixels;
        return d;
    }();
    return &icon;
}

static const uint8_t kSheetBookmarkPixels[] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,3,255,255,224,3,255,255,224,
    3,255,255,224,3,255,255,224,3,255,255,224,3,255,255,224,3,255,255,224,3,255,255,224,
    3,255,255,224,3,255,255,255,3,255,255,255,3,255,255,224,3,255,255,224,3,255,255,224,
    3,255,255,224,3,255,255,224,3,255,255,224,3,255,255,224,3,255,255,224,3,255,255,224,
    3,255,127,224,3,254,63,224,3,248,15,224,3,224,3,224,3,192,0,224,3,0,0,96,
    0,0,0,0,0,0,0,0,
};
static const lv_image_dsc_t* SheetBookmarkIcon() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 32;
        d.header.h = 32;
        d.header.stride = 4;
        d.data_size = sizeof(kSheetBookmarkPixels);
        d.data = kSheetBookmarkPixels;
        return d;
    }();
    return &icon;
}

static const uint8_t kSheetBookmarkNavPixels[] = {
    63,255,255,248,127,255,255,252,255,255,255,254,255,255,255,254,240,30,15,30,240,30,15,30,
    240,30,15,30,240,30,255,30,240,31,255,30,240,31,255,30,240,31,255,30,240,31,159,30,
    240,30,15,30,240,12,6,30,240,0,0,30,240,0,0,30,240,0,0,30,240,0,0,30,
    240,0,0,30,240,0,0,30,240,0,0,30,240,0,0,30,240,0,0,30,240,0,0,30,
    240,0,0,30,240,0,0,30,240,0,0,30,255,255,255,254,255,255,255,254,255,255,255,252,
    127,255,255,252,0,0,0,0,
};
static const lv_image_dsc_t* SheetBookmarkNavIcon() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 32;
        d.header.h = 32;
        d.header.stride = 4;
        d.data_size = sizeof(kSheetBookmarkNavPixels);
        d.data = kSheetBookmarkNavPixels;
        return d;
    }();
    return &icon;
}

// 28x28 耳机图标（听书）
static const uint8_t kSheetAudiobookPixels[] = {
    0,0,0,0,0,0,0,0,0,63,192,0,0,255,240,0,3,192,60,0,7,0,14,0,
    14,0,7,0,12,0,3,0,12,0,3,0,12,0,3,0,28,0,3,128,30,0,7,128,
    63,0,15,192,63,0,15,192,63,0,15,192,63,0,15,192,63,0,15,192,63,0,15,192,
    63,0,15,192,63,0,15,192,63,0,15,192,30,0,7,128,12,0,3,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
};
static const lv_image_dsc_t* SheetAudiobookIcon() {
    static const lv_image_dsc_t icon = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_A1;
        d.header.w = 28;
        d.header.h = 28;
        d.header.stride = 4;
        d.data_size = sizeof(kSheetAudiobookPixels);
        d.data = kSheetAudiobookPixels;
        return d;
    }();
    return &icon;
}
