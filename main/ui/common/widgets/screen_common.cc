#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#include <esp_log.h>
#include <font_awesome.h>
#include "src/misc/cache/instance/lv_image_cache.h"
#include "src/misc/lv_text_private.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/reading_assets.h"
#include "ui/common/runtime/modal.h"
#include "assets/lang_cellular.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/board/board.h"
#include "business/network/network_settings.h"
#include "config.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/screen_common_priv.h"
#include "ui/common/widgets/screen_frontlight.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/display_orient.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"

LV_FONT_DECLARE(font_awesome_30_1);

// I1 无真灰阶：弹窗外遮罩用大颗粒网点（16x16 平铺，3x3 黑块）。
static constexpr int kDotBackdropW = 16;
static constexpr int kDotBackdropH = 16;
static constexpr int kDotSize = 3;
static constexpr int kDotPitch = 8;
static constexpr lv_coord_t kStatusRuleH = 2;
static uint8_t s_dot_backdrop_l8[kDotBackdropW * kDotBackdropH];
static lv_image_dsc_t s_dot_backdrop_img;
static bool s_dot_backdrop_ready = false;

struct ScreenDialogState {
    lv_obj_t* mask = nullptr;
    std::unique_ptr<ScreenDialogAction[]> actions;
};

static lv_obj_t* s_choice_dialog = nullptr;
static UiModal s_choice_modal;

static void ScreenDialogDeleted(lv_event_t* event) {
    auto* state = static_cast<ScreenDialogState*>(lv_event_get_user_data(event));
    if (s_choice_dialog == state->mask) {
        s_choice_dialog = nullptr;
    }
    delete state;
}

static void ScreenDialogActionClicked(lv_event_t* event) {
    auto* action = static_cast<ScreenDialogAction*>(lv_event_get_user_data(event));
    auto run = std::move(action->run);
    ScreenDismissChoiceDialog();
    if (run) {
        try {
            run();
        } catch (const std::bad_alloc&) {
            ESP_LOGE("ScreenDialog", "operation=action result=no_memory");
            ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
        }
    }
}

static const lv_image_dsc_t* DotBackdropImg() {
    if (!s_dot_backdrop_ready) {
        lv_image_cache_drop(&s_dot_backdrop_img);
        for (int i = 0; i < kDotBackdropW * kDotBackdropH; ++i) {
            s_dot_backdrop_l8[i] = 0xFF;
        }
        for (int gy = 0; gy < kDotBackdropH; gy += kDotPitch) {
            const int x0 = ((gy / kDotPitch) & 1) ? (kDotPitch / 2) : 2;
            for (int gx = x0; gx < kDotBackdropW; gx += kDotPitch) {
                for (int dy = 0; dy < kDotSize; ++dy) {
                    for (int dx = 0; dx < kDotSize; ++dx) {
                        const int x = (gx + dx) % kDotBackdropW;
                        const int y = (gy + 2 + dy) % kDotBackdropH;
                        s_dot_backdrop_l8[y * kDotBackdropW + x] = 0x00;
                    }
                }
            }
        }
        s_dot_backdrop_img.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_dot_backdrop_img.header.cf = LV_COLOR_FORMAT_L8;
        s_dot_backdrop_img.header.flags = 0;
        s_dot_backdrop_img.header.w = kDotBackdropW;
        s_dot_backdrop_img.header.h = kDotBackdropH;
        s_dot_backdrop_img.header.stride = kDotBackdropW;
        s_dot_backdrop_img.data_size = sizeof(s_dot_backdrop_l8);
        s_dot_backdrop_img.data = s_dot_backdrop_l8;
        s_dot_backdrop_ready = true;
    }
    return &s_dot_backdrop_img;
}

static void ScreenStatusFitText(lv_event_t* event) {
    auto* right_icons = static_cast<lv_obj_t*>(lv_event_get_target(event));
    auto* overlay = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
    const int reserve = std::max<int>(kStatusIconSlotW, lv_obj_get_width(right_icons)) + kStatusPadH + UiSx(4);
    const int width = lv_obj_get_width(lv_obj_get_parent(right_icons)) - reserve;
    for (uint32_t i = 0; i < lv_obj_get_child_count(overlay); ++i) {
        auto* label = lv_obj_get_child(overlay, i);
        const int left = lv_obj_get_style_align(label, LV_PART_MAIN) == LV_ALIGN_LEFT_MID ? UiSx(15) : reserve;
        lv_obj_set_width(label, std::max(1, width - left));
    }
}

