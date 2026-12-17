#include <cstring>
#include <new>
#include "ui/common/widgets/screen_search_field.h"
#include "assets/lang_screen.h"
#include "ui/common/drawing/rendering/home_icon_source.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/widgets/ime/zh_CN/screen_pinyin_input.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_keyboard.h"
#include "ui/common/widgets/screen_options.h"

static lv_obj_t* SearchFieldCreateContainer(lv_obj_t* parent) {
    auto* object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(object, LV_DIR_NONE);
    return object;
}

static void SearchFieldAddLine(lv_obj_t* parent, const lv_point_precise_t* points) {
    auto* line = lv_line_create(parent);
    lv_line_set_points(line, points, 2);
    lv_obj_set_style_line_width(line, 2, 0);
    lv_obj_set_style_line_color(line, UiColorForeground(), 0);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
}

ScreenSearchField::~ScreenSearchField() {
    if (row_) {
        lv_obj_delete(row_);
    }
}

lv_obj_t* ScreenSearchField::Create(lv_obj_t* parent, lv_coord_t width, const lv_font_t* font,
                                    const char* hint, const char* query, Apply apply, CanEdit can_edit,
                                    uint32_t max_length, const lv_image_dsc_t* search_icon) {
    if (row_) {
        lv_obj_delete(row_);
    }
    apply_ = apply;
    can_edit_ = can_edit;
    row_ = SearchFieldCreateContainer(parent);
    lv_obj_set_size(row_, width, kHeight);
    ScreenStyleOutlineInputContainer(row_);
    lv_obj_set_style_pad_column(row_, UiSx(10), 0);
    lv_obj_add_flag(row_, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(row_);
    const auto open = [](lv_event_t* event) {
        static_cast<ScreenSearchField*>(lv_event_get_user_data(event))->Open();
    };
    lv_obj_add_event_cb(row_, open, LV_EVENT_CLICKED, this);
    lv_obj_add_event_cb(row_, [](lv_event_t* event) {
        auto* field = static_cast<ScreenSearchField*>(lv_event_get_user_data(event));
        if (field->keyboard_) {
            lv_obj_delete(field->keyboard_);
        }
        field->row_ = field->input_ = field->clear_ = nullptr;
    }, LV_EVENT_DELETE, this);

    if (search_icon && HomeIconDecoderReady()) {
        auto* image = lv_image_create(row_);
        lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE);
        lv_image_set_src(image, search_icon);
        lv_obj_set_style_image_recolor(image, UiColorForeground(), 0);
        lv_obj_set_style_image_recolor_opa(image, LV_OPA_COVER, 0);
        if constexpr (BOARD_DISPLAY_GRAY_LEVELS > 2) {
            lv_obj_set_style_image_opa(image, LV_OPA_50, 0);
        }
    } else {
        auto* icon = SearchFieldCreateContainer(row_);
        lv_obj_set_size(icon, UiSx(24), UiSx(24));
        auto* lens = SearchFieldCreateContainer(icon);
        lv_obj_set_size(lens, UiSx(16), UiSx(16));
        lv_obj_set_style_radius(lens, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(lens, 2, 0);
        lv_obj_set_style_border_color(lens, UiColorForeground(), 0);
        static const lv_point_precise_t handle[] = {{UiSx(14), UiSx(14)}, {UiSx(23), UiSx(23)}};
        SearchFieldAddLine(icon, handle);
    }

    input_ = lv_textarea_create(row_);
    lv_obj_remove_style_all(input_);
    lv_obj_set_size(input_, 0, kHeight - UiSy(12));
    lv_obj_set_flex_grow(input_, 1);
    lv_obj_set_style_text_font(input_, font, 0);
    lv_textarea_set_one_line(input_, true);
    lv_textarea_set_max_length(input_, max_length);
    lv_obj_set_scroll_dir(input_, LV_DIR_HOR);
    lv_textarea_set_placeholder_text(input_, hint);
    lv_textarea_set_text(input_, query);
    ScreenKeyboardPrepareInput(input_);
    HapticAttachClick(input_);
    lv_obj_add_event_cb(input_, open, LV_EVENT_CLICKED, this);

    clear_ = SearchFieldCreateContainer(row_);
    lv_obj_set_size(clear_, UiSx(36), kHeight - UiSy(8));
    lv_obj_add_flag(clear_, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(clear_);
    lv_obj_add_event_cb(clear_, [](lv_event_t* event) {
        static_cast<ScreenSearchField*>(lv_event_get_user_data(event))->Clear();
    }, LV_EVENT_CLICKED, this);
    auto* ring = SearchFieldCreateContainer(clear_);
    lv_obj_set_size(ring, UiSx(24), UiSx(24));
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 1, 0);
    lv_obj_set_style_border_color(ring, UiColorForeground(), 0);
    lv_obj_center(ring);
    static const lv_point_precise_t cross_a[] = {{UiSx(7), UiSx(7)}, {UiSx(17), UiSx(17)}};
    static const lv_point_precise_t cross_b[] = {{UiSx(17), UiSx(7)}, {UiSx(7), UiSx(17)}};
    SearchFieldAddLine(ring, cross_a);
    SearchFieldAddLine(ring, cross_b);
    lv_obj_add_event_cb(input_, [](lv_event_t* event) {
        static_cast<ScreenSearchField*>(lv_event_get_user_data(event))->RefreshClear();
    }, LV_EVENT_VALUE_CHANGED, this);
    RefreshClear();
    return row_;
}

void ScreenSearchField::Open() try {
    if (keyboard_ || (can_edit_ && !can_edit_(true))) {
        return;
    }
    HapticPulseOnFingerDown();
    previous_ = lv_textarea_get_text(input_);
    auto* screen = lv_obj_get_screen(row_);
    keyboard_ = ScreenPinyinInputCreate(screen, input_, [this] { Close(true); });
    if (!keyboard_) {
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
        return;
    }
    if (!lv_obj_add_event_cb(keyboard_, [](lv_event_t* event) {
        auto* field = static_cast<ScreenSearchField*>(lv_event_get_user_data(event));
        if (lv_event_get_target_obj(event) == field->keyboard_) {
            field->keyboard_ = nullptr;
        }
    }, LV_EVENT_DELETE, this)) {
        Cancel();
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
        return;
    }
    ScreenKeyboardBindInput(keyboard_, input_, [this]() { Cancel(); }, row_);
} catch (const std::bad_alloc&) {
    Cancel();
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

void ScreenSearchField::Close(bool apply) {
    if (!keyboard_) {
        return;
    }
    if (!apply) {
        lv_textarea_set_text(input_, previous_.c_str());
    }
    auto* keyboard = keyboard_;
    keyboard_ = nullptr;
    lv_obj_delete(keyboard);
    if (apply && apply_) {
        apply_(lv_textarea_get_text(input_));
    }
}

void ScreenSearchField::Cancel() {
    Close(false);
}

void ScreenSearchField::SetQuery(const char* query) {
    Cancel();
    if (input_ && std::strcmp(lv_textarea_get_text(input_), query) != 0) {
        lv_textarea_set_text(input_, query);
    }
}

void ScreenSearchField::Clear() {
    if (can_edit_ && !can_edit_(false)) {
        return;
    }
    HapticPulseOnFingerDown();
    if (keyboard_) {
        ScreenPinyinInputClear(keyboard_);
    } else {
        lv_textarea_set_text(input_, "");
        if (apply_) {
            apply_("");
        }
    }
}

void ScreenSearchField::RefreshClear() {
    if (lv_textarea_get_text(input_)[0]) {
        lv_obj_clear_flag(clear_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(clear_, LV_OBJ_FLAG_HIDDEN);
    }
}
