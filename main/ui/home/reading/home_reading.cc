#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <esp_log.h>
#include <lvgl.h>
#include <sys/stat.h>
#include "src/misc/cache/instance/lv_image_cache.h"
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "assets/lang_reading.h"
#include "assets/lang_screen.h"
#include "boards/common/storage/sd_access.h"
#include "boards/common/storage/sd_directory_page.h"
#include "business/reader/book_cover_sidecar.h"
#include "business/reader/book_home_snapshot.h"
#include "business/reader/book_library.h"
#include "business/reader/book_progress_cache.h"
#include "business/reader/ebook_document.h"
#include "business/reader/epub_document.h"
#include "business/reader/list_thumbnail_cache.h"
#include "business/reader/reader_types.h"
#include "infra/diagnostics/firmware_memory.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/application_ui.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/storage_error_text.h"
#include "ui/home/reading/home_reading.h"
#include "ui/common/widgets/reading_assets.h"
#include "ui/home/reading/reading_nav.h"

static constexpr const char* TAG = "ReadingHome";
static constexpr int kCoverWidth = ReadingX(176);
static constexpr int kCoverHeight = ReadingY(253);
static constexpr int kShelfSlots = 3;
static constexpr int kShelfWidth = ReadingX(179);
static constexpr int kShelfHeight = ReadingY(260);
static constexpr int kCardPadding = ReadingX(30);
static constexpr int kInfoLeft = ReadingX(235);
static constexpr int kButtonWidth = kScreenListContentWidth - kInfoLeft - kCardPadding;
static constexpr int kStatsWidth = (kScreenListContentWidth - ReadingX(28)) / 2;
static constexpr int kButtonHeight = ReadingY(63);

struct ReadingHomeBook {
    BookInfo info;
    std::vector<uint8_t> cover_pixels; // 卡片独占像素，展示时不修改书架缓存
    lv_image_dsc_t cover{}; // 普通封面使用 L8，当前封面有外部留白时使用 AL88
    int progress = -1; // 阅读进度，千分比
};

struct ReadingHomeLoad {
    std::atomic<bool> cancel{false};
    std::atomic<bool> done{false};
    std::array<std::unique_ptr<ReadingHomeBook>, 1 + kShelfSlots> books;
    StorageError error;
};

struct ReadingHomeView {
    lv_obj_t* card = nullptr;
    lv_obj_t* shelf = nullptr;
    lv_obj_t* stats[2] = {};
    std::shared_ptr<ReadingHomeLoad> load;
    uint32_t revision = 0;
    StorageErrorCode storage = StorageErrorCode::None;
    bool refresh = true;
    bool probing = false;
    bool saving = false;
    bool has_recent = false;
    time_t minute = -1;
    uint32_t today = UINT32_MAX;
    uint32_t week = UINT32_MAX;
    uint32_t total = UINT32_MAX;
    int finished = -1;
};

static UiPageLifecycle s_page;
static SdDirectoryPage s_library;
static ReadingHomeView s_home;

static lv_obj_t* Panel(lv_obj_t* parent, int x, int y, int w, int h) {
    auto* panel = lv_obj_create(parent);
    lv_obj_remove_style_all(panel);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, w, h);
    return panel;
}