static int ScreenStatusIconScale(int text_height, int icon_height) {
    return (text_height * LV_SCALE_NONE + icon_height / 2) / icon_height;
}

static void ScreenStatusFitIcon(lv_event_t* event) {
    auto* label = static_cast<lv_obj_t*>(lv_event_get_current_target(event));
    const auto* size = static_cast<const lv_point_t*>(lv_event_get_param(event));
    const auto* font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
    const auto* text_font = UiFont();
    lv_font_glyph_dsc_t reference{};
    int target_height = text_font->line_height;
    if (lv_font_get_glyph_dsc(text_font, &reference, '0', 0) && reference.box_h > 0) {
        target_height = reference.box_h;
    }
    const char* text = lv_label_get_text(label);
    uint32_t index = 0;
    const uint32_t letter = lv_text_encoded_next(text, &index);
    lv_font_glyph_dsc_t glyph{};
    int scale = LV_SCALE_NONE;
    int width = 0;
    int offset_x = 0;
    int offset_y = 0;
    if (letter != 0 && lv_font_get_glyph_dsc(font, &glyph, letter, 0) && glyph.box_h > 0) {
        const int top = font->line_height - font->base_line - glyph.ofs_y - glyph.box_h;
        scale = ScreenStatusIconScale(target_height, glyph.box_h);
        const auto scaled = [scale](int pixels) {
            return (pixels * scale + LV_SCALE_NONE / 2) / LV_SCALE_NONE;
        };
        width = scaled(glyph.box_w);
        offset_x = -scaled(glyph.ofs_x);
        offset_y = (font->line_height - target_height - kStatusRuleH) / 2 - scaled(top) + kStatusContentNudgeY;
        if (label == lv_event_get_user_data(event)) {
            // 右侧网络图标保留原点击区，减半图标留白和空静音标签两侧的间距。
            const int inset = std::max<int>(0, (kStatusIconSlotW - width) / 2);
            offset_x += std::min<int>(inset, (inset + 1) / 2 + kStatusIconGap);
        }
    }
    // 原生字形完整绘制后再缩放，只有弹性布局使用缩放后的可见宽度。
    const int margin = width - size->x;
    if (lv_obj_get_style_margin_right(label, LV_PART_MAIN) != margin) {
        lv_obj_set_style_margin_right(label, margin, 0);
    }
    if (lv_obj_get_style_transform_scale_x(label, LV_PART_MAIN) != scale ||
        lv_obj_get_style_transform_scale_y(label, LV_PART_MAIN) != scale) {
        lv_obj_set_style_transform_scale(label, scale, 0);
    }
    if (lv_obj_get_style_translate_x(label, LV_PART_MAIN) != offset_x) {
        lv_obj_set_style_translate_x(label, offset_x, 0);
    }
    if (lv_obj_get_style_translate_y(label, LV_PART_MAIN) != offset_y) {
        lv_obj_set_style_translate_y(label, offset_y, 0);
    }
}

static lv_obj_t* CreateHeader(lv_obj_t* parent, lv_coord_t width, lv_coord_t height) {
    auto* header = lv_obj_create(parent);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, width, height);
    lv_obj_clear_flag(header, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    return header;
}

lv_obj_t* ScreenCreateListHeader(lv_obj_t* body, lv_coord_t width, lv_flex_align_t align) {
    auto* header = CreateHeader(body, width, kScreenListHeaderH);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, align, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return header;
}

lv_obj_t* ScreenCreatePageHeader(lv_obj_t* parent, lv_coord_t top) {
    auto* header = CreateHeader(parent, lv_pct(100), kScreenListHeaderH);
    lv_obj_set_y(header, top);
    return header;
}

