#include <algorithm>
#include <cstdint>
#include <cstring>
#include <esp_log.h>
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/drawing/font/font_awesome.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/screen_scrollbar.h"

LV_FONT_DECLARE(font_awesome_30_1);

struct SettingsPagingState {
    int full_height; // 初始视口高度
    int index; // 当前目录批次
    int count; // 已知目录批数
};

static lv_obj_t *s_help = nullptr;
static UiModal s_help_modal;
struct SettingsHelpPages {
    lv_obj_t *body = nullptr; // 固定高度的分页视口
    int stride = 1; // 一页的像素高度
    int count = 1; // 总页数
    int page = 0; // 当前页，从零开始
};
static SettingsHelpPages s_help_pages;

static void SettingsPagingEvent(lv_event_t* event);

static SettingsPagingState* FindSettingsPaging(lv_obj_t* page) {
    if (!page) {
        return nullptr;
    }
    for (uint32_t i = 0; i < lv_obj_get_event_count(page); ++i) {
        auto* event = lv_obj_get_event_dsc(page, i);
        if (lv_event_dsc_get_cb(event) == SettingsPagingEvent) {
            return static_cast<SettingsPagingState*>(lv_event_dsc_get_user_data(event));
        }
    }
    return nullptr;
}

static void UpdateSettingsDrag(lv_obj_t* page, const SettingsPagingState& state) {
    lv_obj_set_flag(page, kTouchUiPagedVerticalDrag,
                    state.count > 0 &&
                        (state.count > 1 || lv_obj_get_scroll_top(page) + lv_obj_get_scroll_bottom(page) > 0));
}

static void CenterSettingsRowText(lv_obj_t* label) {
    const auto* font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
    if (font == &font_awesome_30_1) {
        return;
    }
    lv_font_glyph_dsc_t glyph{};
    const uint32_t letter = std::strcmp(LangCode, "zh-CN") == 0 ? 0x4e2d : 'H';
    if (lv_font_get_glyph_dsc(font, &glyph, letter, 0) && glyph.box_h > 0) {
        const int offset = font->base_line + glyph.ofs_y + (static_cast<int>(glyph.box_h) - font->line_height) / 2;
        if (lv_obj_get_style_translate_y(label, LV_PART_MAIN) != offset) {
            lv_obj_set_style_translate_y(label, offset, 0);
        }
    }
}

