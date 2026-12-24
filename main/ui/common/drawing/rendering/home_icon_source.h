#pragma once

#include <lvgl.h>

/** @brief 优先使用 Flash 中的 A1 固定图标，未收录时保留资源路径 */
const void* HomeIconSource(const char* path);

/** @brief 确保内嵌 A1 和 A8 蒙版解码器已注册 */
bool HomeIconDecoderReady();

/** @brief 将黑色透明图标完整解码为 A8 后绑定；占用控件 user_data，销毁时释放缓存 */
bool HomeIconSetFullSource(lv_obj_t* image, const char* path);
