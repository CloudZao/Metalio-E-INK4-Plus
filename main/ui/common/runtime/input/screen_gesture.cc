#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <esp_log.h>
#include "infra/storage/key_bindings.h"
#include "ui/common/runtime/input/input_dispatch.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/widgets/screen_frontlight.h"
#include "ui/common/widgets/screen_scrollbar.h"
#include "ui/common/runtime/modal.h"

struct ScreenHorizontalSwipe {
    bool tracking = false; // 已记录本次触摸起点
    bool ignored = false; // 已交给控件或作废，松手前不再识别
    bool horizontal = false; // 已锁定横向拖动，不再交给纵向列表
    lv_dir_t direction = LV_DIR_NONE; // 已消费的滑动方向
    lv_point_t origin = {}; // 当前屏幕逻辑坐标
    lv_obj_t* screen = nullptr; // 手势开始时的页面，仅比较地址
    uint32_t epoch = 0; // 作废跨页面的手势
};

struct ScreenSwipeRequest {
    const char* key = nullptr; // 固定默认功能，不经过自定义按键绑定
    lv_obj_t* screen = nullptr; // 排队期间的页面身份
    uint32_t epoch = 0; // 排队期间的输入代次
};

static ScreenHorizontalSwipe s_swipe;
static ScreenSwipeRequest s_pending_swipe;

static lv_obj_t* FindGestureTarget(lv_obj_t* obj, lv_point_t point) {
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) {
        return nullptr;
    }
    lv_obj_transform_point(obj, &point, LV_OBJ_POINT_TRANSFORM_FLAG_INVERSE);
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    if (point.x < area.x1 || point.x > area.x2 || point.y < area.y1 || point.y > area.y2) {
        return nullptr;
    }
    for (int32_t i = static_cast<int32_t>(lv_obj_get_child_count(obj)) - 1; i >= 0; --i) {
        if (auto* child = FindGestureTarget(lv_obj_get_child(obj, i), point)) {
            return child;
        }
    }
    return obj;
}

static void ForwardPagedGesture(lv_event_t* event);
static void PagedViewportEvent(lv_event_t* event);

static bool ControlOwnsDrag(lv_point_t point, bool horizontal) {
    lv_obj_t* layers[] = {lv_layer_sys(), lv_layer_top(), lv_screen_active()};
    for (auto* layer : layers) {
        auto* target = FindGestureTarget(layer, point);
        if (!target || (horizontal && target == layer)) {
            continue;
        }
        for (auto* object = target; object; object = lv_obj_get_parent(object)) {
            if (horizontal) {
                if (lv_obj_has_flag(object, kTouchUiOwnsHorizontalDrag) ||
                    lv_obj_check_type(object, &lv_slider_class) || lv_obj_check_type(object, &lv_switch_class) ||
                    lv_obj_check_type(object, &lv_textarea_class) || lv_obj_check_type(object, &lv_keyboard_class)) {
                    return true;
                }
            } else {
                if (lv_obj_has_flag(object, kTouchUiPagedVerticalDrag)) {
                    return true;
                }
                for (uint32_t i = 0; i < lv_obj_get_event_count(object); ++i) {
                    auto* event = lv_obj_get_event_dsc(object, i);
                    const auto callback = lv_event_dsc_get_cb(event);
                    lv_obj_t* viewport = nullptr;
                    if (callback == PagedViewportEvent) {
                        viewport = object;
                    } else if (callback == ForwardPagedGesture) {
                        viewport = static_cast<lv_obj_t*>(lv_event_dsc_get_user_data(event));
                    }
                    if (viewport && lv_obj_get_scroll_top(viewport) + lv_obj_get_scroll_bottom(viewport) > 0) {
                        return true;
                    }
                }
            }
            if (lv_obj_has_flag(object, LV_OBJ_FLAG_SCROLLABLE) &&
                (lv_obj_get_scroll_dir(object) & (horizontal ? LV_DIR_HOR : LV_DIR_VER)) != 0) {
                const int range = horizontal ? lv_obj_get_scroll_left(object) + lv_obj_get_scroll_right(object)
                                             : lv_obj_get_scroll_top(object) + lv_obj_get_scroll_bottom(object);
                if (range > 0) {
                    return true;
                }
            }
            if (UiModal::IsRoot(object)) {
                break;
            }
        }
        if (target != layer) {
            return false;
        }
    }
    return false;
}

