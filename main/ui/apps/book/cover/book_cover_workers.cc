#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <dirent.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <lvgl.h>
#include <sys/stat.h>
#include "sysmgmt/power/policy/power_policy.h"
#include "infra/tasks/task_create.h"
#include "infra/storage/sd_paths.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/apps/book/cover/book_cover_workers.h"
#include "assets/lang_config.h"
#include "boards/common/storage/sd_access.h"
#include "business/reader/book_progress_cache.h"
#include "business/reader/list_thumbnail_cache.h"
#include "business/reader/reader.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "business/reader/book_cover_sidecar.h"
#include "ui/apps/book/cover/book_cover_style.h"
#include "ui/apps/book/reader/book_reader_body.h"
#include "business/reader/book_reader_prefs.h"
#include "ui/apps/book/shelf/book_home.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/page_lifecycle.h"

static constexpr size_t kFolderPreviewSlots = 4; // 书架目录预览采用两行两列

struct FolderPreview {
    std::array<std::unique_ptr<RasterImage>, kFolderPreviewSlots> covers; // 按目录顺序显示，缺少封面时保留空位
    int gap;
    int width;
    int height;
};

struct ListCoverDoneMsg {
    size_t target = 0;              // UI 目标表索引，后台不持有控件或像素槽指针。
    RasterImage cover;              // UI 接管的封面像素
    std::unique_ptr<FolderPreview> folder; // 仅阅读主题的目录项需要
    BookInfo info;                  // 后台获取的文件属性，随同代次校验后应用
    bool metadata_ready = false;    // stat 成功后才覆盖现有属性
    bool progress_ready = false;    // 已查询进度，允许更新徽标
};

struct ListCoverItem {
    BookInfo info;      // 当前可见书籍的属性快照
    int max_w = 0;      // 封面目标最大宽度，零表示仅补属性
    int max_h = 0;      // 封面目标最大高度，零表示仅补属性
    size_t target = 0;  // 同一代次中的 UI 目标下标
    ThumbnailFit fit;   // UI 线程确定显示方式，后台只处理像素
    bool directory = false; // 请求文件夹内的四张缩略图
};

struct ListCoverFillWork : ScreenUiCompletion {
    uint32_t token = 0;                // 请求代次，用于丢弃离页或翻页后的结果
    bool load_metadata = false;        // 书架名称页在首帧后补全文件属性
    bool load_progress = false;        // 在 UI 线程快照偏好
    bool refresh_progress = false; // 阅读首页主动更新最近阅读进度，避免整页重建
    std::vector<ListCoverItem> items;  // 当前页可见项，按显示顺序补全
    std::vector<ListCoverDoneMsg> results; // 仅保留当前可见页，整体交给 UI，避免逐图起波
    TaskHandle_t waiter = nullptr; // 一页结果经 UI 接收后才处理下一批，限制在途像素
};

struct ListCoverTarget {
    lv_obj_t* host = nullptr;                  // 仅 UI 访问，DELETE 时清空。
    RasterImage* slot = nullptr;               // 非拥有，须与 host 生命周期一致。
};

static std::mutex s_list_work_mutex;
static ListCoverFillWork* s_list_posted = nullptr;
static TaskHandle_t s_list_task = nullptr;
static uint32_t s_list_targets_token = 0;
static std::vector<ListCoverTarget> s_list_targets;
static void ListCoverHostDeleted(lv_event_t* event) {
    auto* host = static_cast<lv_obj_t*>(lv_event_get_target(event));
    for (auto& target : s_list_targets) {
        if (target.host == host) {
            target.host = nullptr;
            target.slot = nullptr;
        }
    }
}

static void ApplyListCoverImage(lv_obj_t* host, RasterImage& cover) {
    if (host == nullptr || !lv_obj_is_valid(host) || cover.empty()) {
        return;
    }
    cover.BindDsc();
    auto* img = lv_obj_get_child_by_type(host, 0, &lv_image_class);
    if (auto* placeholder = lv_obj_get_child_by_type(host, 0, &lv_label_class)) {
        lv_obj_add_flag(placeholder, LV_OBJ_FLAG_HIDDEN);
    }
    if (img == nullptr) {
        img = lv_image_create(host);
    }
    const auto& shelf = Book_State().shelf;
    if (!shelf.reading_layout || lv_obj_get_screen(host) != shelf.list_scr) {
        StyleBookCoverFrame(host, true);
    }
    lv_image_set_src(img, &cover.dsc);
    EpdSetContentRole(img, EpdContentRole::Cover);
    lv_obj_move_to_index(img, 0);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_center(img);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
}

