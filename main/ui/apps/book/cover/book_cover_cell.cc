#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <lvgl.h>
#include "ui/common/widgets/screen_text.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "assets/lang_config.h"
#include "business/reader/reader.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/cover/book_cover_style.h"
#include "ui/apps/book/cover/book_cover_workers.h"
#include "business/reader/book_reader_prefs.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/reading_assets.h"

lv_coord_t ReadingCoverCaptionHeight() {
    return std::max<lv_coord_t>(ReadingY(62), ScreenTextHeight(UiFont(UiFontRole::Caption)) + ReadingY(24));
}

lv_obj_t* CreateReadingCoverCaption(lv_obj_t* parent, const std::string& title, lv_coord_t width, int pct_x10,
                                     bool directory) {
    const int inset = ReadingX(4);
    const int inner = width - 2 * inset;
    auto* caption = lv_obj_create(parent);
    lv_obj_remove_style_all(caption);
    const int height = ReadingCoverCaptionHeight();
    lv_obj_set_size(caption, width, height);
    lv_obj_align(caption, LV_ALIGN_BOTTOM_MID, 0, 0);
    ReadingSetSurface(caption, directory ? ReadingSurface::FolderTitle : ReadingSurface::Standard);
    Book_DisableScroll(caption);
    lv_obj_clear_flag(caption, LV_OBJ_FLAG_CLICKABLE);
    EpdSetContentRole(caption, EpdContentRole::UiAntialias);

    if (pct_x10 < 0) {
        ReadingLine(caption, title.c_str(), UiFontRole::Caption, inset, 0, inner, height, LV_TEXT_ALIGN_CENTER);
        return caption;
    }
    // 固定预留完整百分比宽度，异步更新进度时书名保持原位。
    const int percent_w = ScreenMeasureTextWidth(UiFont(UiFontRole::Caption), "100%");
    const int title_w = inner - percent_w - ReadingX(4);
    const int line_h = height - ReadingY(22);
    ReadingLine(caption, title.c_str(), UiFontRole::Caption, inset, 0, title_w, line_h);
    ReadingLine(caption, "", UiFontRole::Caption, width - inset - percent_w, 0, percent_w, line_h,
                LV_TEXT_ALIGN_RIGHT);
    auto* progress = lv_bar_create(caption);
    lv_obj_remove_style_all(progress);
    lv_obj_set_size(progress, width - 2 * ReadingX(10), ReadingY(9));
    lv_obj_align(progress, LV_ALIGN_BOTTOM_MID, 0, -ReadingY(9));
    lv_bar_set_range(progress, 0, 1000);
    lv_obj_set_style_radius(progress, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(progress, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(progress, UiColorBackground(), LV_PART_MAIN);
    lv_obj_set_style_bg_color(progress, UiColorForeground(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(progress, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(progress, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_clear_flag(progress, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(progress);
    UpdateReadingCoverProgress(caption, pct_x10);
    return caption;
}

void UpdateReadingCoverProgress(lv_obj_t* caption, int pct_x10) {
    const int progress = std::clamp(pct_x10, 0, 1000);
    if (auto* bar = lv_obj_get_child_by_type(caption, 0, &lv_bar_class)) {
        lv_bar_set_value(bar, progress, LV_ANIM_OFF);
    }
    if (auto* value = lv_obj_get_child_by_type(caption, 1, &lv_label_class)) {
        lv_label_set_text_fmt(value, "%d%%", progress / 10);
    }
}

lv_obj_t* CreateCoverSlot(lv_obj_t* parent, const BookInfo& info, lv_coord_t w, lv_coord_t h, bool directory) {
    lv_obj_t* host = lv_obj_create(parent);
    lv_obj_remove_style_all(host);
    lv_obj_set_size(host, w, h);
    const auto& shelf = Book_State().shelf;
    if (shelf.reading_layout && lv_obj_get_screen(parent) == shelf.list_scr) {
        ReadingSetSurface(host, directory ? ReadingSurface::FolderPreview : ReadingSurface::Standard);
        EpdSetContentRole(host, EpdContentRole::UiAntialias);
    } else {
        lv_obj_set_style_pad_all(host, kCoverFrameBorder, 0);
        lv_obj_set_style_bg_color(host, UiColorSurface(0xF0F0F0), 0);
        StyleBookCoverFrame(host, false);
    }
    lv_obj_clear_flag(host, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(host);

    lv_obj_t* ph_lbl = lv_label_create(host);
    lv_label_set_text(ph_lbl, directory ? LangString_BOOK_FOLDER : FormatLabel(info.format));
    lv_obj_set_style_text_font(ph_lbl, Book_ListFont(), 0);
    lv_obj_set_style_text_color(ph_lbl, UiColorForeground(), 0);
    if (directory) {
        lv_obj_set_width(ph_lbl, std::max<int>(1, w - 2 * (kCoverSpineInset + kCoverFrameBorder + 8)));
        lv_label_set_long_mode(ph_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(ph_lbl, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_obj_center(ph_lbl);
    lv_obj_clear_flag(ph_lbl, LV_OBJ_FLAG_CLICKABLE);
    return host;
}

// 书架 / 最近阅读：封面 + 可选书名
lv_obj_t* CreateBookCoverCell(lv_obj_t* parent, const BookInfo& info, int index, lv_coord_t cell_w, lv_coord_t cover_h,
                              std::vector<std::unique_ptr<RasterImage>>& cover_store, bool long_press_delete,
                              lv_coord_t title_gap, bool show_title, bool directory) {
    auto& st = Book_State();
    lv_obj_t* cell = lv_obj_create(parent);
    lv_obj_remove_style_all(cell);
    lv_obj_set_width(cell, cell_w);
    lv_obj_set_height(cell, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(cell, show_title ? title_gap : 0, 0);
    lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
    Book_DisableScroll(cell);
    lv_obj_set_user_data(cell, reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    HapticAttachClick(cell);
    lv_obj_add_event_cb(cell, directory ? OnShelfFolderClicked : OnBookRowClicked,
                        long_press_delete ? LV_EVENT_SHORT_CLICKED : LV_EVENT_CLICKED,
                        reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    if (long_press_delete) {
        lv_obj_add_event_cb(cell, OnBookRowLongPressed, LV_EVENT_LONG_PRESSED,
                            reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    }

    const bool reading = st.shelf.reading_layout;
    auto* host = CreateCoverSlot(cell, info, cell_w, cover_h, directory);
    if (reading && directory) {
        EnqueueListCoverFill(info, cell_w, cover_h, host, nullptr);
    } else if (!directory) {
        cover_store.push_back(std::make_unique<RasterImage>());
        EnqueueListCoverFill(info, reading ? cell_w : CoverFrameInner(cell_w), reading ? cover_h : CoverFrameInner(cover_h),
                             host, cover_store.back().get());
    }

    const int pct_x10 =
        !directory && st.shelf.back_root != BookUiState::NavRoot::kShelf && BookReaderPrefsShowShelfProgress() != 0
            ? Book_CachedProgressX10OrZero(info.path.c_str())
            : -1;
    if (pct_x10 >= 0) {
        lv_obj_t* badge = Book_CreateProgressPctBadge(host, pct_x10);
        if (badge != nullptr) {
            // 相对书脊第二条竖线内侧再留空（外框 + 书脊 inset + 线宽 + 间隙）
            const lv_coord_t left = kCoverSpineInset + kCoverFrameBorder + 4;
            lv_obj_align(badge, LV_ALIGN_TOP_LEFT, left, 8);
        }
    }

    if (reading) {
        lv_obj_set_style_layout(cell, LV_LAYOUT_NONE, 0);
        lv_obj_set_height(cell, cover_h + ReadingCoverCaptionHeight());
        lv_obj_set_style_radius(cell, ReadingX(9), 0);
        lv_obj_set_style_clip_corner(cell, true, 0);
        CreateReadingCoverCaption(cell, info.title, cell_w,
                                  directory ? -1 : Book_CachedProgressX10OrZero(info.path.c_str()), directory);
    } else if (show_title) {
        const lv_font_t* item_font = Book_ItemFont();
        lv_obj_t* title = lv_label_create(cell);
        lv_obj_set_width(title, cell_w);
        lv_obj_set_style_text_font(title, item_font, 0);
        lv_obj_set_style_text_color(title, UiColorForeground(), 0);
        lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
        const std::string clipped = ScreenEllipsizeText(info.title, item_font, cell_w);
        lv_label_set_text(title, clipped.c_str());
        lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    }
    if (long_press_delete) {
        const auto size = reading ? kShelfCheckSize : kShelfCoverCheckSize;
        auto* check = ScreenCreateSelectionCheckbox(cell, size, Book_ItemFont(), false);
        lv_obj_set_style_border_width(check, 2, 0);
        lv_obj_set_style_radius(check, LV_RADIUS_CIRCLE, 0);
        lv_obj_add_flag(check, LV_OBJ_FLAG_FLOATING);
        lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
        if (reading) {
            lv_obj_align(check, LV_ALIGN_TOP_RIGHT, -ReadingX(7), ReadingY(7));
        } else {
            lv_obj_set_pos(check, cell_w - kShelfCoverCheckSize / 2, 0);
        }
    }

    return cell;
}
