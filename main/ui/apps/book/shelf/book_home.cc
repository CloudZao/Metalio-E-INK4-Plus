#include <algorithm>
#include <cstdio>
#include <cstring>
#include <lvgl.h>
#include "ui/apps/book/shelf/book_home.h"
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "business/reader/book_home_snapshot.h"
#include "business/reader/book_library.h"
#include "business/reader/reader.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "ui/apps/book/cover/book_cover_style.h"
#include "business/reader/book_reader_prefs.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/rendering/home_icon_source.h"

// One-bit output needs a stippled texture to retain the reference's light gray blocks.
static const lv_image_dsc_t* EmptyWeekTexture() {
    static const uint8_t pixels[] = {0, 255, 255, 255, 255, 255, 0, 255, 255, 255, 255, 255, 255, 255, 255, 255};
    static const lv_image_dsc_t image = [] {
        lv_image_dsc_t d{};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_L8;
        d.header.w = 4;
        d.header.h = 4;
        d.header.stride = 4;
        d.data_size = sizeof(pixels);
        d.data = pixels;
        return d;
    }();
    return &image;
}

struct BookHomeProgressWidgets {
    lv_obj_t* root = nullptr;
    lv_obj_t* label = nullptr;
    lv_obj_t* fill = nullptr;
    lv_obj_t* thumb = nullptr;
    lv_obj_t* badges[2]{};
    int indices[2] = {-1, -1};
    lv_coord_t bar_width = 0;
};

static BookHomeProgressWidgets home_progress;

static constexpr lv_coord_t kHomeBarInset = 2;

static bool UpdateContinueProgress(const HomeStats& stats);