static bool ApplyFolderPreview(lv_obj_t* host, FolderPreview& preview) try {
    auto& store = Book_State().shelf.shelf_covers;
    store.reserve(store.size() + preview.covers.size());
    bool changed = false;
    for (size_t i = 0; i < preview.covers.size(); ++i) {
        if (!preview.covers[i]) {
            continue;
        }
        if (!changed) {
            lv_obj_clean(host);
        }
        store.push_back(std::move(preview.covers[i]));
        auto* tile = lv_obj_create(host);
        lv_obj_remove_style_all(tile);
        lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(tile, preview.width, preview.height);
        lv_obj_set_pos(tile, preview.gap + (i % 2) * (preview.width + preview.gap),
                       preview.gap + (i / 2) * (preview.height + preview.gap));
        lv_obj_set_style_radius(tile, preview.gap / 2, 0);
        lv_obj_set_style_clip_corner(tile, true, 0);
        ApplyListCoverImage(tile, *store.back());
        changed = true;
    }
    return changed;
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "operation=folder_preview stage=slots result=no_memory fallback=placeholder");
    return false;
}

static void ApplyListCoverBatch(ScreenUiCompletion* completion) {
    std::unique_ptr<ListCoverFillWork> work(static_cast<ListCoverFillWork*>(completion));
    struct NotifyWorker {
        TaskHandle_t waiter;
        ~NotifyWorker() { xTaskNotifyGive(waiter); }
    } notify{work->waiter};
    if (work->token != Book_State().shelf.list_cover_token.load() || work->token != s_list_targets_token) {
        return;
    }
    bool changed = false;
    for (auto& result : work->results) {
        if (result.target >= s_list_targets.size()) {
            continue;
        }
        auto& target = s_list_targets[result.target];
        if (!target.host) {
            continue;
        }
        if (result.folder) {
            changed |= ApplyFolderPreview(target.host, *result.folder);
            continue;
        }
        if (work->load_metadata && result.metadata_ready) {
            ApplyShelfEntryMetadata(result.info, target.host, result.progress_ready);
            changed = true;
        }
        if (target.slot && !result.cover.empty()) {
            *target.slot = std::move(result.cover);
            ApplyListCoverImage(target.host, *target.slot);
            changed = true;
        }
    }
    if (work->refresh_progress) {
        changed |= RefreshReadingHomeProgress();
    }
    if (changed) {
        UiPageLifecycle::MarkDetails(lv_screen_active());
    }
}

static bool LoadListCover(BookInfo& info, int width, int height, ThumbnailFit fit, uint32_t token,
                          RasterImage& cover) {
    if (GetListThumbnail(info.path.c_str(), width, height, info.file_size, info.mtime, cover, fit)) {
        return !cover.empty();
    }
    if (!BookCoverLoader_LoadBookDetailCover(info, width, height, cover, fit) || cover.empty() ||
        token != Book_State().shelf.list_cover_token.load() || SdAccessIsQuiescing()) {
        return false;
    }
    CacheListThumbnail(info.path.c_str(), width, height, info.file_size, info.mtime, cover, fit);
    return true;
}