static bool SwipeNavigationAllowed() {
    return KeyBindingsGesturesEnabled() && !UiInputNavigationBlocked() && !ScreenFrontlightIsVisible();
}

static void DispatchHorizontalSwipe(void*) {
    const auto request = s_pending_swipe;
    s_pending_swipe = {};
    if (request.key && request.screen == lv_screen_active() && request.epoch == VkKey_InputEpoch() &&
        SwipeNavigationAllowed()) {
        VkKey_Dispatch(request.key);
    }
}

static void ForwardPagedGesture(lv_event_t* event) {
    lv_obj_send_event(static_cast<lv_obj_t*>(lv_event_get_user_data(event)), LV_EVENT_GESTURE, nullptr);
    lv_event_stop_bubbling(event);
}

static void DrawPagedScrollbar(lv_event_t* event) {
    auto* viewport = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
    const int current = lv_obj_get_scroll_y(viewport);
    ScreenScrollbarDrawRange(event, current, current + lv_obj_get_scroll_bottom(viewport), lv_obj_get_content_height(viewport),
                             {UiSx(3), UiSx(2) + 2, UiSy(16)});
}

static void PagedViewportEvent(lv_event_t* event) {
    auto* viewport = lv_event_get_current_target_obj(event);
    if (lv_event_get_target_obj(event) != viewport) {
        return;
    }
    auto* area = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
    const auto code = lv_event_get_code(event);
    if (code == LV_EVENT_DELETE) {
        lv_obj_remove_event_cb_with_user_data(area, DrawPagedScrollbar, viewport);
        if (auto* parent = lv_obj_get_parent(viewport)) {
            lv_obj_remove_event_cb_with_user_data(parent, ForwardPagedGesture, viewport);
        }
    } else if (area != viewport && (code == LV_EVENT_LAYOUT_CHANGED || code == LV_EVENT_SCROLL)) {
        ScreenScrollbarShow(area);
    }
}