lv_obj_t* ScreenCreatePageTitle(lv_obj_t* header, const char* text, lv_coord_t side) {
    const auto* font = ScreenListTitleFont();
    auto* title = lv_label_create(header);
    lv_obj_set_style_text_font(title, font, 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_size(title, LV_HOR_RES - 2 * side, font->line_height);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_label_set_text(title, text);
    lv_obj_center(title);
    return title;
}

lv_obj_t* ScreenCreateBackButton(lv_obj_t* parent, lv_event_cb_t callback) {
    auto* button = lv_button_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, kScreenBackButtonWidth, kScreenListHeaderH);
    lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    HapticAttachClick(button);
    if (UiThemeIsReading()) {
        lv_obj_align(ReadingImage(button, kReadingBack), LV_ALIGN_LEFT_MID, 0, 0);
    } else {
        auto* arrow = lv_label_create(button);
        lv_label_set_text(arrow, FONT_AWESOME_ANGLE_LEFT);
        lv_obj_set_style_text_font(arrow, &font_awesome_30_1, 0);
        lv_obj_set_style_text_color(arrow, UiColorForeground(), 0);
        lv_obj_clear_flag(arrow, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_center(arrow);
    }
    if (callback) {
        lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, nullptr);
    }
    return button;
}

lv_coord_t ScreenStatusBarHeight() {
    const lv_font_t* font = UiFont();
    return (font != nullptr ? font->line_height : 30) + kStatusPadV * 2;
}

