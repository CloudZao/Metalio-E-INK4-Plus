#pragma once

#include <lvgl.h>

inline constexpr lv_obj_flag_t kTouchUiPagedVerticalDrag = LV_OBJ_FLAG_USER_2;  // 分页列表独占纵向拖动
inline constexpr lv_obj_flag_t kTouchUiOwnsHorizontalDrag = LV_OBJ_FLAG_USER_4; // 控件独占横向手势，禁止全局导航

/** @brief 配置分页视口；手势外框可包含固定操作区，指示条可绘制在独立外框上。 */
void ScreenConfigurePagedViewport(lv_obj_t* viewport, bool owns_drag, lv_event_cb_t gesture = nullptr,
                                  lv_obj_t* gesture_area = nullptr, lv_obj_t* scrollbar_area = nullptr);

/** @brief 按可视高度翻页；rows 非空时对齐其中的子项，位置变化时返回 true。 */
bool ScreenScrollViewportPage(lv_obj_t* viewport, int direction, lv_obj_t* rows = nullptr);

/**
 * @brief 识别纵向分页手势，业务接纳后停止事件传播并等待松手
 * @param turn 翻页回调，方向为 1（下一页）或 -1（上一页），返回是否接纳
 * @param context 由业务持有的回调上下文，不由公共层保存
 */
void ScreenHandlePagedGesture(lv_event_t* event, bool (*turn)(void*, int), void* context);

/** @brief 判断触点下的页面是否保留纵向拖动；须在LVGL线程或持锁时调用。 */
bool ScreenPageOwnsVerticalDrag(lv_point_t point);

/**
 * @brief 在 UI 任务识别左右滑动，松手后分发底部翻页键的默认功能。
 * @param point 当前触点；方向未明确时回写起点，调用方须使用回写坐标向 LVGL 交付触摸。
 * @param valid 当前触点及起点是否有效；无效按下会忽略至松手。
 * @return true 表示已锁定横向拖动，调用方须向 LVGL 报告松开以取消点击及滚动。
 */
bool ScreenHandleHorizontalSwipe(lv_indev_t* indev, bool pressed, lv_point_t& point,
                                 lv_point_t origin, bool valid);