static std::unique_ptr<FolderPreview> LoadFolderPreview(const ListCoverItem& item, uint32_t token) {
    std::unique_ptr<DIR, decltype(&closedir)> directory(opendir(item.info.path.c_str()), &closedir);
    if (!directory) {
        ESP_LOGW(TAG, "operation=folder_preview stage=open errno=%d fallback=placeholder", errno);
        return {};
    }
    const auto cancelled = [token] {
        return token != Book_State().shelf.list_cover_token.load() || SdAccessIsQuiescing();
    };
    std::array<std::string, kFolderPreviewSlots> paths;
    size_t count = 0;
    unsigned scanned = 0;
    while (count < paths.size() && !cancelled()) {
        errno = 0;
        const auto* entry = readdir(directory.get());
        if (!entry) {
            if (errno) {
                ESP_LOGW(TAG, "operation=folder_preview stage=read errno=%d", errno);
            }
            break;
        }
        if (++scanned % 16 == 0) {
            vTaskDelay(1);
        }
        if (entry->d_type == DT_DIR || entry->d_name[0] == '.' || !SdIsValidFileName(entry->d_name) ||
            DetectFormatByPath(entry->d_name) == BookFormat::kUnknown ||
            item.info.path.size() + 1 + std::strlen(entry->d_name) >= SD_FILE_PATH_CAPACITY) {
            continue;
        }
        paths[count++] = item.info.path + "/" + entry->d_name;
    }
    // 先释放目录句柄，再依次读取书籍与封面旁路，避免占用额外的文件槽。
    directory.reset();
    if (!count || cancelled()) {
        return {};
    }
    auto preview = std::make_unique<FolderPreview>();
    preview->gap = std::max(1, item.max_w / 13);
    preview->width = (item.max_w - 3 * preview->gap) / 2;
    // 下排封面由预览区下沿裁切，标题不覆盖在封面像素上。
    preview->height = item.max_h / 2;
    bool found = false;
    for (size_t i = 0; i < count && !cancelled(); ++i) {
        BookInfo book;
        book.path = std::move(paths[i]);
        struct stat status{};
        if (stat(book.path.c_str(), &status) != 0) {
            ESP_LOGW(TAG, "operation=folder_preview stage=stat errno=%d", errno);
            continue;
        }
        if (!S_ISREG(status.st_mode)) {
            continue;
        }
        book.format = DetectFormatByPath(book.path.c_str());
        book.file_size = status.st_size;
        book.mtime = status.st_mtime;
        auto image = std::make_unique<RasterImage>();
        if (LoadListCover(book, preview->width, preview->height, item.fit, token, *image)) {
            preview->covers[i] = std::move(image);
            found = true;
        }
    }
    if (!found || cancelled()) {
        return {};
    }
    return preview;
}

static void RunListCoverWork(ListCoverFillWork* work) {
    auto& st = Book_State();
    for (auto& item : work->items) {
        if (work->token != st.shelf.list_cover_token.load()) {
            break;
        }
        ListCoverDoneMsg result;
        auto* done = &result;
        try {
            SdAccessTransaction access;
            if (!access || SdAccessIsQuiescing()) {
                break;
            }
            if (item.directory) {
                result.folder = LoadFolderPreview(item, work->token);
                if (result.folder) {
                    result.target = item.target;
                    work->results.push_back(std::move(result));
                }
                continue;
            }
            done->metadata_ready = !work->load_metadata;
            struct stat status{};
            if (work->load_metadata && stat(item.info.path.c_str(), &status) == 0) {
                item.info.file_size = status.st_size;
                item.info.mtime = status.st_mtime;
                done->metadata_ready = true;
            } else if (work->load_metadata) {
                ESP_LOGW(TAG, "visible entry stat failed errno=%d; keep placeholder", errno);
            }
            if (work->token != st.shelf.list_cover_token.load()) {
                break;
            }
            if (done->metadata_ready && work->load_progress) {
                BookSession::ProgressPeek progress;
                if (work->refresh_progress || !BookProgressCacheTryGet(item.info.path.c_str(), progress)) {
                    progress = BookSession::PeekProgress(item.info.path.c_str());
                    BookProgressCacheUpsert(item.info.path.c_str(), progress);
                }
                done->progress_ready = true;
            }
            if (work->token != st.shelf.list_cover_token.load()) {
                break;
            }
            if (done->metadata_ready && item.max_w > 0 && item.max_h > 0) {
                LoadListCover(item.info, item.max_w, item.max_h, item.fit, work->token, done->cover);
            }
            done->info = std::move(item.info);
        } catch (const std::bad_alloc&) {
            ESP_LOGW(TAG, "visible entry allocation failed; keep placeholder");
            continue;
        }
        if (work->token != st.shelf.list_cover_token.load()) {
            break;
        }
        if (!done->metadata_ready && done->cover.empty()) {
            continue;
        }
        done->target = item.target;
        work->results.push_back(std::move(result));
    }
}

