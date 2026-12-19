#include <algorithm>
#include "assets/lang_config.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/application_ui.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/rendering/home_icon_source.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/drawing/ui_theme.h"

static void DisableFooterScroll(lv_obj_t* obj) {
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(obj, LV_DIR_NONE);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
}

static void FitFixedOption(lv_event_t* event) {
    auto* button = lv_event_get_current_target_obj(event);
    if (lv_obj_get_style_height(button, LV_PART_MAIN) != LV_SIZE_CONTENT) {
        ScreenFitButtonLabelOnSize(event);
    }
}

static void LayoutOptionGrid(lv_event_t* event) {
    auto* grid = lv_event_get_current_target_obj(event);
    const int width = ScreenContentSize(grid).width;
    if (width <= 0) {
        return;
    }
    const auto* font = UiFont();
    const int minimum_width = 3 * ScreenTextHeight(font) + 2 * (kScreenOptionPad + kScreenBorderW);
    const int gap = lv_obj_get_style_pad_column(grid, LV_PART_MAIN);
    const int maximum_columns = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    const int columns = UiLayoutCount(width, minimum_width, gap, maximum_columns);
    const int button_width = std::max(1, (width - (columns - 1) * gap) / columns);
    for (uint32_t i = 0; i < lv_obj_get_child_count(grid); ++i) {
        auto* button = lv_obj_get_child(grid, i);
        if (lv_obj_get_style_width(button, LV_PART_MAIN) != button_width) {
            lv_obj_set_width(button, button_width);
        }
    }
}