void ScreenConfigurePagedViewport(lv_obj_t* viewport, bool owns_drag, lv_event_cb_t gesture,
                                  lv_obj_t* gesture_area, lv_obj_t* scrollbar_area) {
    lv_obj_clear_flag(viewport, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ELASTIC |
                                                         LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_GESTURE_BUBBLE));
    lv_obj_add_flag(viewport, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flag(viewport, kTouchUiPagedVerticalDrag, owns_drag);
    lv_obj_set_scroll_dir(viewport, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(viewport, LV_SCROLLBAR_MODE_OFF);
    if (gesture) {
        auto* area = scrollbar_area ? scrollbar_area : viewport;
        lv_obj_add_event_cb(area, DrawPagedScrollbar, LV_EVENT_DRAW_POST_END, viewport);
        ScreenScrollbarAttach(area);
        lv_obj_add_event_cb(viewport, PagedViewportEvent, LV_EVENT_ALL, area);
        lv_obj_add_event_cb(viewport, gesture, LV_EVENT_GESTURE, viewport);
        if (gesture_area) {
            lv_obj_remove_flag(gesture_area, LV_OBJ_FLAG_GESTURE_BUBBLE);
            lv_obj_add_event_cb(gesture_area, ForwardPagedGesture, LV_EVENT_GESTURE, viewport);
        }
    }
}

bool ScreenScrollViewportPage(lv_obj_t* viewport, int direction, lv_obj_t* rows) {
    lv_obj_update_layout(viewport);
    const int current = lv_obj_get_scroll_y(viewport);
    const int maximum = std::max<int>(0, current + lv_obj_get_scroll_bottom(viewport));
    const int height = lv_obj_get_content_height(viewport);
    if (maximum == 0 || height <= 0) {
        return false;
    }
    int target = current + (direction > 0 ? height : -height);
    if (rows && target > 0) {
        lv_area_t area;
        lv_obj_get_content_coords(viewport, &area);
        const int edge = area.y1 + target - current;
        for (uint32_t i = 0; i < lv_obj_get_child_count(rows); ++i) {
            lv_area_t row;
            lv_obj_get_coords(lv_obj_get_child(rows, i), &row);
            if (row.y1 <= edge && row.y2 >= edge) {
                const int aligned = current + row.y1 - area.y1;
                // 超过一屏的行仍须向前翻动，避免始终停在该行顶部。
                if (direction < 0 || aligned > current) {
                    target = aligned;
                }
                break;
            }
        }
    }
    target = std::clamp(target, 0, maximum);
    if (target == current) {
        return false;
    }
    lv_obj_scroll_to_y(viewport, target, LV_ANIM_OFF);
    return true;
}

void ScreenHandlePagedGesture(lv_event_t* event, bool (*turn)(void*, int), void* context) {
    auto* input = lv_indev_active();
    if (!input) {
        return;
    }
    const auto direction = lv_indev_get_gesture_dir(input);
    if (direction != LV_DIR_TOP && direction != LV_DIR_BOTTOM) {
        return;
    }
    if (turn(context, direction == LV_DIR_TOP ? 1 : -1)) {
        lv_event_stop_processing(event);
        lv_event_stop_bubbling(event);
        lv_indev_wait_release(input);
    }
}

bool ScreenPageOwnsVerticalDrag(lv_point_t point) {
    return ControlOwnsDrag(point, false);
}

bool ScreenHandleHorizontalSwipe(lv_indev_t* indev, bool pressed, lv_point_t& point,
                                 lv_point_t origin, bool valid) {
    const bool consumed = s_swipe.horizontal;
    if (!pressed) {
        if (s_swipe.direction != LV_DIR_NONE && !s_swipe.ignored && s_swipe.screen == lv_screen_active() &&
            s_swipe.epoch == VkKey_InputEpoch() && SwipeNavigationAllowed()) {
            s_pending_swipe = {s_swipe.direction == LV_DIR_LEFT ? "vk_next" : "vk_prev",
                               s_swipe.screen, s_swipe.epoch};
            if (lv_async_call(DispatchHorizontalSwipe, nullptr) != LV_RESULT_OK) {
                s_pending_swipe = {};
                ESP_LOGE("ScreenGesture", "operation=page_swipe stage=dispatch result=queue_failed");
            }
        }
        s_swipe = {};
        return consumed;
    }
    if (s_swipe.ignored) {
        return consumed;
    }
    if (!valid || !SwipeNavigationAllowed() || s_pending_swipe.key ||
        (s_swipe.tracking && (s_swipe.screen != lv_screen_active() || s_swipe.epoch != VkKey_InputEpoch()))) {
        s_swipe.ignored = true;
        return consumed;
    }
    if (!s_swipe.tracking) {
        s_swipe.tracking = true;
        s_swipe.origin = origin;
        s_swipe.screen = lv_screen_active();
        s_swipe.epoch = VkKey_InputEpoch();
        if (ControlOwnsDrag(origin, true)) {
            s_swipe.ignored = true;
            return false;
        }
    }
    const int dx = point.x - s_swipe.origin.x;
    const int dy = point.y - s_swipe.origin.y;
    const int distance_x = std::abs(dx);
    const int distance_y = std::abs(dy);
    if (!s_swipe.horizontal) {
        const bool horizontal = distance_x >= UiSx(16) && distance_x * 2 > distance_y * 3;
        const bool vertical = distance_y >= UiSy(16) && distance_y * 2 > distance_x * 3;
        const bool diagonal = distance_x >= UiSx(32) || distance_y >= UiSy(32);
        if (vertical || (diagonal && !horizontal && distance_y >= distance_x)) {
            s_swipe.ignored = true;
            return false;
        }
        if (!horizontal && !diagonal) {
            // 方向尚未明确时固定触点，避免起手抖动先触发 LVGL 纵向滚动。
            point = s_swipe.origin;
            return false;
        }
        s_swipe.horizontal = true;
        lv_indev_wait_release(indev);
    }
    if (s_swipe.direction == LV_DIR_NONE && distance_x >= UiSx(60)) {
        s_swipe.direction = dx < 0 ? LV_DIR_LEFT : LV_DIR_RIGHT;
    }
    return true;
}