static void ListCoverFillWorker(void*) {
    for (;;) {
        std::unique_ptr<ListCoverFillWork> work;
        {
            std::lock_guard<std::mutex> lock(s_list_work_mutex);
            work.reset(s_list_posted);
            s_list_posted = nullptr;
            if (!work) {
                s_list_task = nullptr;
            }
        }
        if (!work) {
            vTaskDeleteWithCaps(nullptr);
            return;
        }
        {
            PowerCpuWorkHold cpu_work;
            RunListCoverWork(work.get());
        }
        work->apply = ApplyListCoverBatch;
        work->waiter = xTaskGetCurrentTaskHandle();
        ScreenCompleteWork(work.release());
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

void EnqueueListCoverFill(const BookInfo& info, int max_w, int max_h, lv_obj_t* host, RasterImage* slot) try {
    if (host == nullptr || info.path.empty() || (slot && (max_w <= 0 || max_h <= 0))) {
        return;
    }
    auto& st = Book_State();
    BookUiState::ListCoverPending p;
    p.info = info;
    p.max_w = max_w;
    p.max_h = max_h;
    p.host = host;
    p.slot = slot;
    st.shelf.list_cover_pending.push_back(std::move(p));
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "cover request allocation failed; keep placeholder");
}

void ScheduleListCoverFill() {
    auto& st = Book_State();
    if (st.shelf.list_cover_pending.empty()) {
        return;
    }
    const uint32_t token = st.shelf.list_cover_token.load();
    if (s_list_targets_token != token) {
        s_list_targets.clear();
        s_list_targets_token = token;
    }
    const size_t previous_targets = s_list_targets.size();
    auto work = std::unique_ptr<ListCoverFillWork>(new (std::nothrow) ListCoverFillWork{});
    if (!work) {
        ESP_LOGW(TAG, "cover batch allocation failed; keep placeholders");
        return;
    }
    work->token = token;
    work->load_metadata = st.shelf.back_root == BookUiState::NavRoot::kShelf && st.shelf.list_scr &&
                          lv_screen_active() == st.shelf.list_scr;
    work->load_progress = work->load_metadata && (st.shelf.reading_layout || BookReaderPrefsShowShelfProgress() != 0);
    work->refresh_progress = st.shelf.back_root == BookUiState::NavRoot::kHome && st.shelf.list_scr &&
                             lv_screen_active() == st.shelf.list_scr;
    work->load_progress |= work->refresh_progress;
    std::unique_ptr<ListCoverFillWork> replaced;
    bool start_failed = false;
    try {
        work->items.reserve(st.shelf.list_cover_pending.size());
        for (const auto& pending : st.shelf.list_cover_pending) {
            size_t target = 0;
            while (target < s_list_targets.size() &&
                   (s_list_targets[target].host != pending.host || s_list_targets[target].slot != pending.slot)) {
                ++target;
            }
            if (target == s_list_targets.size()) {
                s_list_targets.push_back({pending.host, pending.slot});
                lv_obj_add_event_cb(pending.host, ListCoverHostDeleted, LV_EVENT_DELETE, nullptr);
            }
            const bool directory = pending.max_w > 0 && !pending.slot;
            const bool fill = st.shelf.reading_layout && lv_obj_get_screen(pending.host) == st.shelf.list_scr;
            const auto fit = fill ? ThumbnailFit::Cover : ThumbnailFit::Contain;
            work->items.push_back({pending.info, pending.max_w, pending.max_h, target, fit, directory});
        }
        {
            std::lock_guard<std::mutex> lock(s_list_work_mutex);
            if (s_list_posted != nullptr && s_list_posted->token == token) {
                work->items.reserve(work->items.size() + s_list_posted->items.size());
                for (auto& item : s_list_posted->items) {
                    const bool duplicate =
                        std::any_of(work->items.begin(), work->items.end(),
                                    [&](const ListCoverItem& current) { return current.target == item.target; });
                    if (!duplicate) {
                        work->items.push_back(std::move(item));
                    }
                }
            }
            work->results.reserve(work->items.size());
            replaced.reset(s_list_posted);
            s_list_posted = work.release();
            st.shelf.list_cover_pending.clear();
            if (s_list_task == nullptr &&
                (FirmwareCreateTask(ListCoverFillWorker, "list_cover", kListCoverWorkerStack, nullptr,
                                                tskIDLE_PRIORITY + 1, &s_list_task, 0,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)) {
                s_list_task = nullptr;
                work.reset(s_list_posted);
                s_list_posted = nullptr;
                start_failed = true;
            }
        }
        if (start_failed) {
            ESP_LOGW(TAG, "list_cover task failed; keep placeholders");
        }
    } catch (const std::bad_alloc&) {
        s_list_targets.resize(previous_targets);
        ESP_LOGW(TAG, "cover batch allocation failed; keep placeholders");
    }
}
