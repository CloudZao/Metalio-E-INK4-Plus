#pragma once
#include <lvgl.h>

constexpr lv_coord_t kUiQrFrameInset = 5;  // 二维码单侧外框与留白总宽度

/** @brief 创建统一黑框、静区和黑白配色的二维码，返回框内二维码控件。 */
lv_obj_t* UiCreateQrCode(lv_obj_t* parent, lv_coord_t side);

/** @brief 调整二维码及外框尺寸，调用后须重新编码内容。 */
void UiResizeQrCode(lv_obj_t* qr, lv_coord_t side);

/** @brief 创建纵向排列的二维码步骤，后续步骤在上方显示分隔线。 */
lv_obj_t* UiCreateQrStep(lv_obj_t* parent, bool divider);

/** @brief 根据可见内容的实测高度为一个或两个二维码分配等高空间，调整后需重新编码。 */
void UiFitQrSteps(lv_obj_t* viewport, lv_obj_t* first, lv_obj_t* second = nullptr);

/** @brief 更新二维码，编码失败时记录日志并返回 false。 */
bool UiPaintQrCode(lv_obj_t* qr, const char* text);

/** @brief 按页面可用空间创建二维码。 */
lv_obj_t* UiCreateAutoQrCode(lv_obj_t* parent);