void RenderReadingHome() {
    auto& st = Book_State();
    if (st.shelf.list_body == nullptr) {
        return;
    }
    home_progress = {};
    home_progress.root = st.shelf.list_scr;
    lv_obj_set_style_layout(st.shelf.list_body, LV_LAYOUT_FLEX, 0);
    lv_obj_set_flex_flow(st.shelf.list_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(st.shelf.list_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(st.shelf.list_body, 0, 0);

    // 先拆控件再释放封面，避免 lv_image 引用失效
    lv_obj_clean(st.shelf.list_body);
    st.shelf.recent_covers.clear();
    Book_DisableScroll(st.shelf.list_body);

    if (st.shelf.list_footer != nullptr) {
        lv_label_set_text(st.shelf.list_footer, "");
        lv_obj_add_flag(st.shelf.list_footer, LV_OBJ_FLAG_HIDDEN);
    }

    const auto week_stats = BookHomeSnapshotLoadWeekStats();
    const HomeStats stats = CollectHomeStats(st.shelf.books);
    const lv_coord_t content_w = Book_ContentWidth();

    const lv_font_t* item_f = Book_ItemFont();
    const lv_font_t* list_f = Book_ListFont();
    const lv_font_t* num_font = UiFont(UiFontRole::LargeEmphasis);
    if (num_font == nullptr) {
        num_font = list_f;
    }
    const lv_coord_t lh = (list_f != nullptr && list_f->line_height > 0) ? list_f->line_height : 30;
    const lv_coord_t ih = (item_f != nullptr && item_f->line_height > 0) ? item_f->line_height : 25;
    const lv_coord_t nh = (num_font != nullptr && num_font->line_height > 0) ? num_font->line_height : lh;

    const lv_coord_t week_title_y = UiSy(10);
    const lv_coord_t week_value_y = std::max<lv_coord_t>(UiSy(46), week_title_y + lh + UiSy(6));
    const lv_coord_t chart_top = week_value_y + ih + UiSy(8);
    const lv_coord_t chart_label_gap = UiSy(6);
    const lv_coord_t dash_h = std::max<lv_coord_t>(UiSy(164), chart_top + UiSy(16) + chart_label_gap + ih);
    const lv_coord_t day_y = dash_h - ih;
    const lv_coord_t chart_bottom = day_y - chart_label_gap;
    const lv_coord_t chart_height = std::min<lv_coord_t>(UiSy(66), chart_bottom - chart_top);

    lv_obj_t* dash = lv_obj_create(st.shelf.list_body);
    lv_obj_remove_style_all(dash);
    lv_obj_set_size(dash, content_w, dash_h);
    lv_obj_set_style_bg_opa(dash, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(dash, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dash, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dash, kHomeGap, 0);
    lv_obj_clear_flag(dash, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(dash);

    // 继续阅读 / 阅读数据 对半
    const lv_coord_t cont_w = content_w * 49 / 100;
    const lv_coord_t stats_w = content_w - kHomeGap - cont_w;

    lv_obj_t* cont = lv_obj_create(dash);
    lv_obj_remove_style_all(cont);
    lv_obj_set_size(cont, cont_w, dash_h);
    lv_obj_set_style_bg_color(cont, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(cont, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(cont, kHomeCardRadius, 0);
    lv_obj_set_style_pad_all(cont, kContPad, 0);
    lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(cont, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(cont, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(cont);

    // 百分比 + 进度条成组贴顶，避免 SPACE_BETWEEN 把条甩到中间
    lv_obj_t* top_block = lv_obj_create(cont);
    lv_obj_remove_style_all(top_block);
    lv_obj_set_width(top_block, cont_w - kContPad * 2);
    lv_obj_set_height(top_block, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top_block, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(top_block, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(top_block, kHomeStatsGap, 0);
    lv_obj_clear_flag(top_block, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(top_block);

    lv_obj_t* cont_sub = lv_label_create(top_block);
    home_progress.label = cont_sub;
    lv_obj_set_style_text_font(cont_sub, list_f, 0);
    lv_obj_set_style_text_color(cont_sub, UiColorBackground(), 0);
    lv_obj_set_width(cont_sub, cont_w - kContPad * 2);
    lv_obj_clear_flag(cont_sub, LV_OBJ_FLAG_CLICKABLE);

    const lv_coord_t bar_w = cont_w - kContPad * 2;
    home_progress.bar_width = bar_w;
    lv_obj_t* bar_wrap = lv_obj_create(top_block);
    lv_obj_remove_style_all(bar_wrap);
    lv_obj_set_size(bar_wrap, bar_w, std::max(kHomeProgBarH, kHomeThumbW));
    lv_obj_set_style_bg_opa(bar_wrap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_layout(bar_wrap, LV_LAYOUT_NONE, 0);
    lv_obj_clear_flag(bar_wrap, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(bar_wrap);

    lv_obj_t* bar_track = lv_obj_create(bar_wrap);
    lv_obj_remove_style_all(bar_track);
    lv_obj_set_size(bar_track, bar_w, kHomeProgBarH);
    lv_obj_align(bar_track, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(bar_track, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(bar_track, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(bar_track, kHomeProgBarH / 2, 0);
    lv_obj_set_style_clip_corner(bar_track, true, 0);
    lv_obj_clear_flag(bar_track, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(bar_track);

    // 白底轨道 + 黑色已读；内缩留白缝，避免黑填与卡面黑底糊边
    auto* bar_fg = lv_obj_create(bar_track);
    home_progress.fill = bar_fg;
    lv_obj_remove_style_all(bar_fg);
    lv_obj_set_height(bar_fg, kHomeProgBarH - 2 * kHomeBarInset);
    lv_obj_set_pos(bar_fg, kHomeBarInset, kHomeBarInset);
    lv_obj_set_style_bg_color(bar_fg, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(bar_fg, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(bar_fg, (kHomeProgBarH - 2 * kHomeBarInset) / 2, 0);
    lv_obj_clear_flag(bar_fg, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(bar_fg);

    lv_obj_t* thumb = lv_obj_create(bar_wrap);
    home_progress.thumb = thumb;
    lv_obj_remove_style_all(thumb);
    lv_obj_set_size(thumb, kHomeThumbW, kHomeThumbW);
    lv_obj_set_style_bg_color(thumb, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(thumb, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(thumb, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(thumb, 2, 0);
    lv_obj_set_style_border_color(thumb, UiColorForeground(), 0);
    lv_obj_set_y(thumb, (std::max(kHomeProgBarH, kHomeThumbW) - kHomeThumbW) / 2);
    lv_obj_clear_flag(thumb, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(thumb);
    UpdateContinueProgress(stats);

    lv_obj_t* cont_btn = lv_obj_create(cont);
    lv_obj_remove_style_all(cont_btn);
    lv_obj_set_size(cont_btn, bar_w, kContBtnH);
    lv_obj_set_style_bg_color(cont_btn, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(cont_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(cont_btn, 8, 0);
    Book_DisableScroll(cont_btn);
    if (stats.continue_index >= 0) {
        lv_obj_add_flag(cont_btn, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(cont_btn);
        lv_obj_add_event_cb(cont_btn, OnContinueReadingClicked, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(stats.continue_index)));
    } else {
        lv_obj_clear_flag(cont_btn, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t* cont_btn_lbl = lv_label_create(cont_btn);
    lv_label_set_text(cont_btn_lbl, LangString_BOOK_CONTINUE);
    lv_obj_set_style_text_font(cont_btn_lbl, list_f, 0);
    lv_obj_set_style_text_color(cont_btn_lbl, UiColorForeground(), 0);
    lv_obj_center(cont_btn_lbl);
    lv_obj_clear_flag(cont_btn_lbl, LV_OBJ_FLAG_CLICKABLE);

    constexpr uint32_t kDaySeconds = 24u * 60u * 60u;
    // 本地日历周，周一到周日；零时长使用淡灰基线。
    lv_obj_t* week = lv_obj_create(dash);
    lv_obj_remove_style_all(week);
    lv_obj_set_size(week, stats_w, dash_h);
    Book_DisableScroll(week);
    lv_obj_clear_flag(week, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* week_title = lv_label_create(week);
    lv_label_set_text(week_title, LangString_BOOK_WEEK_READING);
    lv_obj_set_style_text_font(week_title, list_f, 0);
    lv_obj_set_pos(week_title, UiSx(12), week_title_y);
    lv_obj_t* week_value = lv_label_create(week);
    char week_text[48];
    if (week_stats.valid) {
        std::snprintf(week_text, sizeof(week_text), LangString_BOOK_MINUTES_FMT,
                      static_cast<double>(week_stats.total_seconds) / 60.0);
    } else {
        std::snprintf(week_text, sizeof(week_text), LangString_BOOK_MINUTES_FMT,
                      static_cast<double>(week_stats.undated_seconds) / 60.0);
    }
    lv_label_set_text(week_value, week_text);
    lv_obj_set_style_text_font(week_value, item_f, 0);
    lv_obj_set_style_text_color(week_value, UiColorForeground(), 0);
    lv_obj_set_pos(week_value, UiSx(12), week_value_y);
    const char* days[] = {LangString_BOOK_WEEK_MON, LangString_BOOK_WEEK_TUE, LangString_BOOK_WEEK_WED,
                          LangString_BOOK_WEEK_THU, LangString_BOOK_WEEK_FRI, LangString_BOOK_WEEK_SAT,
                          LangString_BOOK_WEEK_SUN};
    const lv_coord_t day_w = stats_w / 7;
    for (int i = 0; i < 7; ++i) {
        lv_obj_t* bar = lv_obj_create(week);
        lv_obj_remove_style_all(bar);
        const lv_coord_t bw = UiSx(16);
        const uint32_t seconds = week_stats.seconds[i];
        // 柱形条只占绘图区：24 小时填满高度，非零时长至少显示一像素。
        const lv_coord_t bar_h =
            seconds ? std::max<lv_coord_t>(
                          1, static_cast<lv_coord_t>(static_cast<uint64_t>(std::min(seconds, kDaySeconds)) *
                                                     chart_height / kDaySeconds))
                    : std::min<lv_coord_t>(UiSy(16), chart_height);
        lv_obj_set_size(bar, bw, bar_h);
        if (seconds) {
            lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_bg_image_src(bar, EmptyWeekTexture(), 0);
            lv_obj_set_style_bg_image_tiled(bar, true, 0);
            EpdSetContentRole(bar, EpdContentRole::UiMonochrome);
        }
        lv_obj_set_pos(bar, i * day_w + (day_w - bw) / 2, chart_bottom - bar_h);
        Book_DisableScroll(bar);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* day = lv_label_create(week);
        lv_label_set_text(day, days[i]);
        lv_obj_set_style_text_font(day, item_f, 0);
        lv_obj_set_width(day, day_w);
        lv_obj_set_style_text_align(day, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_height(day, ih);
        lv_label_set_long_mode(day, LV_LABEL_LONG_CLIP);
        lv_obj_set_pos(day, i * day_w, day_y);
    }

    auto make_vgap = [&](lv_coord_t h) {
        lv_obj_t* gap = lv_obj_create(st.shelf.list_body);
        lv_obj_remove_style_all(gap);
        lv_obj_set_size(gap, content_w, h);
        lv_obj_clear_flag(gap, LV_OBJ_FLAG_CLICKABLE);
        Book_DisableScroll(gap);
    };
    make_vgap(UiSy(34));
    const lv_coord_t stats_block_h = nh + UiSy(8) + ih;
    lv_obj_t* stats_row = lv_obj_create(st.shelf.list_body);
    lv_obj_remove_style_all(stats_row);
    lv_obj_set_size(stats_row, content_w, stats_block_h);
    Book_DisableScroll(stats_row);
    lv_obj_clear_flag(stats_row, LV_OBJ_FLAG_CLICKABLE);
    const lv_coord_t col_w = content_w / 3;
    auto make_stat_col = [&](int index, const char* value, const char* label) {
        lv_obj_t* num = lv_label_create(stats_row);
        lv_label_set_text(num, value);
        lv_obj_set_style_text_font(num, num_font, 0);
        lv_obj_set_width(num, col_w);
        lv_obj_set_style_text_align(num, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(num, index * col_w, 0);
        lv_obj_t* lab = lv_label_create(stats_row);
        lv_label_set_text(lab, label);
        lv_obj_set_style_text_font(lab, item_f, 0);
        lv_obj_set_width(lab, col_w);
        lv_obj_set_style_text_align(lab, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(lab, index * col_w, nh + UiSy(8));
        if (index > 0) {
            lv_obj_t* line = lv_obj_create(stats_row);
            lv_obj_remove_style_all(line);
            lv_obj_set_size(line, 2, stats_block_h);
            lv_obj_set_style_bg_color(line, UiColorForeground(), 0);
            lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
            lv_obj_set_pos(line, index * col_w - 1, 0);
            Book_DisableScroll(line);
            lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE);
        }
    };
    char duration[24], weekly[24], finished[24];
    FormatHomeDurationShort(duration, sizeof(duration), stats.total_seconds);
    if (week_stats.valid) {
        FormatHomeDurationShort(weekly, sizeof(weekly), week_stats.total_seconds);
    } else {
        std::snprintf(weekly, sizeof(weekly), "%.1fm", static_cast<double>(week_stats.undated_seconds) / 60.0);
    }
    std::snprintf(finished, sizeof(finished), LangString_BOOK_COUNT_FMT, stats.finished_count);
    make_stat_col(0, weekly, LangString_BOOK_WEEK_DURATION);
    make_stat_col(1, duration, LangString_BOOK_TOTAL_DURATION);
    make_stat_col(2, finished, LangString_BOOK_FINISHED);
    make_vgap(UiSy(24));

    const lv_coord_t recent_cell_w = (content_w - kHomeGap) / 2;
    // 最近阅读：进度开关紧邻标题，上传按钮与第二个封面左侧对齐。
    {
        lv_obj_t* recent_hdr = lv_obj_create(st.shelf.list_body);
        lv_obj_remove_style_all(recent_hdr);
        lv_obj_set_size(recent_hdr, content_w, kShelfViewToggleH);
        lv_obj_set_style_bg_opa(recent_hdr, LV_OPA_TRANSP, 0);
        lv_obj_set_flex_flow(recent_hdr, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(recent_hdr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(recent_hdr, 8, 0);
        Book_DisableScroll(recent_hdr);
        lv_obj_clear_flag(recent_hdr, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* recent_lbl = lv_label_create(recent_hdr);
        lv_label_set_text(recent_lbl, LangString_BOOK_RECENT);
        lv_obj_set_style_text_font(recent_lbl, list_f, 0);
        lv_obj_set_style_text_color(recent_lbl, UiColorForeground(), 0);
        lv_obj_clear_flag(recent_lbl, LV_OBJ_FLAG_CLICKABLE);

        auto make_recent_button = [&](const char* text, bool selected, lv_event_cb_t click,
                                      const char* icon_path = nullptr) {
            auto* button = lv_obj_create(recent_hdr);
            lv_obj_remove_style_all(button);
            lv_obj_set_size(button, LV_SIZE_CONTENT, kShelfViewBtnH);
            lv_obj_set_style_pad_hor(button, UiSx(12), 0);
            lv_obj_set_style_border_width(button, 2, 0);
            lv_obj_set_style_border_color(button, UiColorForeground(), 0);
            lv_obj_set_style_radius(button, UiSx(4), 0);
            lv_obj_set_style_bg_color(button, selected ? UiColorForeground() : UiColorBackground(), 0);
            lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
            lv_obj_set_flex_flow(button, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(button, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
            Book_DisableScroll(button);
            HapticAttachClick(button);
            lv_obj_add_event_cb(button, click, LV_EVENT_CLICKED, nullptr);

            if (icon_path != nullptr) {
                lv_obj_set_style_pad_column(button, UiSx(6), 0);
                auto* icon = lv_image_create(button);
                lv_image_set_src(icon, HomeIconSource(icon_path));
                lv_obj_set_size(icon, UiSx(20), UiSx(20));
                lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CONTAIN);
                lv_obj_set_style_image_recolor(icon, UiColorForeground(), 0);
                lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
                lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);
            }

            auto* label = lv_label_create(button);
            lv_label_set_text(label, text);
            lv_obj_set_style_text_font(label, item_f, 0);
            lv_obj_set_style_text_color(label, selected ? UiColorBackground() : UiColorForeground(), 0);
            lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
            return button;
        };
        const bool show_progress = BookReaderPrefsShowShelfProgress() != 0;
        make_recent_button(LangString_BOOK_FOOTER_PROGRESS, show_progress, [](lv_event_t* e) {
            lv_event_stop_bubbling(e);
            BookReaderPrefsSetShowShelfProgress(!BookReaderPrefsShowShelfProgress());
            RequestRenderBookLibrary();
        });
        auto* sync_button = make_recent_button(LangString_BOOK_READING_SYNC, false, OnReadingSyncClicked,
                                               "A:ic_app_home_cloud.spng");
        lv_obj_add_flag(sync_button, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(sync_button, LV_ALIGN_LEFT_MID, recent_cell_w + kHomeGap, 0);

        make_vgap(8);

        lv_obj_update_layout(st.shelf.list_body);
        const lv_coord_t available_h = lv_obj_get_content_height(st.shelf.list_body);
        const lv_coord_t reserved_h = dash_h + UiSy(34) + stats_block_h + UiSy(24) + kShelfViewToggleH + 8 +
                                      kRecentTitleGap + ih + kHomeShelfTopGap + kHomeShelfBtnH;
        const lv_coord_t recent_cover_h =
            std::max<lv_coord_t>(UiSy(100), std::min<lv_coord_t>(recent_cell_w * 7 / 5, available_h - reserved_h));

        lv_obj_t* recent_row = lv_obj_create(st.shelf.list_body);
        lv_obj_remove_style_all(recent_row);
        lv_obj_set_width(recent_row, content_w);
        lv_obj_set_height(recent_row, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(recent_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(recent_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_column(recent_row, kHomeGap, 0);
        lv_obj_clear_flag(recent_row, LV_OBJ_FLAG_CLICKABLE);
        Book_DisableScroll(recent_row);

        auto make_empty_recent_slot = [&](lv_obj_t* parent) {
            lv_obj_t* host = lv_obj_create(parent);
            lv_obj_remove_style_all(host);
            lv_obj_set_size(host, recent_cell_w, recent_cover_h);
            lv_obj_set_style_pad_all(host, kCoverFrameBorder, 0);
            lv_obj_set_style_bg_color(host, UiColorSurface(0xF0F0F0), 0);
            StyleBookCoverFrame(host, false);
            lv_obj_clear_flag(host, LV_OBJ_FLAG_CLICKABLE);
            Book_DisableScroll(host);

            lv_obj_t* empty_lbl = lv_label_create(host);
            lv_label_set_text(empty_lbl, LangString_BOOK_NO_RECENT);
            lv_obj_set_style_text_font(empty_lbl, list_f, 0);
            lv_obj_set_style_text_color(empty_lbl, UiColorForeground(), 0);
            lv_obj_set_style_text_align(empty_lbl, LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(empty_lbl, LV_LABEL_LONG_WRAP);
            lv_obj_set_width(empty_lbl, CoverFrameInner(recent_cell_w) - 8);
            lv_obj_clear_flag(empty_lbl, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_align(empty_lbl, LV_ALIGN_CENTER, 0, 0);
            return host;
        };

        for (int k = 0; k < 2; ++k) {
            const int idx = stats.has_recent ? stats.recent_indices[k] : -1;
            if (idx >= 0 && idx < static_cast<int>(st.shelf.books.size())) {
                auto* cell = CreateBookCoverCell(recent_row, st.shelf.books[static_cast<size_t>(idx)], idx,
                                                 recent_cell_w, recent_cover_h, st.shelf.recent_covers, false,
                                                 kRecentTitleGap, true);
                auto* host = lv_obj_get_child(cell, 0);
                home_progress.indices[k] = idx;
                if (show_progress) {
                    auto* badge = lv_obj_get_child(host, -1);
                    if (lv_obj_check_type(badge, &lv_obj_class)) {
                        home_progress.badges[k] = badge;
                    }
                }
            } else {
                make_empty_recent_slot(recent_row);
            }
        }

        make_vgap(kHomeShelfTopGap);
    }

    auto* button = lv_obj_create(st.shelf.list_body);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, content_w, kHomeShelfBtnH);
    lv_obj_set_style_bg_color(button, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(button, kHomeShelfBtnRadius, 0);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(button);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, OnOpenShelfClicked, LV_EVENT_CLICKED, nullptr);

    auto* label = lv_label_create(button);
    lv_obj_set_width(label, lv_pct(100));
    lv_obj_set_style_text_font(label, list_f, 0);
    lv_obj_set_style_text_color(label, UiColorBackground(), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_label_set_text_fmt(label, "%s  >", LangString_BOOK_SHELF_TITLE);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(label);
}

static bool UpdateContinueProgress(const HomeStats& stats) {
    const int percent = std::clamp(stats.continue_progress_x10 / 10, 0, 100);
    char text[32];
    if (stats.continue_progress_x10 >= 0) {
        const char* format = LangString_BOOK_READ_PCT_FMT;
        const char* marker = std::strchr(format, '%');
        const int prefix = marker ? static_cast<int>(marker - format) : 0;
        std::snprintf(text, sizeof(text), "%.*s %d%%", prefix, format, percent);
    } else {
        std::snprintf(text, sizeof(text), "%s", stats.continue_index >= 0 ? LangString_BOOK_START
                                                                        : LangString_BOOK_NO_CONTINUE);
    }
    if (std::strcmp(lv_label_get_text(home_progress.label), text) == 0) {
        return false;
    }
    lv_label_set_text(home_progress.label, text);
    const auto inner_width = home_progress.bar_width - 2 * kHomeBarInset;
    const auto inner_height = kHomeProgBarH - 2 * kHomeBarInset;
    const auto fill = std::min<int>(inner_width, std::max<int>(inner_height, inner_width * percent / 100));
    lv_obj_set_width(home_progress.fill, fill);
    if (percent) {
        lv_obj_remove_flag(home_progress.fill, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(home_progress.fill, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_x(home_progress.thumb, (home_progress.bar_width - kHomeThumbW) * percent / 100);
    return true;
}

bool RefreshReadingHomeProgress() {
    const auto& shelf = Book_State().shelf;
    if (home_progress.root != lv_screen_active() || home_progress.root != shelf.list_scr ||
        shelf.back_root != BookUiState::NavRoot::kHome) {
        return false;
    }
    bool changed = UpdateContinueProgress(CollectHomeStats(shelf.books));
    for (int i = 0; i < 2; ++i) {
        const int index = home_progress.indices[i];
        if (home_progress.badges[i] && index >= 0 && index < static_cast<int>(shelf.books.size())) {
            changed |= Book_UpdateProgressPctBadge(home_progress.badges[i],
                                                   Book_CachedProgressX10OrZero(shelf.books[index].path.c_str()));
        }
    }
    return changed;
}