void ScreenStyleProgressSlider(lv_obj_t* slider) {
    lv_obj_set_height(slider, kScreenProgressSliderH);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, UiColorBackground(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(slider, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(slider, UiColorForeground(), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, UiColorForeground(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, UiColorBackground(), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_border_width(slider, 2, LV_PART_KNOB);
    lv_obj_set_style_border_color(slider, UiColorForeground(), LV_PART_KNOB);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, std::max<int>(0, (kScreenProgressKnobSize - kScreenProgressSliderH) / 2), LV_PART_KNOB);
}

lv_obj_t* ScreenCreateOptionGrid(lv_obj_t* parent, int maximum_columns) {
    auto* grid = lv_obj_create(parent);
    lv_obj_remove_style_all(grid);
    lv_obj_set_width(grid, lv_pct(100));
    lv_obj_set_height(grid, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(grid, kScreenOptionGap, 0);
    lv_obj_set_style_pad_row(grid, kScreenOptionGap, 0);
    lv_obj_clear_flag(grid, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    auto* columns = reinterpret_cast<void*>(static_cast<intptr_t>(std::max(1, maximum_columns)));
    lv_obj_add_event_cb(grid, LayoutOptionGrid, LV_EVENT_SIZE_CHANGED, columns);
    lv_obj_add_event_cb(grid, LayoutOptionGrid, LV_EVENT_CHILD_CHANGED, columns);
    return grid;
}

void ScreenStyleOutlineButton(lv_obj_t* button) {
    lv_obj_set_style_bg_color(button, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_border_width(button, kScreenBorderW, 0);
    lv_obj_set_style_radius(button, kScreenOptionRadius, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
}

void ScreenStyleOutlineInputContainer(lv_obj_t* container) {
    lv_obj_set_flex_flow(container, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(container, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_color(container, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(container, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(container, UiColorForeground(), 0);
    lv_obj_set_style_border_width(container, kScreenBorderW, 0);
    lv_obj_set_style_radius(container, UiSx(6), 0);
    lv_obj_set_style_pad_hor(container, UiSx(10), 0);
    lv_obj_clear_flag(container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(container, LV_DIR_NONE);
}

lv_obj_t* ScreenCreateOutlineButton(lv_obj_t* parent, const char* title, lv_coord_t width, lv_coord_t height,
                                    lv_event_cb_t callback, intptr_t user_data, lv_coord_t horizontal_padding,
                                    bool fit_label) {
    auto* button = lv_button_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_min_height(button, 0, 0);
    lv_obj_set_style_pad_hor(button, horizontal_padding, 0);
    lv_obj_set_style_pad_ver(button, 0, 0);
    ScreenStyleOutlineButton(button);
    lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    HapticAttachClick(button);
    if (callback != nullptr) {
        lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, reinterpret_cast<void*>(user_data));
    }
    if (title == nullptr) {
        return button;
    }

    auto* label = lv_label_create(button);
    lv_label_set_text(label, title);
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(label);
    if (fit_label) {
        lv_obj_add_event_cb(button, ScreenFitButtonLabelOnSize, LV_EVENT_SIZE_CHANGED, label);
    }
    return button;
}

lv_obj_t* ScreenCreateFooterTextAction(lv_obj_t* parent, const char* text, lv_coord_t height,
                                       const lv_font_t* font, lv_event_cb_t callback, lv_coord_t padding) {
    auto* button = lv_obj_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, LV_SIZE_CONTENT, height);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(button, padding, 0);
    lv_obj_set_flex_flow(button, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(button, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableFooterScroll(button);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, nullptr);

    auto* underline = lv_obj_create(button);
    lv_obj_remove_style_all(underline);
    lv_obj_set_size(underline, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_border_side(underline, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(underline, 2, 0);
    lv_obj_set_style_border_color(underline, UiColorForeground(), 0);
    lv_obj_set_style_pad_bottom(underline, 2, 0);
    lv_obj_set_style_pad_hor(underline, kScreenFooterUnderlinePad, 0);
    lv_obj_set_style_bg_opa(underline, LV_OPA_TRANSP, 0);
    DisableFooterScroll(underline);
    lv_obj_clear_flag(underline, LV_OBJ_FLAG_CLICKABLE);

    auto* label = lv_label_create(underline);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return button;
}

ScreenSyncFooter ScreenCreateSyncFooter(lv_obj_t* list_frame, const char* refresh_text, lv_event_cb_t on_refresh) {
    static constexpr lv_coord_t kFooterPadTop = UiSy(2);
    static constexpr lv_coord_t kFooterPadBottom = UiSy(4);
    static constexpr lv_coord_t kFooterPadRow = UiSy(2);
    constexpr lv_coord_t divider_width = 2;
    const auto* font = UiFont(UiFontRole::Caption);
    const int height = divider_width + kFooterPadTop + kFooterPadBottom + ScreenTextHeight(font) +
                       kFooterPadRow + kScreenSyncButtonHeight;
    lv_obj_t* footer = lv_obj_create(list_frame);
    lv_obj_remove_style_all(footer);
    lv_obj_set_width(footer, lv_pct(100));
    lv_obj_set_height(footer, height);
    lv_obj_set_style_bg_opa(footer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_side(footer, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(footer, divider_width, 0);
    lv_obj_set_style_border_color(footer, UiColorForeground(), 0);
    lv_obj_set_style_pad_top(footer, kFooterPadTop, 0);
    lv_obj_set_style_pad_bottom(footer, kFooterPadBottom, 0);
    lv_obj_set_style_pad_row(footer, kFooterPadRow, 0);
    lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_COLUMN);
    // 主轴靠底：页码+刷新整体下移，间距收紧
    lv_obj_set_flex_align(footer, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    DisableFooterScroll(footer);
    lv_obj_clear_flag(footer, LV_OBJ_FLAG_CLICKABLE);

    // 框内：页码在上，下划线「刷新」在下（与项目其他底栏文字操作一致）
    auto* page_label = lv_label_create(footer);
    lv_label_set_text(page_label, "");
    lv_obj_set_width(page_label, lv_pct(100));
    lv_obj_set_style_text_align(page_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(page_label, font, 0);
    lv_obj_set_style_text_color(page_label, UiColorForeground(), 0);
    lv_obj_clear_flag(page_label, LV_OBJ_FLAG_CLICKABLE);
    DisableFooterScroll(page_label);

    lv_obj_t* sync_btn =
        ScreenCreateFooterTextAction(footer, refresh_text, kScreenSyncButtonHeight, font, on_refresh);
    return {footer, page_label, sync_btn};
}

void ScreenAddFooterActionDot(lv_obj_t* parent) {
    auto* dot = lv_obj_create(parent);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, kScreenFooterDotSize, kScreenFooterDotSize);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    DisableFooterScroll(dot);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
}

void ScreenAddVerticalMenuDots(lv_obj_t* button) {
    for (int i = 0; i < 3; ++i) {
        auto* dot = lv_obj_create(button);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 4, 4);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_align(dot, LV_ALIGN_CENTER, 0, (i - 1) * 9);
        lv_obj_remove_flag(dot, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    }
}

UiSize ScreenFileIconSize(lv_coord_t text_height, lv_coord_t available_height) {
    constexpr lv_coord_t edge = 90;
    constexpr lv_coord_t outline = 71;  // 文件夹图标扣除透明留白后的高度
    const lv_coord_t height = std::min(text_height, available_height * outline / edge);
    return {(height * edge + outline - 1) / outline, height};
}

static void AddFolderIcon(lv_obj_t* row, lv_coord_t edge) {
    auto* icon = lv_image_create(row);
    lv_image_set_src(icon, HomeIconSource(UiGetAppInfo(UiAppId::Files).icon_path));
    lv_obj_set_size(icon, edge, edge);
    lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CONTAIN);
    lv_image_set_antialias(icon, true);
    lv_obj_set_style_image_recolor(icon, UiColorForeground(), 0);
    lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
    lv_obj_clear_flag(icon, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
}

static void AddFileIcon(lv_obj_t* row, lv_coord_t height, lv_coord_t slot_width) {
    const auto scale = [height](lv_coord_t pixels) { return pixels * height / 18; };
    const lv_coord_t width = std::max<lv_coord_t>(1, scale(22));
    const lv_coord_t stroke = std::max<lv_coord_t>(1, scale(2));
    const lv_coord_t margin = slot_width - width;
    auto* icon = lv_obj_create(row);
    lv_obj_remove_style_all(icon);
    lv_obj_set_size(icon, width, height);
    lv_obj_set_style_margin_left(icon, margin / 2, 0);
    lv_obj_set_style_margin_right(icon, margin - margin / 2, 0);
    lv_obj_set_style_border_width(icon, stroke, 0);
    lv_obj_set_style_border_color(icon, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(icon, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(icon, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    for (int i = 0; i < 2; ++i) {
        auto* line = lv_obj_create(icon);
        lv_obj_remove_style_all(line);
        lv_obj_set_size(line, std::max<lv_coord_t>(1, scale(12)), stroke);
        lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        lv_obj_align(line, LV_ALIGN_LEFT_MID, scale(4), scale(i == 0 ? -3 : 2));
        lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
    }
}

void ScreenAddFileIcon(lv_obj_t* row, bool directory, UiSize size) {
    if (directory) {
        AddFolderIcon(row, size.width);
    } else {
        AddFileIcon(row, size.height, size.width);
    }
}

lv_obj_t* ScreenCreateSelectionCheckbox(lv_obj_t* parent, lv_coord_t size, const lv_font_t* font,
                                        bool selected) {
    auto* checkbox = lv_obj_create(parent);
    lv_obj_remove_style_all(checkbox);
    lv_obj_set_size(checkbox, size, size);
    ScreenStyleOutlineButton(checkbox);
    lv_obj_set_style_radius(checkbox, 4, 0);
    lv_obj_clear_flag(checkbox, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_scroll_dir(checkbox, LV_DIR_NONE);
    ScreenSetSelectionCheckMark(checkbox, font, selected);
    return checkbox;
}

void ScreenSetSelectionCheckMark(lv_obj_t* checkbox, const lv_font_t* font, bool selected) {
    const bool checked = lv_obj_get_child_count(checkbox) != 0;
    if (checked == selected) {
        return;
    }
    if (!selected) {
        lv_obj_clean(checkbox);
        return;
    }
    auto* mark = lv_label_create(checkbox);
    lv_label_set_text(mark, "√");
    lv_obj_set_style_text_font(mark, font, 0);
    lv_obj_set_style_text_color(mark, UiColorForeground(), 0);
    lv_obj_center(mark);
    lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE);
}

void ScreenStyleSelectable(lv_obj_t* btn, lv_obj_t* lbl, bool selected) {
    ScreenStyleOutlineButton(btn);
    lv_obj_set_style_bg_color(btn, selected ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    if (lbl != nullptr) {
        lv_obj_set_style_text_color(lbl, selected ? UiColorBackground() : UiColorForeground(), 0);
        const UiFontRole roles[][2] = {
            {UiFontRole::Body, UiFontRole::Emphasis},
            {UiFontRole::Title, UiFontRole::TitleEmphasis},
            {UiFontRole::Large, UiFontRole::LargeEmphasis},
            {UiFontRole::Caption, UiFontRole::CaptionEmphasis},
        };
        const auto* font = lv_obj_get_style_text_font(lbl, LV_PART_MAIN);
        for (const auto& pair : roles) {
            if (font == UiFont(pair[0]) || font == UiFont(pair[1])) {
                const auto* selected_font = UiFont(pair[selected ? 1 : 0]);
                if (font != selected_font) {
                    lv_obj_set_style_text_font(lbl, selected_font, 0);
                }
                break;
            }
        }
    }
}

lv_obj_t* ScreenCreateSelectableOption(lv_obj_t* parent, const char* title, lv_event_cb_t cb, intptr_t user_data) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_width(btn, lv_pct(100));
    const auto* font = UiFont();
    const int minimum = ScreenTextHeight(font) + 2 * (kScreenOptionPad + kScreenBorderW);
    lv_obj_set_style_pad_all(btn, kScreenOptionPad, 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(user_data));
    lv_obj_t* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, UiFont(), 0);
    ScreenLayoutTextButton(btn, lbl, std::max<int>(minimum, kScreenOptionH));
    lv_obj_add_event_cb(btn, FitFixedOption, LV_EVENT_SIZE_CHANGED, lbl);

    ScreenStyleSelectable(btn, lbl, false);
    return btn;
}

lv_obj_t* ScreenCreateMultiSelectBar(lv_obj_t* parent, const lv_font_t* font, lv_event_cb_t on_cancel,
                                    lv_event_cb_t on_select_all, lv_event_cb_t on_remove) {
    lv_obj_t* bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_width(bar, lv_pct(100));
    lv_obj_set_height(bar, kScreenListFooterH);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 10, 0);
    lv_obj_align(bar, LV_ALIGN_CENTER, 0, 0);
    DisableFooterScroll(bar);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_HIDDEN);

    ScreenCreateFooterTextAction(bar, LangString_COMMON_CANCEL, kScreenListFooterH, font, on_cancel);
    ScreenAddFooterActionDot(bar);
    ScreenCreateFooterTextAction(bar, LangString_COMMON_SELECT_ALL, kScreenListFooterH, font, on_select_all);
    ScreenAddFooterActionDot(bar);
    ScreenCreateFooterTextAction(bar, LangString_COMMON_REMOVE, kScreenListFooterH, font, on_remove);

    return bar;
}
