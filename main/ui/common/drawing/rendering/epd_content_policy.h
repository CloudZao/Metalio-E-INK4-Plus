#pragma once
#include <lvgl.h>

// 内容用途独立于文件格式；仅显式标记的可见内容参与灰度判定。
enum class EpdContentRole {
    Monochrome,          // 二值内容
    FastMonochrome,      // 整个子树使用快速二值显示
    Shelf,               // 随界面主题转换的书架底座灰阶
    Cover,               // 书籍封面
    Illustration,        // 阅读插图
    WallpaperThumbnail,  // 壁纸缩略图
    WallpaperPreview,    // 壁纸预览
    Photo,               // 照片
    ReaderAntialias,     // 阅读文字抗锯齿
    AssistantImage,      // 助手图片
    ApplicationImage,    // 应用已完成量化的图片，不再施加系统图片压暗
    UiMonochrome,        // 随界面主题转换的二值文字与纹理
    UiAntialias          // 随界面主题转换并保留抗锯齿的文字与纹理
};

/** @brief 设置内容用途；主题文字与纹理使用白底黑字源像素，快速二值模式作用于子树，不改写图像数据。 */
void EpdSetContentRole(lv_obj_t* object, EpdContentRole role);

/** @brief 判断显示器当前可见内容是否需要灰度显示 */
bool EpdVisibleContentNeedsGray(lv_display_t* display);

/** @brief 初始化按内容用途选择显示模式的混合钩子 */
bool EpdContentBlendInit();