static int MeasureSettingsRowTextWidth(lv_obj_t* label) {
    lv_point_t size;
    lv_text_get_size(&size, lv_label_get_text(label), lv_obj_get_style_text_font(label, LV_PART_MAIN),
                     lv_obj_get_style_text_letter_space(label, LV_PART_MAIN),
                     lv_obj_get_style_text_line_space(label, LV_PART_MAIN), LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return size.x;
}

static void LayoutSettingsListRow(lv_event_t* event) {
    auto* row = lv_event_get_current_target_obj(event);
    lv_obj_t* title = nullptr;
    lv_obj_t* detail = nullptr;
    int available = lv_obj_get_content_width(row);
    int visible = 0;
    for (uint32_t i = 0; i < lv_obj_get_child_count(row); ++i) {
        auto* child = lv_obj_get_child(row, i);
        if (lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        ++visible;
        if (lv_obj_check_type(child, &lv_label_class)) {
            if (lv_obj_get_style_flex_grow(child, LV_PART_MAIN) > 0) {
                title = child;
            } else if (title && !detail && lv_obj_get_style_text_font(child, LV_PART_MAIN) != &font_awesome_30_1) {
                detail = child;
            }
        }
    }
    if (title && detail) {
        for (uint32_t i = 0; i < lv_obj_get_child_count(row); ++i) {
            auto* child = lv_obj_get_child(row, i);
            if (child != title && child != detail && !lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) {
                available -= lv_obj_get_width(child);
            }
        }
        available -= (visible - 1) * lv_obj_get_style_pad_column(row, LV_PART_MAIN);
        available = std::max(1, available);
        // 保留标题所需宽度；两侧都较长时沿用原比例，短标题让出空余空间。
        const int title_width = std::min(MeasureSettingsRowTextWidth(title), available * 54 / 100);
        const int detail_max_width = std::max(1, available - title_width);
        if (lv_obj_get_style_max_width(detail, LV_PART_MAIN) != detail_max_width) {
            lv_obj_set_style_max_width(detail, detail_max_width, 0);
        }
    }
    int content_height = 0;
    for (uint32_t i = 0; i < lv_obj_get_child_count(row); ++i) {
        auto* child = lv_obj_get_child(row, i);
        if (lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        content_height = std::max<int>(content_height, lv_obj_get_height(child));
        if (lv_obj_check_type(child, &lv_label_class)) {
            CenterSettingsRowText(child);
        }
    }
    const int inset = lv_obj_get_height(row) - lv_obj_get_content_height(row);
    const int height = std::max<int>(lv_obj_get_style_min_height(row, LV_PART_MAIN), content_height + inset);
    if (lv_obj_get_style_height(row, LV_PART_MAIN) != height) {
        lv_obj_set_height(row, height);
    }
}

static bool TextCrossesEdge(lv_obj_t* object, int edge) {
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) {
        return false;
    }
    if (lv_obj_check_type(object, &lv_label_class)) {
        lv_area_t area;
        lv_obj_get_coords(object, &area);
        const auto* font = lv_obj_get_style_text_font(object, LV_PART_MAIN);
        const int stride = font->line_height + lv_obj_get_style_text_line_space(object, LV_PART_MAIN);
        for (int top = area.y1; top <= area.y2; top += std::max(1, stride)) {
            if (edge > top && edge < top + font->line_height) {
                return true;
            }
        }
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(object); ++i) {
        if (TextCrossesEdge(lv_obj_get_child(object, i), edge)) {
            return true;
        }
    }
    return false;
}

static void SettingsPagingEvent(lv_event_t* event) {
    auto* page = lv_event_get_current_target_obj(event);
    if (lv_event_get_target_obj(event) != page) {
        return;
    }
    auto* state = static_cast<SettingsPagingState*>(lv_event_get_user_data(event));
    if (lv_event_get_code(event) == LV_EVENT_DELETE) {
        lv_free(state);
    } else if (lv_event_get_code(event) == LV_EVENT_LAYOUT_CHANGED) {
        const int full_height = state->full_height;
        if (state->count == 1 && lv_obj_get_scroll_y(page) == 0 && full_height > 0) {
            lv_area_t area;
            lv_obj_get_coords(page, &area);
            for (int inset = 0; inset <= ScreenTextHeight(); ++inset) {
                if (!TextCrossesEdge(page, area.y1 + full_height - inset - 1)) {
                    if (lv_obj_get_style_height(page, LV_PART_MAIN) != full_height - inset) {
                        lv_obj_set_height(page, full_height - inset);
                    }
                    break;
                }
            }
        }
        UpdateSettingsDrag(page, *state);
    }
}

static int LastSettingsScrollStop(lv_obj_t* page) {
    lv_area_t area;
    lv_obj_get_coords(page, &area);
    const int current = lv_obj_get_scroll_y(page);
    const int maximum = current + lv_obj_get_scroll_bottom(page);
    for (int candidate = maximum; candidate >= std::max<int>(0, maximum - lv_area_get_height(&area)); --candidate) {
        const int delta = candidate - current;
        if (!TextCrossesEdge(page, area.y1 + delta) && !TextCrossesEdge(page, area.y2 + delta)) {
            return candidate;
        }
    }
    return 0;
}

static void PageGesture(lv_event_t* event) {
    ScreenHandlePagedGesture(event, [](void* context, int direction) {
        return SettingsScrollPage(static_cast<lv_obj_t*>(context), direction);
    }, lv_event_get_current_target_obj(event));
}

static void DrawSettingsScrollbar(lv_event_t* event) {
    auto* page = lv_event_get_current_target_obj(event);
    if (const auto* paging = FindSettingsPaging(page)) {
        if (paging->count == 0) {
            return;
        }
        if (paging->count > 1) {
            ScreenScrollbarDrawRange(event, paging->index, paging->count - 1, 1,
                                     {UiSx(3), UiSx(2) + 2, UiSy(16)});
            return;
        }
    }
    const int local_maximum = LastSettingsScrollStop(page);
    const int current = std::clamp<int>(lv_obj_get_scroll_y(page), 0, local_maximum);
    ScreenScrollbarDrawRange(event, current, local_maximum, lv_obj_get_height(page) - 2 * UiSy(4),
                             {UiSx(3), UiSx(2) + 2, UiSy(16)});
}

static void LayoutSettingsOptions(lv_event_t* event) {
    auto* grid = lv_event_get_current_target_obj(event);
    const int requested = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    const int count = lv_obj_get_child_count(grid);
    const int available = lv_obj_get_content_width(grid);
    if (available <= 0 || count == 0) {
        return;
    }
    const int options = requested < 0 ? -requested : count;
    int columns = requested > 0 ? requested : (options % 2 ? 3 : 2);
    columns = std::min(columns, options);
    const int gap = lv_obj_get_style_pad_column(grid, LV_PART_MAIN);
    if (requested <= 0) {
        int widest = 0;
        for (int i = 0; i < count; ++i) {
            auto* button = lv_obj_get_child(grid, i);
            if (lv_obj_get_child_count(button) == 0) {
                continue;
            }
            auto* label = lv_obj_get_child(button, 0);
            widest = std::max<int>(widest, ScreenMeasureTextWidth(UiFont(), lv_label_get_text(label)));
        }
        if ((available - gap * (columns - 1)) / columns < widest + 2 * (kScreenOptionPad + kScreenBorderW)) {
            columns = 1;
        }
    }
    const int width = std::max(1, (available - gap * (columns - 1)) / columns);
    for (int i = 0; i < count; ++i) {
        auto* button = lv_obj_get_child(grid, i);
        if (lv_obj_get_style_width(button, LV_PART_MAIN) != width) {
            lv_obj_set_width(button, width);
        }
    }
}

static void LayoutSettingsListGroup(lv_event_t* event) {
    auto* group = lv_event_get_current_target_obj(event);
    const uint32_t count = lv_obj_get_child_count(group);
    for (uint32_t i = 0; i < count; ++i) {
        auto* row = lv_obj_get_child(group, i);
        const int border = i + 1 < count ? 1 : 0;
        if (lv_obj_get_style_border_width(row, LV_PART_MAIN) != border) {
            lv_obj_set_style_border_width(row, border, 0);
        }
    }
}

void SettingsStyleBrightnessButton(lv_obj_t* button) {
    lv_obj_set_size(button, kSettingsBrightnessButtonW, kSettingsBrightnessButtonH);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_radius(button, kScreenOptionRadius, 0);
    lv_obj_set_style_border_width(button, kScreenBorderW, 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(button, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    auto* label = lv_obj_get_child(button, 0);
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_center(label);
}

void SettingsCreateSectionTitle(lv_obj_t* page, const char* text) {
    lv_obj_t* title = lv_label_create(page);
    lv_label_set_text(title, text);
    lv_obj_set_width(title, LV_PCT(100));
    lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(title, UiFont(), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_set_style_pad_left(title, UiSx(8), 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
}

lv_obj_t* SettingsCreateSectionHint(lv_obj_t* page, const char* text) {
    lv_obj_t* hint = lv_label_create(page);
    lv_label_set_text(hint, text);
    lv_obj_set_style_text_font(hint, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(hint, UiColorForeground(), 0);
    lv_obj_set_width(hint, LV_PCT(100));
    lv_obj_set_style_pad_hor(hint, UiSx(8), 0);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
    lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE);
    return hint;
}

lv_obj_t* SettingsCreateSection(lv_obj_t* page, const char* title) {
    auto* section = lv_obj_create(page);
    lv_obj_remove_style_all(section);
    lv_obj_set_size(section, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(section, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(section, UiSy(5), 0);
    lv_obj_clear_flag(section, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    if (title) {
        SettingsCreateSectionTitle(section, title);
    }
    return section;
}

lv_obj_t* SettingsCreateListRow(lv_obj_t* parent, const char* title, const char* value,
                               lv_event_cb_t callback, intptr_t data, bool show_arrow) {
    auto* row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    // 内容高度会使 flex 跨轴对齐退化为顶部对齐；显式行高由布局回调随换行调整。
    lv_obj_set_size(row, lv_pct(100), UiSy(51));
    lv_obj_set_style_min_height(row, UiSy(51), 0);
    lv_obj_set_style_pad_hor(row, UiSx(11), 0);
    lv_obj_set_style_pad_ver(row, UiSy(9), 0);
    lv_obj_set_style_pad_column(row, UiSx(10), 0);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, UiColorForeground(), 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(row, LayoutSettingsListRow, LV_EVENT_LAYOUT_CHANGED, nullptr);
    if (callback) {
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(row);
        lv_obj_add_event_cb(row, callback, LV_EVENT_CLICKED, reinterpret_cast<void*>(data));
    } else {
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
    }
    auto* label = lv_label_create(row);
    lv_label_set_text(label, title);
    lv_obj_set_width(label, 0);
    lv_obj_set_flex_grow(label, 1);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
    if (value && (value[0] || !show_arrow)) {
        auto* detail = lv_label_create(row);
        lv_label_set_text(detail, value);
        lv_label_set_long_mode(detail, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(detail, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_text_font(detail, UiFont(UiFontRole::Caption), 0);
    }
    if (callback && show_arrow) {
        auto* arrow = lv_label_create(row);
        lv_label_set_text(arrow, FONT_AWESOME_ANGLE_RIGHT);
        lv_obj_set_style_text_font(arrow, &font_awesome_30_1, 0);
    }
    return row;
}

void SettingsSetListRowCurrent(lv_obj_t* row, bool current) {
    if (!row) {
        return;
    }
    auto* title = lv_obj_get_child(row, 0);
    auto* value = lv_obj_get_child(row, 1);
    const auto* title_font = UiFont(current ? UiFontRole::Emphasis : UiFontRole::Body);
    if (lv_obj_get_style_text_font(title, LV_PART_MAIN) != title_font) {
        lv_obj_set_style_text_font(title, title_font, 0);
    }
    if (lv_obj_check_type(value, &lv_label_class)) {
        // 字体预览入口保留箭头，其余选项替换原有状态标签。
        if (lv_obj_get_style_text_font(value, LV_PART_MAIN) != &font_awesome_30_1) {
            lv_obj_delete(value);
        }
        value = lv_obj_create(row);
        lv_obj_move_to_index(value, 1);
        lv_obj_remove_style_all(value);
        lv_obj_set_size(value, UiSx(22), UiSx(22));
        lv_obj_set_style_radius(value, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(value, kScreenBorderW, 0);
        lv_obj_set_style_border_color(value, UiColorForeground(), 0);
        lv_obj_clear_flag(value, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
        auto* dot = lv_obj_create(value);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, UiSx(10), UiSx(10));
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_clear_flag(dot, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_center(dot);
    }
    lv_obj_set_flag(value, LV_OBJ_FLAG_HIDDEN, !current);
}

bool SettingsScrollPage(lv_obj_t* page, int direction) {
    if (const auto* paging = FindSettingsPaging(page); paging && paging->count != 1) {
        return false;
    }
    ScreenScrollbarShow(page);
    if (!page || lv_obj_get_scroll_top(page) + lv_obj_get_scroll_bottom(page) <= 0) {
        return false;
    }
    lv_area_t area;
    lv_obj_get_coords(page, &area);
    const int current = lv_obj_get_scroll_y(page);
    const int maximum = LastSettingsScrollStop(page);
    const int step = lv_area_get_height(&area) * 9 / 10;
    int target = std::clamp(current + (direction > 0 ? step : -step), 0, maximum);
    // 控件边框可以露出半行；停靠边界须避开文字行。
    if (target == current) {
        return false;
    }
    const int preferred = target;
    bool found = false;
    for (int distance = 0; distance < lv_area_get_height(&area); ++distance) {
        for (int candidate : {preferred - distance, preferred + distance}) {
            if (candidate < 0 || candidate > maximum || (direction > 0 ? candidate <= current : candidate >= current)) {
                continue;
            }
            const int delta = candidate - current;
            if (!TextCrossesEdge(page, area.y1 + delta) && !TextCrossesEdge(page, area.y2 + delta)) {
                target = candidate;
                found = true;
                break;
            }
        }
        if (found) {
            break;
        }
    }
    if (!found) {
        return false;
    }
    lv_obj_scroll_to_y(page, target, LV_ANIM_OFF);
    lv_obj_invalidate(page);
    return true;
}

void SettingsScrollToListRow(lv_obj_t* viewport, lv_obj_t* row) {
    if (!viewport) {
        return;
    }
    lv_obj_update_layout(viewport);
    lv_obj_scroll_to_y(viewport, 0, LV_ANIM_OFF);
    // 选中项位于首行时保留顶部的分组标题。
    auto* parent = row ? lv_obj_get_parent(row) : nullptr;
    if (!row || (parent && lv_obj_get_child(parent, 0) == row)) {
        return;
    }
    lv_area_t viewport_area;
    lv_area_t area;
    lv_obj_get_content_coords(viewport, &viewport_area);
    lv_obj_get_coords(row, &area);
    const int maximum = std::max<int>(0, lv_obj_get_scroll_bottom(viewport));
    lv_obj_scroll_to_y(viewport, std::clamp<int>(area.y1 - viewport_area.y1, 0, maximum), LV_ANIM_OFF);
}

void SettingsAttachPagedScroll(lv_obj_t* page) {
    ScreenConfigurePagedViewport(page, false);
    lv_obj_add_event_cb(page, PageGesture, LV_EVENT_GESTURE, nullptr);
    lv_obj_add_event_cb(page, DrawSettingsScrollbar, LV_EVENT_DRAW_POST_END, nullptr);
    ScreenScrollbarAttach(page);
    auto* state = static_cast<SettingsPagingState*>(lv_malloc(sizeof(SettingsPagingState)));
    if (!state) {
        ESP_LOGE("Settings", "operation=paging stage=allocate result=no_memory");
        return;
    }
    *state = {lv_obj_get_style_height(page, LV_PART_MAIN), 0, 1};
    if (!lv_obj_add_event_cb(page, SettingsPagingEvent, LV_EVENT_ALL, state)) {
        lv_free(state);
        ESP_LOGE("Settings", "operation=paging stage=events result=no_memory");
    }
}

void SettingsSetPagedRange(lv_obj_t* page, int index, int count) {
    if (auto* state = FindSettingsPaging(page)) {
        state->count = std::max(0, count);
        state->index = state->count > 0 ? std::clamp(index, 0, state->count - 1) : 0;
        if (state->count != 1 && state->full_height > 0) {
            lv_obj_set_height(page, state->full_height);
        }
        UpdateSettingsDrag(page, *state);
        ScreenScrollbarShow(page);
        lv_obj_invalidate(page);
    }
}

lv_obj_t* SettingsCreateOptionGrid(lv_obj_t* parent, int count, int columns) {
    auto* grid = lv_obj_create(parent);
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(grid, UiSx(11), 0);
    lv_obj_set_style_pad_row(grid, UiSx(11), 0);
    lv_obj_clear_flag(grid, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    auto* data = reinterpret_cast<void*>(static_cast<intptr_t>(columns > 0 ? columns : -(count > 0 ? count : 1)));
    lv_obj_add_event_cb(grid, LayoutSettingsOptions, LV_EVENT_SIZE_CHANGED, data);
    lv_obj_add_event_cb(grid, LayoutSettingsOptions, LV_EVENT_CHILD_CHANGED, data);
    return grid;
}

lv_obj_t* SettingsCreateToggle(lv_obj_t* parent, const char* title, lv_event_cb_t callback) {
    auto* row = SettingsCreateListRow(parent, title, "");
    auto* toggle = lv_switch_create(row);
    lv_obj_set_size(toggle, UiSx(49), UiSy(27));
    lv_obj_set_style_bg_color(toggle, UiColorBackground(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(toggle, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(toggle, kScreenBorderW, LV_PART_MAIN);
    lv_obj_set_style_border_color(toggle, UiColorForeground(), LV_PART_MAIN);
    lv_obj_set_style_bg_color(toggle, UiColorBackground(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(toggle, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(toggle, UiColorForeground(), static_cast<lv_style_selector_t>(LV_PART_INDICATOR) | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(toggle, UiColorForeground(), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(toggle, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_bg_color(toggle, UiColorBackground(), static_cast<lv_style_selector_t>(LV_PART_KNOB) | LV_STATE_CHECKED);
    lv_obj_clear_flag(toggle, LV_OBJ_FLAG_SCROLLABLE);
    HapticAttachClick(toggle);
    lv_obj_add_event_cb(toggle, callback, LV_EVENT_VALUE_CHANGED, nullptr);
    return toggle;
}

lv_obj_t* SettingsCreateListGroup(lv_obj_t* page) {
    auto* group = lv_obj_create(page);
    lv_obj_remove_style_all(group);
    lv_obj_set_size(group, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_border_width(group, kScreenBorderW, 0);
    lv_obj_set_style_border_color(group, UiColorForeground(), 0);
    lv_obj_set_style_radius(group, UiSx(14), 0);
    lv_obj_set_style_border_opa(group, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(group, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(group, 0, 0);
    lv_obj_clear_flag(group, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_add_event_cb(group, LayoutSettingsListGroup, LV_EVENT_LAYOUT_CHANGED, nullptr);
    return group;
}

lv_obj_t* SettingsCreateBackButton(lv_obj_t* parent, lv_event_cb_t callback) {
    auto* button = lv_button_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, UiSx(48), UiSy(48));
    lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    HapticAttachClick(button);
    auto* arrow = lv_label_create(button);
    lv_label_set_text(arrow, FONT_AWESOME_ANGLE_LEFT);
    lv_obj_set_style_text_font(arrow, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(arrow, UiColorForeground(), 0);
    lv_obj_clear_flag(arrow, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(arrow);
    if (callback) {
        lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, nullptr);
    }
    return button;
}

static lv_obj_t *SettingsHelpContainer(lv_obj_t *parent) {
    auto *object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_set_width(object, LV_PCT(100));
    lv_obj_set_height(object, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(object, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(object, UiSy(8), 0);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    return object;
}

static lv_obj_t *SettingsHelpText(lv_obj_t *parent, const char *text, bool centered = false) {
    auto *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_style_text_align(label, centered ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    return label;
}

void SettingsCreateHelpHeading(lv_obj_t* parent, const char* title) {
    auto* heading = SettingsHelpText(parent, title);
    lv_obj_set_style_text_font(heading, UiFont(UiFontRole::Emphasis), 0);
    lv_obj_set_style_pad_top(heading, UiSy(12), 0);
}

void SettingsCreateHelpItem(lv_obj_t* parent, const char* title, const char* body) {
    auto* item = SettingsHelpContainer(parent);
    lv_obj_set_style_pad_ver(item, UiSy(10), 0);
    lv_obj_set_style_border_width(item, UiSx(1), 0);
    lv_obj_set_style_border_side(item, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(item, UiColorForeground(), 0);
    lv_obj_set_style_border_opa(item, LV_OPA_COVER, 0);
    auto* name = SettingsHelpText(item, title);
    lv_obj_set_style_text_font(name, UiFont(UiFontRole::CaptionEmphasis), 0);
    auto* description = SettingsHelpText(item, body);
    lv_obj_set_style_text_font(description, UiFont(UiFontRole::Caption), 0);
}

static void CloseSettingsHelp(void *) {
    if (s_help) {
        lv_obj_delete(lv_obj_get_parent(s_help));
    }
}

static bool ChangeSettingsHelpPage(void*, int direction) {
    if (direction < 0 && s_help_pages.page == 0) {
        return false;
    }
    ScreenScrollbarShow(s_help_pages.body);
    s_help_pages.page = std::clamp(s_help_pages.page + direction, 0, s_help_pages.count - 1);
    lv_obj_scroll_to_y(s_help_pages.body, s_help_pages.page * s_help_pages.stride, LV_ANIM_OFF);
    lv_obj_invalidate(s_help_pages.body);
    return true;
}

static void SettingsHelpPageGesture(lv_event_t *event) {
    ScreenHandlePagedGesture(event, [](void* context, int direction) {
        ChangeSettingsHelpPage(context, direction);
        return true;
    }, nullptr);
}

static void DrawSettingsHelpScrollbar(lv_event_t *event) {
    ScreenScrollbarDrawRange(event, s_help_pages.page, s_help_pages.count - 1, 1, {UiSx(5), 1, UiSy(12)});
}

static void FillSettingsHelpPage(lv_obj_t *content, uint32_t first, uint32_t end, int used) {
    if (end - first <= 1) {
        return;
    }
    const int space = s_help_pages.stride - used;
    for (uint32_t index = first + 1; index < end; ++index) {
        auto *item = lv_obj_get_child(content, index);
        lv_obj_set_y(item, lv_obj_get_style_y(item, LV_PART_MAIN) + space * (index - first) / (end - first - 1));
    }
}

static void PaginateSettingsHelp(lv_obj_t *content) {
    lv_obj_update_layout(s_help);
    s_help_pages.stride = std::max<int>(1, lv_obj_get_content_height(s_help_pages.body));
    lv_obj_set_layout(content, LV_LAYOUT_NONE);
    int y = 0;
    int page_top = 0;
    uint32_t first = 0;
    for (uint32_t index = 0; index < lv_obj_get_child_count(content); ++index) {
        auto *item = lv_obj_get_child(content, index);
        const int height = lv_obj_get_height(item);
        int required = height;
        if ((index == 0 || lv_obj_get_style_text_font(item, LV_PART_MAIN) == UiFont(UiFontRole::Emphasis)) &&
            index + 1 < lv_obj_get_child_count(content)) {
            required += UiSy(8) + lv_obj_get_height(lv_obj_get_child(content, index + 1));
        }
        if (index > first && y - page_top + required > s_help_pages.stride) {
            FillSettingsHelpPage(content, first, index, y - page_top - UiSy(8));
            page_top += s_help_pages.stride;
            first = index;
            y = page_top;
        }
        lv_obj_set_pos(item, 0, y);
        y += height + UiSy(8);
    }
    s_help_pages.count = std::max<int>(1, (y - UiSy(8) + s_help_pages.stride - 1) / s_help_pages.stride);
    lv_obj_set_height(content, s_help_pages.count * s_help_pages.stride);
    lv_obj_update_layout(s_help);
    ChangeSettingsHelpPage(nullptr, 0);
}

static void BuildBookFontHelp(lv_obj_t *content) {
    struct Step {
        const char *title; // 步骤标题
        const char *body; // 操作说明
    };
    SettingsHelpText(content, LangString_BOOK_FONT_HELP_INTRO);
    const Step groups[][4] = {
        {{LangString_BOOK_FONT_HELP_USB_1_TITLE, LangString_BOOK_FONT_HELP_USB_1},
         {LangString_BOOK_FONT_HELP_USB_2_TITLE, LangString_BOOK_FONT_HELP_USB_2},
         {LangString_BOOK_FONT_HELP_USB_3_TITLE, LangString_BOOK_FONT_HELP_USB_3},
         {LangString_BOOK_FONT_HELP_USB_4_TITLE, LangString_BOOK_FONT_HELP_USB_4}},
        {{LangString_BOOK_FONT_HELP_AP_1_TITLE, LangString_BOOK_FONT_HELP_AP_1},
         {LangString_BOOK_FONT_HELP_AP_2_TITLE, LangString_BOOK_FONT_HELP_AP_2},
         {LangString_BOOK_FONT_HELP_AP_3_TITLE, LangString_BOOK_FONT_HELP_AP_3},
         {LangString_BOOK_FONT_HELP_AP_4_TITLE, LangString_BOOK_FONT_HELP_AP_4}},
    };
    const char *headings[] = {LangString_BOOK_FONT_HELP_USB, LangString_BOOK_FONT_HELP_AP};
    for (size_t group = 0; group < sizeof(headings) / sizeof(headings[0]); ++group) {
        SettingsCreateHelpHeading(content, headings[group]);
        for (const auto &step : groups[group]) {
            SettingsCreateHelpItem(content, step.title, step.body);
        }
    }
}

void SettingsShowBookFontHelp(lv_obj_t *owner) {
    SettingsShowFunctionHelp(owner, LangString_BOOK_FONT_HELP_TITLE, BuildBookFontHelp);
}

void SettingsShowFunctionHelp(lv_obj_t *owner, const char *title, void (*build_content)(lv_obj_t *)) {
    if (s_help) {
        return;
    }
    auto *mask = lv_obj_create(owner);
    lv_obj_remove_style_all(mask);
    lv_obj_set_size(mask, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(mask, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(mask, LV_OPA_COVER, 0);
    lv_obj_clear_flag(mask, LV_OBJ_FLAG_SCROLLABLE);
    s_help = lv_obj_create(mask);
    lv_obj_remove_style_all(s_help);
    lv_obj_set_size(s_help, LV_PCT(94), LV_PCT(92));
    lv_obj_center(s_help);
    lv_obj_set_flex_flow(s_help, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_border_width(s_help, UiSx(1), 0);
    lv_obj_set_style_border_color(s_help, UiColorForeground(), 0);
    lv_obj_set_style_border_opa(s_help, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_help, UiSx(8), 0);
    lv_obj_set_style_pad_all(s_help, UiSx(16), 0);
    lv_obj_set_style_pad_row(s_help, UiSy(12), 0);
    lv_obj_set_style_bg_color(s_help, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(s_help, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_help, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_help, [](lv_event_t *) {
        s_help = nullptr;
        s_help_pages = {};
    }, LV_EVENT_DELETE, nullptr);
    s_help_modal.Bind(mask, CloseSettingsHelp, nullptr, UiModalPolicy::Dismissible, nullptr, ChangeSettingsHelpPage);
    auto *head = SettingsHelpContainer(s_help);
    lv_obj_set_height(head, UiSy(44));
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    auto *heading = SettingsHelpText(head, title);
    lv_obj_set_width(heading, 0);
    lv_obj_set_flex_grow(heading, 1);
    lv_obj_set_style_text_font(heading, UiFont(UiFontRole::Emphasis), 0);
    auto *close = ScreenCreateSelectableOption(
        head, "×", [](lv_event_t *) { CloseSettingsHelp(nullptr); }, 0);
    lv_obj_set_style_min_height(close, 0, 0);
    lv_obj_set_size(close, kSettingsRoundButtonSize, kSettingsRoundButtonSize);
    lv_obj_set_style_pad_all(close, 0, 0);
    lv_obj_set_style_radius(close, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_ext_click_area(close, UiSx(6));
    auto *body = SettingsHelpContainer(s_help);
    lv_obj_set_height(body, 0);
    lv_obj_set_flex_grow(body, 1);
    ScreenConfigurePagedViewport(body, true);
    lv_obj_set_style_pad_right(body, UiSx(12), 0);
    lv_obj_add_event_cb(body, SettingsHelpPageGesture, LV_EVENT_GESTURE, nullptr);
    lv_obj_add_event_cb(body, DrawSettingsHelpScrollbar, LV_EVENT_DRAW_POST_END, nullptr);
    ScreenScrollbarAttach(body);
    s_help_pages.body = body;
    auto *content = SettingsHelpContainer(body);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_CLICKABLE);
    build_content(content);
    PaginateSettingsHelp(content);
}
