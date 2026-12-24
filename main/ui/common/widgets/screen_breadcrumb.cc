#include <algorithm>
#include <cstring>
#include <utility>
#include "ui/common/widgets/screen_breadcrumb.h"
#include "ui/common/drawing/display.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_text.h"

static constexpr lv_coord_t kMenuRowH = UiSy(51);
static constexpr lv_coord_t kPathCrumbMinW = UiSx(16);

void ScreenBreadcrumb::Create(lv_obj_t* parent, Navigate navigate) {
    Dismiss();
    layout_width_ = 0;
    navigate_ = navigate;
    bar_ = lv_obj_create(parent);
    lv_obj_remove_style_all(bar_);
    lv_obj_set_width(bar_, 0);
    lv_obj_set_height(bar_, kScreenListHeaderH);
    lv_obj_set_flex_grow(bar_, 1);
    lv_obj_set_flex_flow(bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(bar_, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_add_event_cb(bar_, [](lv_event_t* event) {
        auto* self = static_cast<ScreenBreadcrumb*>(lv_event_get_user_data(event));
        if (self->bar_ == lv_event_get_target(event)) {
            self->bar_ = nullptr;
            self->segments_.clear();
            self->path_.clear();
        }
    }, LV_EVENT_DELETE, this);
}

void ScreenBreadcrumb::Dismiss() {
    if (menu_ != nullptr) {
        lv_obj_delete(menu_);
    }
}

void ScreenBreadcrumb::OpenMenu(lv_obj_t* anchor) {
    if (menu_ || first_visible_ <= 1) {
        return;
    }
    auto* mask = lv_obj_create(lv_obj_get_screen(bar_));
    if (mask == nullptr) {
        return;
    }
    menu_ = mask;
    lv_obj_remove_style_all(mask);
    lv_obj_set_size(mask, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_opa(mask, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(mask, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(mask, [](lv_event_t* event) {
        if (lv_event_get_target(event) == lv_event_get_current_target(event)) {
            lv_obj_delete(lv_event_get_current_target_obj(event));
        }
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_null_on_delete(&menu_);
    modal_.Bind(mask, nullptr, nullptr, UiModalPolicy::DismissibleWithHome);

    const lv_coord_t max_width = std::max<lv_coord_t>(
        1, std::min<lv_coord_t>(UiSx(320), LV_HOR_RES - UiSx(24)));
    lv_coord_t menu_width = std::min<lv_coord_t>(UiSx(180), max_width);
    for (int index = 1; index < first_visible_; ++index) {
        const auto& segment = segments_[static_cast<size_t>(index)];
        menu_width = std::max(menu_width, segment.width + UiSx(40));
    }
    menu_width = std::min(menu_width, max_width);
    const lv_coord_t max_height = std::max<lv_coord_t>(kMenuRowH, LV_VER_RES - ScreenStatusBarHeight() - UiSy(24));
    const lv_coord_t height = std::min<lv_coord_t>(
        max_height, (first_visible_ - 1) * kMenuRowH + UiSy(16));
    auto* menu = lv_obj_create(mask);
    if (menu == nullptr) {
        Dismiss();
        return;
    }
    lv_obj_remove_style_all(menu);
    lv_obj_set_size(menu, menu_width, height);
    ScreenStyleDialogCard(menu, UiSx(8));
    lv_obj_set_flex_flow(menu, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(menu, 0, 0);
    lv_obj_clear_flag(menu, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(menu, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(menu, LV_SCROLLBAR_MODE_OFF);

    lv_area_t ellipsis_area{};
    lv_obj_get_coords(anchor, &ellipsis_area);
    lv_coord_t x = std::clamp<lv_coord_t>(ellipsis_area.x1, UiSx(12), LV_HOR_RES - menu_width - UiSx(12));
    lv_coord_t y = ellipsis_area.y2 + UiSy(4);
    if (y + height > LV_VER_RES - UiSy(8)) {
        y = std::max<lv_coord_t>(ScreenStatusBarHeight() + UiSy(8), ellipsis_area.y1 - height - UiSy(4));
    }
    lv_obj_set_pos(menu, x, y);
    for (int index = 1; index < first_visible_; ++index) {
        const auto& segment = segments_[static_cast<size_t>(index)];
        AddItem(menu, index, segment.name.c_str(), lv_pct(100));
    }
}

void ScreenBreadcrumb::AddItem(lv_obj_t* parent, int index, const char* text, lv_coord_t width) {
    const bool in_menu = parent != bar_;
    auto* item = lv_obj_create(parent);
    lv_obj_remove_style_all(item);
    lv_obj_set_size(item, width, in_menu ? kMenuRowH : kScreenListHeaderH);
    if (in_menu && index < first_visible_ - 1) {
        lv_obj_set_style_border_side(item, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(item, 1, 0);
        lv_obj_set_style_border_color(item, UiColorForeground(), 0);
    }
    lv_obj_add_flag(item, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(item, LV_OBJ_FLAG_SCROLLABLE);
    HapticAttachClick(item);
    lv_obj_set_user_data(item, this);
    lv_obj_add_event_cb(item, [](lv_event_t* event) {
        auto* target = lv_event_get_current_target_obj(event);
        auto* self = static_cast<ScreenBreadcrumb*>(lv_obj_get_user_data(target));
        const auto index = reinterpret_cast<intptr_t>(lv_event_get_user_data(event));
        if (index < 0) {
            self->OpenMenu(target);
        } else if (static_cast<size_t>(index) < self->segments_.size()) {
            // 导航回调可能重建目录栏，目标路径须独立于组件状态。
            const auto destination = self->path_.substr(0, self->segments_[index].path_length);
            self->Dismiss();
            self->navigate_(destination);
        }
    }, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    auto* label = lv_label_create(item);
    lv_label_set_text(label, text);
    const auto* font = in_menu ? UiFont() : ScreenListTitleFont();
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_size(label, in_menu ? lv_pct(95) : width, ScreenTextHeight(font));
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_center(label);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
}

static void AddPathSeparator(lv_obj_t* parent, const char* text, const lv_font_t* font) {
    auto* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
}

void ScreenBreadcrumb::Update(const char* root_path, const char* title, const std::string& path) {
    if (bar_ == nullptr) {
        return;
    }
    const lv_coord_t available = std::max<lv_coord_t>(1, ScreenContentSize(bar_).width);
    const size_t root_length = std::strlen(root_path);
    // 翻页、勾选和容量更新不应关闭用户已展开的目录菜单。
    if (available == layout_width_ && !segments_.empty() && segments_.front().name == title &&
        segments_.front().path_length == root_length && path_.compare(0, root_length, root_path) == 0 &&
        path_ == path) {
        return;
    }
    layout_width_ = 0;
    Dismiss();
    lv_obj_clean(bar_);
    segments_.clear();
    path_ = path;
    const auto* font = ScreenListTitleFont();
    auto add_segment = [this, font](std::string name, size_t path_length) {
        const auto width = std::max(kPathCrumbMinW, ScreenMeasureTextWidth(font, name.c_str()));
        segments_.push_back({std::move(name), path_length, width});
    };
    add_segment(title, root_length);
    for (size_t offset = root_length + 1; offset < path_.size();) {
        const size_t separator = path_.find('/', offset);
        const size_t end = separator == std::string::npos ? path_.size() : separator;
        add_segment(path_.substr(offset, end - offset), end);
        if (separator == std::string::npos) {
            break;
        }
        offset = end + 1;
    }

    const char* separator = "/";
    const lv_coord_t divider_width = ScreenMeasureTextWidth(font, separator);
    const lv_coord_t ellipsis_width = std::max(kPathCrumbMinW, ScreenMeasureTextWidth(font, "..."));
    const int count = static_cast<int>(segments_.size());
    lv_coord_t used = (count - 1) * divider_width;
    for (const auto& segment : segments_) {
        used += segment.width;
    }

    first_visible_ = 1;
    if (used > available && count > 2) {
        // 保留根目录和当前目录，从最旧的中间目录开始折叠。
        used += ellipsis_width + divider_width;
        while (used > available && first_visible_ < count - 1) {
            used -= segments_[static_cast<size_t>(first_visible_)].width + divider_width;
            ++first_visible_;
        }
    }
    const auto& root = segments_.front();
    AddItem(bar_, 0, root.name.c_str(), std::min(root.width, available));
    if (first_visible_ > 1) {
        AddPathSeparator(bar_, separator, font);
        AddItem(bar_, -1, "...", ellipsis_width);
    }
    for (int index = first_visible_; index < count; ++index) {
        AddPathSeparator(bar_, separator, font);
        const auto& segment = segments_[static_cast<size_t>(index)];
        const lv_coord_t width = (index == count - 1 && used > available)
            ? std::max(kPathCrumbMinW, segment.width - (used - available)) : segment.width;
        AddItem(bar_, index, segment.name.c_str(), width);
    }
    layout_width_ = available;
}