EpdStatusBar ScreenCreateStatusBar(lv_obj_t* scr, bool left_clock) {
    EpdStatusBar out;

    const lv_font_t* ui_font = UiFont();
    lv_font_glyph_dsc_t digit{};
    const bool has_digit = lv_font_get_glyph_dsc(ui_font, &digit, '0', 0) && digit.box_h > 0;
    const int text_height = has_digit ? digit.box_h : ui_font->line_height;
    out.height = ScreenStatusBarHeight();
    const lv_coord_t status_line_h = out.height - kStatusPadV * 2;

    out.bar = lv_obj_create(scr);
    lv_obj_set_size(out.bar, LV_HOR_RES, out.height);
    lv_obj_set_style_radius(out.bar, 0, 0);
    lv_obj_set_style_bg_opa(out.bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(out.bar, 0, 0);
    lv_obj_set_style_pad_all(out.bar, 0, 0);
    lv_obj_set_style_pad_top(out.bar, kStatusPadV, 0);
    lv_obj_set_style_pad_bottom(out.bar, kStatusPadV, 0);
    lv_obj_set_style_pad_left(out.bar, kStatusPadH, 0);
    lv_obj_set_style_pad_right(out.bar, kStatusPadH, 0);
    lv_obj_set_flex_flow(out.bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(out.bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollbar_mode(out.bar, LV_SCROLLBAR_MODE_OFF);
    lv_obj_align(out.bar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_clear_flag(out.bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(out.bar, LV_OBJ_FLAG_SCROLLABLE);

    if (!left_clock) {
        // 底边横线挂 bar 下（FLOATING 不进 flex）；藏 bar 时一并隐藏。左右让出 pad。
        lv_obj_t* rule = lv_obj_create(out.bar);
        lv_obj_remove_style_all(rule);
        lv_obj_add_flag(rule, LV_OBJ_FLAG_FLOATING);
        lv_obj_set_size(rule, lv_pct(100), kStatusRuleH);
        lv_obj_set_style_bg_color(rule, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
        // content 坐标贴外底：越过 pad_bottom
        lv_obj_align(rule, LV_ALIGN_BOTTOM_MID, 0, kStatusPadV);
        lv_obj_clear_flag(rule, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(rule, LV_OBJ_FLAG_SCROLLABLE);
    }

    lv_obj_t* net_hit = lv_obj_create(out.bar);
    lv_obj_remove_style_all(net_hit);
    lv_obj_set_size(net_hit, kStatusIconSlotW, status_line_h);
    lv_obj_set_flex_flow(net_hit, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(net_hit, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_ext_click_area(net_hit, std::max<int>(0, (kStatusNetHitMinH - status_line_h + 1) / 2));
    lv_obj_set_style_bg_opa(net_hit, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(net_hit, 0, 0);
    lv_obj_clear_flag(net_hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(net_hit, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(net_hit);
    lv_obj_add_event_cb(net_hit, [](lv_event_t*) { ScreenOpenNetworkSettings(); }, LV_EVENT_CLICKED, nullptr);

    out.network_label = lv_label_create(net_hit);
    lv_label_set_text(out.network_label, FONT_AWESOME_WIFI);
    lv_obj_set_style_text_font(out.network_label, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(out.network_label, UiColorForeground(), 0);
    lv_obj_clear_flag(out.network_label, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* right_icons = lv_obj_create(out.bar);
    lv_obj_remove_style_all(right_icons);
    lv_obj_set_size(right_icons, LV_SIZE_CONTENT, status_line_h);
    lv_obj_set_style_pad_column(right_icons, kStatusIconGap, 0);
    lv_font_glyph_dsc_t wifi_glyph{};
    if (left_clock) {
        lv_obj_set_style_pad_right(right_icons, kStatusPadH, 0);
    } else if (lv_font_get_glyph_dsc(&font_awesome_30_1, &wifi_glyph, 0xf1eb, 0) && wifi_glyph.box_h > 0) {
        // 网络在左侧时，电量组与左侧 Wi-Fi 字形保留对称边距。
        const int scale = ScreenStatusIconScale(text_height, wifi_glyph.box_h);
        const int width = (wifi_glyph.box_w * scale + LV_SCALE_NONE / 2) / LV_SCALE_NONE;
        lv_obj_set_style_pad_right(right_icons, std::max<int>(0, (kStatusIconSlotW - width) / 2), 0);
    }
    lv_obj_set_flex_flow(right_icons, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right_icons, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(right_icons, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(right_icons, LV_OBJ_FLAG_SCROLLABLE);

    out.mute_label = lv_label_create(right_icons);
    lv_label_set_text(out.mute_label, "");
    lv_obj_set_style_text_font(out.mute_label, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(out.mute_label, UiColorForeground(), 0);
    lv_obj_clear_flag(out.mute_label, LV_OBJ_FLAG_CLICKABLE);

    out.battery_pct_label = lv_label_create(right_icons);
    lv_label_set_text(out.battery_pct_label, "");
    lv_obj_set_style_text_font(out.battery_pct_label, ui_font, 0);
    lv_obj_set_style_text_color(out.battery_pct_label, UiColorForeground(), 0);
    lv_obj_clear_flag(out.battery_pct_label, LV_OBJ_FLAG_CLICKABLE);

    out.battery_label = lv_label_create(right_icons);
    lv_label_set_text(out.battery_label, FONT_AWESOME_BATTERY_FULL);
    lv_obj_set_style_text_font(out.battery_label, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(out.battery_label, UiColorForeground(), 0);
    lv_obj_clear_flag(out.battery_label, LV_OBJ_FLAG_CLICKABLE);

    out.overlay = lv_obj_create(scr);
    lv_obj_set_size(out.overlay, LV_HOR_RES, out.height);
    lv_obj_set_style_radius(out.overlay, 0, 0);
    lv_obj_set_style_bg_opa(out.overlay, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(out.overlay, 0, 0);
    lv_obj_set_style_pad_all(out.overlay, 0, 0);
    lv_obj_set_style_pad_top(out.overlay, kStatusPadV, 0);
    lv_obj_set_style_pad_bottom(out.overlay, kStatusPadV, 0);
    lv_obj_set_scrollbar_mode(out.overlay, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_layout(out.overlay, LV_LAYOUT_NONE, 0);
    lv_obj_align(out.overlay, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_clear_flag(out.overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(out.overlay, LV_OBJ_FLAG_SCROLLABLE);

    out.notification_label = lv_label_create(out.overlay);
    lv_label_set_long_mode(out.notification_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(out.notification_label, ui_font, 0);
    lv_obj_set_style_text_color(out.notification_label, UiColorForeground(), 0);
    lv_label_set_text(out.notification_label, "");
    lv_obj_add_flag(out.notification_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(out.notification_label, LV_OBJ_FLAG_CLICKABLE);

    out.status_label = lv_label_create(out.overlay);
    lv_label_set_long_mode(out.status_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(out.status_label, ui_font, 0);
    lv_obj_set_style_text_color(out.status_label, UiColorForeground(), 0);
    lv_label_set_text(out.status_label, "");
    lv_obj_clear_flag(out.status_label, LV_OBJ_FLAG_CLICKABLE);

    if (left_clock) {
        lv_obj_set_flex_align(out.bar, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_parent(net_hit, right_icons);
        lv_obj_move_to_index(net_hit, 0);
        lv_obj_move_foreground(out.battery_pct_label);
    }
    for (auto* label : {out.notification_label, out.status_label}) {
        lv_obj_set_style_text_align(label, left_clock ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(label, left_clock ? LV_ALIGN_LEFT_MID : LV_ALIGN_CENTER, left_clock ? UiSx(15) : 0, 0);
    }

    for (auto* label : {out.network_label, out.mute_label, out.battery_label}) {
        // 内容测量在每次文本或字体更新后执行，不依赖最终控件尺寸是否变化。
        lv_obj_add_event_cb(label, ScreenStatusFitIcon, LV_EVENT_GET_SELF_SIZE, left_clock ? out.network_label : nullptr);
    }
    if (has_digit) {
        const int digit_top = ui_font->line_height - ui_font->base_line - digit.ofs_y - digit.box_h;
        const int offset = (status_line_h - digit.box_h - kStatusRuleH) / 2 - digit_top + kStatusContentNudgeY;
        for (auto* label : {out.battery_pct_label, out.notification_label, out.status_label}) {
            lv_obj_set_style_translate_y(label, offset, 0);
        }
    }
    lv_obj_add_event_cb(right_icons, ScreenStatusFitText, LV_EVENT_SIZE_CHANGED, out.overlay);
    lv_obj_add_event_cb(out.bar, [](lv_event_t* event) {
        lv_obj_send_event(static_cast<lv_obj_t*>(lv_event_get_user_data(event)), LV_EVENT_SIZE_CHANGED, nullptr);
    }, LV_EVENT_SIZE_CHANGED, right_icons);
    lv_obj_update_layout(out.bar);
    lv_obj_send_event(right_icons, LV_EVENT_SIZE_CHANGED, nullptr);

    out.low_battery_popup = lv_obj_create(scr);
    lv_obj_clear_flag(out.low_battery_popup, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(out.low_battery_popup, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_size(out.low_battery_popup, LV_HOR_RES * 9 / 10, status_line_h * 2);
    lv_obj_align(out.low_battery_popup, LV_ALIGN_BOTTOM_MID, 0, -kLowBatteryBottom);
    lv_obj_set_style_bg_color(out.low_battery_popup, UiColorForeground(), 0);
    lv_obj_set_style_radius(out.low_battery_popup, kLowBatteryRadius, 0);
    lv_obj_t* low_battery_label = lv_label_create(out.low_battery_popup);
    lv_label_set_text(low_battery_label, LangString_BATTERY_NEED_CHARGE);
    lv_obj_set_style_text_font(low_battery_label, ui_font, 0);
    lv_obj_set_style_text_color(low_battery_label, UiColorBackground(), 0);
    lv_obj_center(low_battery_label);
    lv_obj_add_flag(out.low_battery_popup, LV_OBJ_FLAG_HIDDEN);

    if (auto* disp = LVAdapterDisplay::Instance()) {
        disp->BindStatusBar(out.status_label, out.notification_label, out.network_label, out.battery_label,
                            out.battery_pct_label, out.mute_label);
    }
    lv_obj_add_event_cb(
        out.status_label,
        [](lv_event_t* event) {
            auto* display = LVAdapterDisplay::Instance();
            if (display && display->GetBoundStatusBar().status_label == lv_event_get_target(event)) {
                // 只撤销被删除控件自己的绑定，不能清掉新页面或浮层已接管的状态栏。
                display->BindStatusBar(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
            }
        },
        LV_EVENT_DELETE, nullptr);

    return out;
}

static constexpr lv_coord_t kToastClosePad = UiSx(4);
static constexpr lv_coord_t kToastCloseReserve = UiSx(36);
static constexpr lv_coord_t kToastDividerH = UiSy(16);
static constexpr lv_coord_t kToastSideInset = 32;

static lv_obj_t* ToastMessageLabel(lv_obj_t* toast) {
    return toast ? lv_obj_get_child(toast, 0) : nullptr;
}

static void OnToastCloseClicked(lv_event_t* event) {
    lv_event_stop_bubbling(event);
    auto* close = static_cast<lv_obj_t*>(lv_event_get_target(event));
    auto* toast = lv_obj_get_parent(close);
    if (toast) {
        lv_obj_delete(toast);
    }
}

lv_obj_t* ScreenCreateToast(lv_obj_t* parent, const char* text, lv_event_cb_t on_close, void* user_data) {
    auto* bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    ScreenStyleToast(bar);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, UiSx(8), 0);

    auto* label = lv_label_create(bar);
    lv_obj_remove_style_all(label);
    lv_label_set_text(label, text ? text : "");
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_max_width(label, LV_HOR_RES - kToastSideInset - kToastCloseReserve - UiSx(16), 0);
    lv_obj_clear_flag(label, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));

    ScreenAddToastCloseButton(bar, on_close, user_data);
    return bar;
}

void ScreenAddToastCloseButton(lv_obj_t* bar, lv_event_cb_t on_close, void* user_data) {
    auto* divider = lv_obj_create(bar);
    lv_obj_remove_style_all(divider);
    lv_obj_set_size(divider, 1, kToastDividerH);
    lv_obj_set_style_bg_color(divider, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    lv_obj_clear_flag(divider, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));

    auto* close = lv_obj_create(bar);
    lv_obj_remove_style_all(close);
    lv_obj_set_size(close, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(close, kToastClosePad, 0);
    lv_obj_add_flag(close, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(close, LV_OBJ_FLAG_SCROLLABLE);
    HapticAttachClick(close);
    lv_obj_add_event_cb(close, on_close ? on_close : OnToastCloseClicked, LV_EVENT_CLICKED, user_data);

    auto* icon = lv_label_create(close);
    lv_obj_remove_style_all(icon);
    lv_label_set_text(icon, FONT_AWESOME_XMARK);
    lv_obj_set_style_text_font(icon, &font_awesome_30_1, 0);
    lv_obj_set_style_text_color(icon, UiColorBackground(), 0);
    lv_obj_clear_flag(icon, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
}

void ScreenSetToastText(lv_obj_t* toast, const char* text) {
    if (auto* label = ToastMessageLabel(toast)) {
        lv_label_set_text(label, text ? text : "");
    }
}

void ScreenStyleToast(lv_obj_t* notice) {
    lv_obj_set_style_max_width(notice, LV_HOR_RES - kToastSideInset, 0);
    lv_obj_set_style_text_font(notice, UiFont(), 0);
    lv_obj_set_style_text_color(notice, UiColorBackground(), 0);
    lv_obj_set_style_bg_color(notice, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(notice, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(notice, 8, 0);
    lv_obj_set_style_pad_hor(notice, 12, 0);
    lv_obj_set_style_pad_ver(notice, 8, 0);
    lv_obj_clear_flag(notice, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_align(notice, LV_ALIGN_TOP_MID, 0, ScreenStatusBarHeight() + 8);
}

void ScreenShowToast(const char* text) {
    ScreenShowActionToast(text, nullptr, nullptr);
}

static void CloseActionToast(lv_event_t* event) {
    lv_obj_delete(static_cast<lv_obj_t*>(lv_event_get_user_data(event)));
}

void ScreenShowActionToast(const char* text, const char* action, lv_event_cb_t clicked) {
    if (text == nullptr || text[0] == '\0') {
        return;
    }
    static lv_obj_t* notice = nullptr;
    if (notice != nullptr) {
        lv_obj_delete(notice);
    }
    notice = ScreenCreateToast(lv_layer_top(), text);
    lv_obj_add_event_cb(notice, [](lv_event_t*) { notice = nullptr; }, LV_EVENT_DELETE, nullptr);
    if (action && clicked) {
        auto* screen = lv_screen_active();
        lv_obj_add_event_cb(screen, CloseActionToast, LV_EVENT_SCREEN_UNLOAD_START, notice);
        lv_obj_add_event_cb(notice, [](lv_event_t* event) {
            auto* screen = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
            if (lv_obj_is_valid(screen)) {
                lv_obj_remove_event_cb_with_user_data(screen, CloseActionToast, lv_event_get_target(event));
            }
        }, LV_EVENT_DELETE, screen);
        const int width = ScreenMeasureTextWidth(UiFont(), action) + UiSx(24);
        auto* button = ScreenCreateOutlineButton(notice, action, width, UiSy(36), clicked,
                                                 reinterpret_cast<intptr_t>(notice));
        lv_obj_move_to_index(button, 1);
        lv_obj_set_style_max_width(lv_obj_get_child(notice, 0),
                                   LV_HOR_RES - kToastSideInset - kToastCloseReserve - UiSx(32) - width, 0);
    }
    lv_obj_delete_delayed(notice, action ? 10000 : 3000);
}

void ScreenShowSimToast(const char* format, int slot) {
    const char* name = slot == BOARD_CELLULAR_INTERNAL_SIM_SLOT ? LangString_SETTINGS_NET_SIM_INT
                                                               : LangString_SETTINGS_NET_SIM_EXT;
    char text[80];
    std::snprintf(text, sizeof(text), format, name);
    ScreenShowToast(text);
}

bool ScreenShowCellularBusy() {
    const auto state = NetworkCellularGetSwitchState();
    if (NetworkSwitchBusy(state)) {
        ScreenShowToast(state == NetworkSwitchState::kEnabling ? LangString_SETTINGS_CONV_ENABLING
                                                              : LangString_SETTINGS_CONV_DISABLING);
        return true;
    }
    const auto request = NetworkSettingsCurrent();
    if (!request) {
        return false;
    }
    if (request->operation == NetworkSettingsOperation::QuerySim) {
        ScreenShowToast(LangString_SIM_QUERYING);
    } else if (request->operation == NetworkSettingsOperation::SwitchSim) {
        ScreenShowSimToast(LangString_SETTINGS_NET_SWITCH_SIM_FMT, request->target_slot);
    } else {
        ScreenShowToast(LangString_NETWORK_BUSY_RETRY);
    }
    return true;
}

void ScreenApplyDotBackdrop(lv_obj_t* obj) {
    if (obj == nullptr) {
        return;
    }
    lv_obj_set_style_bg_color(obj, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_image_src(obj, DotBackdropImg(), 0);
    lv_obj_set_style_bg_image_tiled(obj, true, 0);
    EpdSetContentRole(obj, EpdContentRole::UiMonochrome);
}

void ScreenStyleDialogCard(lv_obj_t* card, lv_coord_t padding) {
    lv_obj_set_style_text_font(card, UiFont(), 0);
    lv_obj_set_style_text_color(card, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_border_width(card, UiSx(2), 0);
    lv_obj_set_style_radius(card, UiSx(8), 0);
    lv_obj_set_style_pad_all(card, padding, 0);
    lv_obj_set_style_max_height(card, LV_VER_RES - UiSy(32), 0);
    lv_obj_add_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(card, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_AUTO);
}

void ScreenDismissChoiceDialog() {
    if (s_choice_dialog) {
        lv_obj_delete(s_choice_dialog);
    }
}

lv_obj_t* ScreenShowChoiceDialog(lv_obj_t* parent, const char* title, ScreenDialogAction* actions, size_t count,
                                 lv_obj_t** title_label, bool dismiss_on_outside_click, UiModalPolicy policy,
                                 void (*on_back)(void*)) try {
    if (title_label) {
        *title_label = nullptr;
    }
    if (!parent || !actions || count == 0 || s_choice_dialog) {
        return nullptr;
    }
    auto state = std::make_unique<ScreenDialogState>();
    state->actions = std::make_unique<ScreenDialogAction[]>(count);
    for (size_t i = 0; i < count; ++i) {
        state->actions[i] = std::move(actions[i]);
    }
    std::unique_ptr<lv_obj_t, decltype(&lv_obj_delete)> window(lv_obj_create(parent), &lv_obj_delete);
    auto* mask = window.get();
    if (!mask) {
        return nullptr;
    }
    lv_obj_remove_style_all(mask);
    lv_obj_set_size(mask, lv_pct(100), lv_pct(100));
    lv_obj_clear_flag(mask, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(mask, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    if (dismiss_on_outside_click) {
        lv_obj_add_event_cb(mask, [](lv_event_t*) { ScreenDismissChoiceDialog(); }, LV_EVENT_CLICKED, nullptr);
    }

    auto* card = lv_obj_create(mask);
    if (!card) {
        return nullptr;
    }
    lv_obj_remove_style_all(card);
    const lv_coord_t width = std::min<int>(UiSx(280), LV_HOR_RES - UiSx(48));
    lv_obj_set_size(card, width, LV_SIZE_CONTENT);
    ScreenStyleDialogCard(card, UiSx(16));
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, UiSy(12), 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    auto* label = lv_label_create(card);
    if (!label) {
        return nullptr;
    }
    lv_obj_set_width(label, lv_pct(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(label, title);
    for (size_t i = 0; i < count; ++i) {
        auto* button = lv_obj_create(card);
        if (!button) {
            return nullptr;
        }
        lv_obj_remove_style_all(button);
        lv_obj_set_size(button, lv_pct(100), std::max<int>(UiSy(48), UiFont()->line_height + UiSy(16)));
        lv_obj_set_style_border_width(button, UiSx(2), 0);
        lv_obj_set_style_border_color(button, UiColorForeground(), 0);
        lv_obj_set_style_radius(button, UiSx(8), 0);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(button);
        if (!lv_obj_add_event_cb(button, ScreenDialogActionClicked, LV_EVENT_CLICKED, &state->actions[i])) {
            return nullptr;
        }
        auto* text = lv_label_create(button);
        if (!text) {
            return nullptr;
        }
        lv_label_set_text(text, state->actions[i].text);
        lv_obj_center(text);
    }
    lv_obj_update_layout(card);
    lv_obj_center(card);
    state->mask = mask;
    if (!lv_obj_add_event_cb(mask, ScreenDialogDeleted, LV_EVENT_DELETE, state.get())) {
        return nullptr;
    }
    state.release();
    auto dismiss = [](void*) { ScreenDismissChoiceDialog(); };
    s_choice_modal.Bind(mask, on_back ? on_back : dismiss, nullptr, policy, dismiss);
    s_choice_dialog = window.release();
    if (title_label) {
        *title_label = label;
    }
    return mask;
} catch (const std::bad_alloc&) {
    ESP_LOGE("ScreenDialog", "operation=create result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    return nullptr;
}

lv_obj_t* ScreenConfirmDelete(lv_obj_t* parent, std::function<void()> confirmed, const char* title, UiModalPolicy policy) {
    ScreenDialogAction actions[] = {{LangString_COMMON_CONFIRM, std::move(confirmed)},
                                    {LangString_COMMON_CANCEL, {}}};
    return ScreenShowChoiceDialog(parent, title ? title : LangString_COMMON_DELETE_CONFIRM, actions, 2, nullptr, true,
                                  policy);
}

void ScreenBusyDialog::Close() {
    if (root_) {
        lv_obj_delete(root_);
    }
}

bool ScreenBusyDialog::Show(lv_obj_t* screen, const char* text, const lv_font_t* font, void (*cancel)(void*)) {
    Close();
    auto* mask = lv_obj_create(screen);
    if (!mask) {
        return false;
    }
    root_ = mask;
    modal_.Bind(mask, cancel, nullptr, cancel ? UiModalPolicy::Dismissible : UiModalPolicy::Locked);
    lv_obj_remove_style_all(mask);
    lv_obj_set_size(mask, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(mask, 0, 0);
    lv_obj_set_style_bg_opa(mask, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(mask, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_null_on_delete(&root_);
    auto* card = lv_obj_create(mask);
    if (!card) {
        Close();
        return false;
    }
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_HOR_RES - UiSx(80), LV_SIZE_CONTENT);
    ScreenStyleDialogCard(card, UiSx(18));
    lv_obj_center(card);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, [](lv_event_t* event) { lv_event_stop_bubbling(event); }, LV_EVENT_CLICKED, nullptr);
    message_ = lv_label_create(card);
    if (!message_) {
        Close();
        return false;
    }
    lv_obj_null_on_delete(&message_);
    lv_obj_set_width(message_, lv_pct(100));
    lv_label_set_text(message_, text);
    lv_obj_clear_flag(message_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(message_, font, 0);
    lv_obj_set_style_text_color(message_, UiColorForeground(), 0);
    lv_obj_set_style_text_align(message_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(message_, LV_LABEL_LONG_WRAP);
    lv_obj_move_foreground(mask);
    return true;
}

void ScreenBusyDialog::SetText(const char* text) {
    if (message_ && std::strcmp(lv_label_get_text(message_), text) != 0) {
        lv_label_set_text(message_, text);
    }
}