static void Fill(lv_obj_t* panel, lv_color_t color, int radius) {
    lv_obj_set_style_bg_color(panel, color, 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(panel, radius, 0);
}

static void BindClick(lv_obj_t* panel, lv_event_cb_t action, void* data = nullptr) {
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(panel);
    lv_obj_add_event_cb(panel, action, LV_EVENT_CLICKED, data);
}

static lv_obj_t* Action(lv_obj_t* parent, const char* text) {
    auto* button = Panel(parent, kInfoLeft, ReadingY(220), kButtonWidth, kButtonHeight);
    Fill(button, UiColorForeground(), LV_RADIUS_CIRCLE);
    auto* label = ReadingLine(button, text, UiFontRole::CaptionEmphasis, 0, 0, kButtonWidth, kButtonHeight,
                              LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_text_color(label, UiColorBackground(), 0);
    return button;
}

static void OpenShelf(lv_event_t*) {
    ReadingOpenShelf();
}

static void OpenTransfer(lv_event_t*) {
    UiOpenApp(UiAppId::Cloud);
}

static void ShowHint(const char* hint, lv_event_cb_t action = OpenShelf) {
    lv_obj_clean(s_home.card);
    auto* label = lv_label_create(s_home.card);
    lv_label_set_text(label, hint);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    const int height = ReadingY(163);
    ScreenFitLabel(label, kButtonWidth, height, UiFont(UiFontRole::Caption));
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, kInfoLeft, -ReadingY(39));
    if (!action) {
        return;
    }
    auto* slot = Panel(s_home.card, kCardPadding, ReadingY(30), kCoverWidth, kCoverHeight);
    Fill(slot, UiColorBackground(), ReadingX(12));
    auto* plus = ReadingImage(slot, kReadingPlus);
    lv_obj_center(plus);
    auto* button = Action(s_home.card, action == OpenTransfer ? LangString_READING_UPLOAD : LangString_READING_OPEN_SHELF);
    BindClick(button, action);
    BindClick(slot, action);
}

static void OnRecentClicked(lv_event_t* event) {
    auto* book = static_cast<ReadingHomeBook*>(lv_event_get_user_data(event));
    ReadingOpenRecent(book->info.path);
}

static void OnRecentDeleted(lv_event_t* event) {
    auto* book = static_cast<ReadingHomeBook*>(lv_event_get_user_data(event));
    if (book->cover.data) {
        lv_image_cache_drop(&book->cover);
    }
    delete book;
}

static void ShowCover(lv_obj_t* parent, std::unique_ptr<ReadingHomeBook> book, int w, int h, lv_obj_t* target) {
    if (!book->cover.data) {
        ReadingLine(parent, FormatLabel(book->info.format), UiFontRole::Caption, 0, 0, w, h, LV_TEXT_ALIGN_CENTER);
    } else {
        auto* image = lv_image_create(parent);
        const bool current = parent == target;
        lv_image_set_src(image, &book->cover);
        EpdSetContentRole(image, EpdContentRole::Cover);
        lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(image, current ? LV_ALIGN_LEFT_MID : LV_ALIGN_CENTER, 0, 0);
    }
    BindClick(target, OnRecentClicked, book.get());
    lv_obj_add_event_cb(parent, OnRecentDeleted, LV_EVENT_DELETE, book.release());
}

static void ShowCurrent(std::unique_ptr<ReadingHomeBook> book) {
    lv_obj_clean(s_home.card);
    auto* info = Panel(s_home.card, kInfoLeft, ReadingY(30), kButtonWidth, ReadingY(188));
    const auto* font = UiFont(UiFontRole::Caption);
    const int badge_w = ScreenMeasureTextWidth(font, LangString_READING_ACTIVE) + ReadingX(24);
    const int badge_h = font->line_height + ReadingY(8);
    auto* badge = Panel(info, kButtonWidth - badge_w, ReadingY(11), badge_w, badge_h);
    Fill(badge, UiColorForeground(), LV_RADIUS_CIRCLE);
    auto* active = ReadingLine(badge, LangString_READING_ACTIVE, UiFontRole::Caption, 0, 0, badge_w, badge_h,
                               LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_text_color(active, UiColorBackground(), 0);
    const int name_w = kButtonWidth - badge_w - ReadingX(10);
    const auto& path = book->info.path;
    const auto title = TruncateFilenameKeepExt(path.substr(path.find_last_of('/') + 1),
                                               UiFont(UiFontRole::CaptionEmphasis), name_w);
    ReadingLine(info, title.c_str(), UiFontRole::CaptionEmphasis, 0, ReadingY(11), name_w, badge_h);
    if (!book->info.author.empty()) {
        ReadingLine(info, book->info.author.c_str(), UiFontRole::Caption, 0, ReadingY(55), kButtonWidth, ReadingY(30));
    }
    const int bar_h = ReadingY(10);
    auto* track = Panel(info, 0, ReadingY(128), kButtonWidth, bar_h);
    Fill(track, UiColorBackground(), LV_RADIUS_CIRCLE);
    if (book->progress > 0) {
        const int filled = std::max(1, book->progress * kButtonWidth / 1000);
        Fill(Panel(track, 0, 0, filled, bar_h), UiColorForeground(), LV_RADIUS_CIRCLE);
    }
    if (book->progress >= 0) {
        char text[48];
        std::snprintf(text, sizeof(text), LangString_BOOK_READ_PCT_FMT, book->progress / 10, book->progress % 10);
        ReadingLine(info, text, UiFontRole::Caption, 0, ReadingY(146), kButtonWidth, ReadingY(28));
    }
    BindClick(Action(s_home.card, LangString_BOOK_CONTINUE), OnRecentClicked, book.get());
    auto* slot = Panel(s_home.card, kCardPadding, ReadingY(30), kCoverWidth, kCoverHeight);
    lv_obj_set_style_radius(slot, ReadingX(10), 0);
    lv_obj_set_style_clip_corner(slot, true, 0);
    ShowCover(slot, std::move(book), kCoverWidth, kCoverHeight, slot);
}

static void ShowRecent(ReadingHomeLoad* load) {
    const bool available = load && load->books[1];
    if (!available && !s_home.has_recent && lv_obj_get_child_count(s_home.shelf)) {
        return;
    }
    s_home.has_recent = available;
    lv_obj_clean(s_home.shelf);
    for (int i = 0; i < kShelfSlots; ++i) {
        const int x = i * (kScreenListContentWidth - kShelfWidth) / (kShelfSlots - 1);
        auto* card = Panel(s_home.shelf, x, ReadingY(21), kShelfWidth, kShelfHeight);
        lv_obj_set_style_radius(card, ReadingX(10), 0);
        if (!load || !load->books[i + 1]) {
            ReadingSetSurface(card);
            ReadingLine(card, LangString_READING_EMPTY, UiFontRole::Caption, 0, 0, kShelfWidth, kShelfHeight,
                        LV_TEXT_ALIGN_CENTER);
            continue;
        }
        auto book = std::move(load->books[i + 1]);
        lv_obj_set_style_clip_corner(card, true, 0);
        const int height = kShelfHeight - ReadingCoverCaptionHeight();
        auto* slot = Panel(card, 0, 0, kShelfWidth, height);
        Fill(slot, UiColorBackground(), ReadingX(10));
        CreateReadingCoverCaption(card, book->info.title, kShelfWidth, book->progress);
        ShowCover(slot, std::move(book), kShelfWidth, height, card);
    }
}

static const char* FormatDuration(uint32_t seconds, char* value, size_t capacity) {
    if (seconds == UINT32_MAX) {
        std::snprintf(value, capacity, "--");
        return "";
    }
    if (seconds < 60000) {
        std::snprintf(value, capacity, "%u", unsigned(seconds / 60));
        return LangString_READING_MINUTES;
    }
    std::snprintf(value, capacity, "%.1f", seconds / 3600.0);
    return LangString_READING_HOURS;
}

static void ShowStats(lv_obj_t* panel, uint32_t seconds, bool today) {
    lv_obj_clean(panel);
    const auto* font = UiFont(UiFontRole::Caption);
    const auto* large = UiFont(UiFontRole::LargeEmphasis);
    const char* caption = today ? LangString_BOOK_WEEK_DURATION : LangString_BOOK_FINISHED;
    char value[16];
    const char* unit = FormatDuration(seconds, value, sizeof(value));
    const int value_w = ScreenMeasureTextWidth(large, value);
    const int unit_w = ScreenMeasureTextWidth(font, unit);
    const int caption_w = ScreenMeasureTextWidth(font, caption);
    // 左右两列共用底行，较长的时长优先利用卡片两侧的留白。
    const int unit_gap = ReadingX(2);
    const int left_w = value_w + unit_gap + unit_w;
    const int spare = kStatsWidth - left_w - ReadingX(6) - caption_w;
    const int pad = std::clamp(spare / 2, ReadingX(6), ReadingX(22));
    const int width = kStatsWidth - 2 * pad;
    ReadingLine(panel, today ? LangString_READING_TODAY : LangString_READING_TOTAL, UiFontRole::TitleEmphasis,
                pad, ReadingY(16), width, ReadingY(37));

    const int bottom_y = ReadingY(89);
    const int baseline = bottom_y + font->line_height - font->base_line;
    const int number_y = baseline - large->line_height + large->base_line;
    ReadingLine(panel, value, UiFontRole::LargeEmphasis, pad, number_y, value_w, large->line_height);
    if (unit_w > 0) {
        ReadingLine(panel, unit, UiFontRole::Caption, pad + value_w + unit_gap, bottom_y, unit_w, font->line_height);
    }

    char secondary[32] = "--";
    if (today && s_home.week != UINT32_MAX) {
        const char* week_unit = FormatDuration(s_home.week, value, sizeof(value));
        std::snprintf(secondary, sizeof(secondary), "%s %s", value, week_unit);
    } else if (!today && s_home.finished >= 0) {
        std::snprintf(secondary, sizeof(secondary), LangString_BOOK_COUNT_FMT, s_home.finished);
    }
    const int right_w = std::min(caption_w, std::max(1, width - left_w));
    ReadingLine(panel, secondary, UiFontRole::Caption, pad, bottom_y - font->line_height - 1, width, font->line_height,
                LV_TEXT_ALIGN_RIGHT);
    ReadingLine(panel, caption, UiFontRole::Caption, kStatsWidth - pad - right_w, bottom_y, right_w, font->line_height,
                LV_TEXT_ALIGN_RIGHT);
}

static void UpdateStats(time_t now) {
    const auto week = BookHomeSnapshotLoadWeekStats(now);
    const auto aggregate = BookHomeSnapshotLoadAggregateStats();
    tm local{};
    const bool dated = week.valid && localtime_r(&now, &local);
    const uint32_t today = dated ? week.seconds[(local.tm_wday + 6) % 7] : UINT32_MAX;
    const uint32_t weekly = dated ? week.total_seconds : UINT32_MAX;
    const uint32_t total = aggregate.valid ? aggregate.total_seconds : 0;
    const int finished = aggregate.valid ? aggregate.finished_count : 0;
    if (s_home.minute < 0 || s_home.today != today || s_home.week != weekly) {
        s_home.today = today;
        s_home.week = weekly;
        ShowStats(s_home.stats[0], today, true);
    }
    if (s_home.minute < 0 || s_home.total != total || s_home.finished != finished) {
        s_home.total = total;
        s_home.finished = finished;
        ShowStats(s_home.stats[1], total, false);
    }
    s_home.minute = now / 60;
}

// 旁路封面不包含作者。仅首页当前书需补取元数据，不解析 EPUB 目录或正文。
static void LoadCurrentAuthor(BookInfo& info) {
    if (info.format == BookFormat::kEpub) {
        EpubDocument doc;
        if (doc.Open(info.path.c_str(), false)) {
            info.author = doc.Author();
        } else {
            ESP_LOGW(TAG, "operation=author format=epub result=unavailable");
        }
    } else if (info.format == BookFormat::kEbook) {
        EbookDocument doc;
        if (doc.Open(info.path.c_str())) {
            info.author = doc.Author();
        } else {
            ESP_LOGW(TAG, "operation=author format=ebook result=unavailable");
        }
    }
}

static void PrepareHomeCover(ReadingHomeBook& book, RasterImage& source, bool current) {
    const int width = source.width;
    const int height = source.height;
    auto& pixels = book.cover_pixels;
    book.cover = source.dsc;
    pixels = std::move(source.pixels);
    book.cover.data = pixels.data();
    if (!current || width > kCoverWidth || height > kCoverHeight) {
        return;
    }
    const int count = width * height;

    // 仅处理有近白色外角的缩略图，保留普通封面的白字和画面高光。
    constexpr uint8_t paper = 245;
    if (pixels.front() < paper && pixels[width - 1] < paper &&
        pixels[count - width] < paper && pixels.back() < paper) {
        return;
    }

    FirmwareMemoryDemand demand(2 * count);
    try {
        pixels.resize(2 * count);
    } catch (const std::bad_alloc&) {
        ESP_LOGW(TAG, "operation=cover_margin stage=allocate bytes=%d fallback=opaque", 2 * count);
        return;
    }
    // 从后向前扩展为灰度和透明度交错的像素，避免保留第二份缩略图。
    for (int i = count - 1; i >= 0; --i) {
        pixels[2 * i] = pixels[i];
        pixels[2 * i + 1] = LV_OPA_COVER;
    }
    // 从四边向内扫描，遇到封面轮廓即停止，避免把书名和内部白色图案一起抠除。
    const auto clear_margin = [&](int pos, int step, int length) {
        for (int i = 0; i < length && pixels[2 * pos] >= paper; ++i) {
            pixels[2 * pos + 1] = LV_OPA_TRANSP;
            pos += step;
        }
    };
    for (int y = 0; y < height; ++y) {
        clear_margin(y * width, 1, width);
        clear_margin(y * width + width - 1, -1, width);
    }
    for (int x = 0; x < width; ++x) {
        clear_margin(x, width, height);
        clear_margin(count - width + x, -width, height);
    }
    book.cover.header.cf = LV_COLOR_FORMAT_AL88;
    book.cover.header.stride = width * 2;
    book.cover.data_size = pixels.size();
    book.cover.data = pixels.data();
}

static void LoadRecent(ReadingHomeLoad& load, int shelf_h) try {
    std::vector<std::string> paths;
    BookHomeSnapshotLoadRecentAbsPaths(paths);
    size_t count = 0;
    for (const auto& path : paths) {
        if (load.cancel.load() || SdAccessIsQuiescing() || count == load.books.size()) {
            break;
        }
        if (std::any_of(load.books.begin(), load.books.begin() + count,
                        [&path](const auto& entry) { return entry->info.path == path; })) {
            continue;
        }
        SdAccessTransaction access;
        if (!access) {
            load.error = access.Error();
            if (!SdAccessIsQuiescing()) {
                LogStorageError(TAG, load.error);
            }
            break;
        }
        struct stat st{};
        if (stat(path.c_str(), &st) != 0) {
            if (errno != ENOENT) {
                load.error = StorageErrorFromErrno(StorageStage::Stat, errno);
                LogStorageError(TAG, load.error);
            }
            continue;
        }
        const auto format = DetectFormatByPath(path.c_str());
        if (!S_ISREG(st.st_mode) || format == BookFormat::kUnknown) {
            continue;
        }
        auto book = std::make_unique<ReadingHomeBook>();
        auto& info = book->info;
        info.path = path;
        info.format = format;
        info.file_size = st.st_size;
        info.mtime = st.st_mtime;
        const auto progress = BookSession::PeekProgress(path.c_str());
        BookProgressCacheUpsert(path.c_str(), progress);
        book->progress = progress.progress_x10;
        const int w = count ? kShelfWidth : kCoverWidth;
        const int h = count ? shelf_h : kCoverHeight;
        RasterImage cover;
        const auto fit = count ? ThumbnailFit::Cover : ThumbnailFit::Contain;
        if (!GetListThumbnail(path.c_str(), w, h, info.file_size, info.mtime, cover, fit) &&
            !BookCoverLoader_LoadBookDetailCover(info, w, h, cover, fit, &load.cancel) && !load.cancel.load() &&
            !ListThumbnailUnavailable(path.c_str(), info.file_size, info.mtime)) {
            ESP_LOGW(TAG, "operation=cover slot=%u format=%u result=placeholder", unsigned(count), unsigned(format));
        }
        if (load.cancel.load() || SdAccessIsQuiescing()) {
            break;
        }
        if (!cover.empty()) {
            PrepareHomeCover(*book, cover, count == 0);
        }
        if (!count && info.author.empty() && info.title.empty()) {
            LoadCurrentAuthor(info);
        }
        if (info.title.empty()) {
            info.title = TitleFromPath(path.c_str());
        }
        load.books[count++] = std::move(book);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=load_recent result=no_memory");
    load.error = {StorageErrorCode::NoMemory, StorageStage::Read};
}

static void CancelLoad() {
    if (s_home.load) {
        s_home.load->cancel.store(true);
        s_home.load.reset();
    }
    if (s_home.probing) {
        s_library.Cancel();
        s_home.probing = false;
    }
    s_home.refresh = true;
}

static void ProbeLibrary() {
    // 没有有效的最近记录时，递归检查文件名，找到第一本书即结束。
    s_library.Request({kDefaultBooksDir}, [](const char* path, bool directory) {
        return !directory && DetectFormatByPath(path) != BookFormat::kUnknown;
    }, 0, 1, true, nullptr, true, {}, true, {}, SdDirectoryPage::EntryPolicy::SinglePage);
    s_home.probing = true;
}

static void RequestBooks(const StorageError& storage, uint32_t revision) try {
    CancelLoad();
    s_home.refresh = false;
    s_home.storage = storage.code;
    s_home.revision = revision;
    if (storage) {
        ShowHint(StorageErrorText(storage), nullptr);
        ShowRecent(nullptr);
        return;
    }
    if (BookHomeSnapshotLoadLatestAbsPath().empty()) {
        ShowRecent(nullptr);
        ProbeLibrary();
        return;
    }
    const int shelf_h = kShelfHeight - ReadingCoverCaptionHeight();
    auto load = std::make_shared<ReadingHomeLoad>();
    if (TaskExecutor::Schedule([load, shelf_h] {
            LoadRecent(*load, shelf_h);
            load->done.store(true, std::memory_order_release);
        }, TaskDomain::Image)) {
        s_home.load = std::move(load);
    } else {
        ShowHint(LangString_COMMON_MEMORY_RETRY);
        ShowRecent(nullptr);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=load_recent stage=prepare result=no_memory");
    ShowHint(LangString_COMMON_MEMORY_RETRY);
    ShowRecent(nullptr);
}

static void PollBooks() {
    if (s_home.load && s_home.load->done.load(std::memory_order_acquire)) {
        auto load = std::move(s_home.load);
        if (load->books[0]) {
            ShowCurrent(std::move(load->books[0]));
        } else if (load->error) {
            ShowHint(StorageErrorText(load->error));
        } else {
            ProbeLibrary();
        }
        ShowRecent(load.get());
        UiPageLifecycle::MarkDetails(s_home.card);
    }
    if (!s_home.probing) {
        return;
    }
    SdDirectoryPage::Result result;
    bool waiting = false;
    if (!s_library.Poll(result, &waiting)) {
        s_home.refresh = !waiting;
        return;
    }
    s_library.Cancel();
    s_home.probing = false;
    if (!result.ok) {
        ShowHint(StorageErrorText(result.error));
    } else if (result.entries.empty()) {
        ShowHint(LangString_READING_UPLOAD_HINT, OpenTransfer);
    } else {
        ShowHint(LangString_READING_SHELF_HINT);
    }
    UiPageLifecycle::MarkDetails(s_home.card);
}

static void PollHome() {
    const auto storage = SdAccessStatus();
    const auto revision = BookLibraryRevision();
    const bool saving = s_home.saving && BookSession::ProgressWritesPending();
    const bool changed = s_home.refresh || revision != s_home.revision || storage.code != s_home.storage ||
                         (s_home.saving && !saving);
    const time_t now = std::time(nullptr);
    const bool completed = s_home.load && s_home.load->done.load(std::memory_order_acquire);
    if (!changed && !completed && !s_home.probing && now / 60 == s_home.minute) {
        return;
    }
    if (!EpdTryBeginUiRender()) {
        return;
    }
    struct RenderGuard {
        ~RenderGuard() { EpdEndUiRender(); }
    } guard;
    s_home.saving = saving;
    if (now / 60 != s_home.minute || (changed && !s_home.refresh)) {
        UpdateStats(now);
    }
    if (changed) {
        RequestBooks(storage, revision);
    }
    PollBooks();
}

void HomeReadingBuild(lv_obj_t* screen) {
    CancelLoad();
    s_home = {};
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    const int page_height = LV_VER_RES - kReadingNavigationHeight;
    auto* root = Panel(screen, 0, 0, DISPLAY_CONTENT_W, page_height);
    // 竹叶延伸到透明状态栏下方，网络和电池控件保留在顶层。
    lv_obj_move_to_index(root, 0);
    EpdSetContentRole(root, EpdContentRole::UiAntialias);
    constexpr int card_top = ReadingY(239);
    s_home.card = Panel(root, kScreenListSideInset, card_top, kScreenListContentWidth, ReadingY(313));
    ReadingSetSurface(s_home.card);
    lv_obj_set_style_radius(s_home.card, ReadingX(20), 0);
    ShowHint(LangString_BOOK_LOADING, nullptr);
    lv_obj_set_pos(ReadingImage(root, kReadingLandscape), kScreenListSideInset, card_top - kReadingLandscape.header.h);
    lv_obj_set_pos(ReadingImage(root, kReadingBamboo), ReadingX(466), -ReadingY(32));

    for (int i = 0; i < 2; ++i) {
        const int x = kScreenListSideInset + i * (kScreenListContentWidth - kStatsWidth);
        s_home.stats[i] = Panel(root, x, ReadingY(581), kStatsWidth, ReadingY(133));
        ReadingSetSurface(s_home.stats[i]);
        lv_obj_set_style_radius(s_home.stats[i], ReadingX(20), 0);
    }
    UpdateStats(std::time(nullptr));
    auto* header = Panel(root, kScreenListSideInset, ReadingY(733), kScreenListContentWidth, ReadingY(75));
    ReadingLine(header, LangString_BOOK_SHELF_TITLE, UiFontRole::TitleEmphasis, 0, 0, ReadingX(440), ReadingY(75));
    ReadingLine(header, LangString_READING_MORE, UiFontRole::Caption,
                kScreenListContentWidth - ReadingX(138), 0, ReadingX(115), ReadingY(75), LV_TEXT_ALIGN_RIGHT);
    lv_obj_align(ReadingImage(header, kReadingMore), LV_ALIGN_RIGHT_MID, 0, 0);
    BindClick(header, OpenShelf);
    s_home.shelf = Panel(root, kScreenListSideInset, ReadingY(795), kScreenListContentWidth, page_height - ReadingY(795));
    ShowRecent(nullptr);

    s_home.saving = BookSession::ProgressWritesPending();
    s_page.Bind(screen, {PollHome, [](UiPagePowerEvent event) {
        if (event == UiPagePowerEvent::PauseViews) {
            CancelLoad();
        }
    }, CancelLoad, 160});
    PollHome();
}
