#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <numeric>
#include <string>
#include <utility>
#include <vector>
#include <strings.h>
#include <esp_log.h>
#include "ui/apps/files/files_screen.h"
#include "assets/lang_config.h"
#include "assets/lang_network.h"
#include "assets/lang_screen.h"
#include "boards/common/board/board.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "boards/common/storage/sd_access.h"
#include "boards/common/storage/sd_directory_page.h"
#include "business/transfer/sd_files.h"
#include "infra/diagnostics/firmware_memory.h"
#include "infra/storage/sd_paths.h"
#include "infra/storage/file_size.h"
#include "sysmgmt/system_notice.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/common/drawing/display.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/input/vk_page_repeat.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/fixed_footer.h"
#include "ui/common/widgets/ime/zh_CN/screen_pinyin_input.h"
#include "ui/common/widgets/screen_breadcrumb.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_search_field.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/storage_error_text.h"

static constexpr lv_coord_t kRowH = UiSy(52);
static constexpr lv_coord_t kCheck = UiSx(24);
static constexpr lv_coord_t kGap = UiSx(10);
static constexpr lv_coord_t kActionPad = UiSx(12);
static constexpr lv_coord_t kFooterInset = UiSx(8);
static constexpr lv_coord_t kMoreW = UiSx(44);
static constexpr int kDirectoryBatchSize = 128;  // 单次后台读取量，按游标连续读取到目录末尾
static const char* TAG = "FilesScreen";

enum class FilesMode : uint8_t { Browse, Select, Move };
enum class FilesOp : uint8_t { Make, Rename, Move, Delete, Sort };
enum class FilesSort : uint8_t { Name, ModifiedTime, Type, SizeDescending, SizeAscending };

struct FilesRow {
    std::string label;  // 相对于当前目录的路径，搜索结果保留子目录
    int64_t mtime;
    size_t size;
    uint16_t name_offset;
    bool directory;
    bool selected = false;

    const char* Name() const {
        return label.c_str() + name_offset;
    }
};

struct FilesSortContext {
    const std::vector<FilesRow>& rows;
    FilesSort sort;
};

struct FilesJob : ScreenUiCompletion {
    uint32_t generation = 0;
    unsigned mount_generation = 0;
    FilesOp op = FilesOp::Make;
    std::string path;
    std::string extra;
    std::vector<std::string> paths;
    std::vector<uint8_t> recursive;
    SdFileStatus status = SdFileStatus::Failed;
    uint32_t deleted = 0;
    int moved = 0;
    int conflicts = 0;
    FilesSort sort = FilesSort::Name;
    std::vector<FilesRow> rows;
    std::vector<int> order;
};

static UiPageLifecycle s_page;
static UiModal s_name_modal;
static ScreenBusyDialog s_busy_dialog;
static ScreenFixedFooter s_frame;
static ScreenSearchField s_search;
static SdDirectoryPage s_directory;
static unsigned s_mount_generation = 0;
static std::shared_ptr<const SdCapacityResult> s_capacity;
static lv_obj_t* s_screen = nullptr;
static ScreenBreadcrumb s_breadcrumb;
static lv_obj_t* s_selection_status = nullptr;
static lv_obj_t* s_directory_menu_button = nullptr;
static lv_obj_t* s_search_row = nullptr;
static lv_obj_t* s_name_layer = nullptr;
static lv_obj_t* s_input = nullptr;
static bool s_busy = false;
static bool s_loading = false;
static FilesMode s_mode = FilesMode::Browse;
static std::string s_path = SD_MOUNT_POINT;
static std::string s_query;
static bool s_selection_status_active = false;
static std::vector<std::string> s_move_paths;
static bool s_batch_move = false;
static std::vector<FilesRow> s_rows;
static std::vector<int> s_order;
static int s_directory_count = 0;
static const char* s_list_note = nullptr;
static int s_page_index = 0;
static int s_rename_index = -1;
static bool s_cap_ok = false;
static FilesSort s_sort = FilesSort::Name;
static uint64_t s_total = 0;
static uint64_t s_free = 0;

static void Reload();
static void Rebuild();
static void RefreshFooter();
static void RefreshSelection();
static void ScheduleSort(FilesSort sort);
static void SortRows(const std::vector<FilesRow>& rows, std::vector<int>& indices, FilesSort sort);
static void SelectSort(FilesSort sort);
static bool TurnPage(int delta);

static bool AtRoot() {
    return s_path == SD_MOUNT_POINT;
}

static std::string ParentPath(const std::string& path) {
    const auto slash = path.rfind('/');
    if (slash == std::string::npos || slash < std::strlen(SD_MOUNT_POINT)) {
        return SD_MOUNT_POINT;
    }
    return path.substr(0, slash);
}

static std::string RowPath(const FilesRow& row) {
    return s_path + "/" + row.label;
}

static const char* FileType(const char* name) {
    const char* dot = std::strrchr(name, '.');
    return dot && dot != name && dot[1] ? dot + 1 : "";
}

static lv_obj_t* MakeMoreButton(lv_obj_t* parent, lv_coord_t height, lv_event_cb_t callback, intptr_t index = 0) {
    auto* button = ScreenCreateOutlineButton(parent, nullptr, kMoreW, height, callback, index);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    ScreenAddVerticalMenuDots(button);
    return button;
}

static void SetMoreButtonVisible(lv_obj_t* button, bool visible) {
    // 保留菜单占位，切换多选时不改变路径和文件名的可用宽度。
    if (lv_obj_has_flag(button, LV_OBJ_FLAG_CLICKABLE) != visible) {
        lv_obj_set_flag(button, LV_OBJ_FLAG_CLICKABLE, visible);
        lv_obj_set_style_opa(button, visible ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static const char* StatusText(FilesOp op, SdFileStatus status) {
    switch (status) {
        case SdFileStatus::Ok:
            return nullptr;
        case SdFileStatus::NotReady:
            return LangString_SETTINGS_STORAGE_USB_HINT_NO_SD;
        case SdFileStatus::Busy:
            return LangString_TRANSFER_PATH_BUSY;
        case SdFileStatus::Exists:
            return LangString_TRANSFER_EXISTS;
        case SdFileStatus::Invalid:
            return op == FilesOp::Move ? LangString_TRANSFER_MOVE_SELF
                                        : LangString_FILES_NAME_INVALID;
        case SdFileStatus::Missing:
        case SdFileStatus::Failed:
            if (op == FilesOp::Make) {
                return LangString_TRANSFER_CREATE_FAILED;
            }
            if (op == FilesOp::Rename) {
                return LangString_TRANSFER_RENAME_FAILED;
            }
            if (op == FilesOp::Move) {
                return LangString_TRANSFER_MOVE_FAILED;
            }
            if (op == FilesOp::Delete) {
                return LangString_TRANSFER_DELETE_PARTIAL;
            }
            return LangString_TRANSFER_DIRECTORY_FAILED;
        case SdFileStatus::Partial:
            return LangString_TRANSFER_DELETE_PARTIAL;
        case SdFileStatus::Memory:
            return LangString_COMMON_MEMORY_RETRY;
    }
    return LangString_TRANSFER_DIRECTORY_FAILED;
}

static bool AcceptedName(const std::string& name) {
    if (name.size() > SD_FILE_NAME_MAX_BYTES) {
        ScreenShowToast(LangString_FILES_NAME_TOO_LONG);
        return false;
    }
    if (!SdFileIsValidName(name.c_str())) {
        ScreenShowToast(LangString_FILES_NAME_INVALID);
        return false;
    }
    return true;
}

static void ResetList(const char* note) {
    std::vector<FilesRow>().swap(s_rows);
    std::vector<int>().swap(s_order);
    s_directory_count = 0;
    s_list_note = note;
}

static bool EntryAllowed(const char* path, bool) {
    const char* base = std::strrchr(path, '/');
    return !SdFileIsTransferName(base ? base + 1 : path);
}

static void CancelListing() {
    if (s_loading) {
        s_directory.Cancel();
        s_busy = false;
        s_loading = false;
    }
}

static void ClearSearch() {
    CancelListing();
    if (!s_query.empty()) {
        s_query.clear();
        s_search.SetQuery("");
    }
}

static void RequestBatch(int batch) {
    s_directory.Request({s_path}, EntryAllowed, batch, kDirectoryBatchSize, batch == 0, nullptr, false,
                        s_query, !s_query.empty(), {}, SdDirectoryPage::EntryPolicy::FileManager);
}

static void Reload() {
    if (s_screen == nullptr || s_busy) {
        return;
    }
    ResetList(nullptr);
    const unsigned previous_mount = s_mount_generation;
    s_mount_generation = SdAccessMountGeneration();
    if (previous_mount != s_mount_generation && s_mode == FilesMode::Move) {
        s_move_paths.clear();
        s_batch_move = false;
        s_mode = FilesMode::Browse;
        ScreenShowToast(LangString_TRANSFER_MOVE_FAILED);
    }
    s_capacity = SdCardManager::GetInstance().QueryCapacityAsync();
    if (!s_capacity || s_mount_generation != previous_mount) {
        s_cap_ok = false;
    }
    s_busy = true;
    s_loading = true;
    try {
        RequestBatch(0);
    } catch (const std::bad_alloc&) {
        CancelListing();
        s_list_note = LangString_COMMON_MEMORY_RETRY;
    }
    Rebuild();
}

static void AppendEntries(const std::vector<SdDirectoryPage::Entry>& entries) {
    const size_t prefix = s_path.size() + 1;
    const size_t count = s_rows.size() + entries.size();
    const size_t capacity = count > s_rows.capacity()
        ? std::max(count, s_rows.capacity() + s_rows.capacity() / 2) : 0;
    size_t working = count * sizeof(int);
    for (const auto& entry : entries) {
        working += entry.path.size() - prefix + 1;
    }
    if (!FirmwarePsramCanAllocate(capacity * sizeof(FilesRow), working)) {
        throw std::bad_alloc();
    }
    s_rows.reserve(capacity);
    for (const auto& entry : entries) {
        const auto offset = static_cast<uint16_t>(entry.path.rfind('/') + 1 - prefix);
        s_rows.push_back({entry.path.substr(prefix), entry.mtime, entry.bytes, offset, entry.directory});
        s_directory_count += entry.directory;
    }
}

static void PollDirectory() try {
    if (s_capacity && s_capacity->ready.load(std::memory_order_acquire)) {
        s_cap_ok = s_capacity->ok && s_capacity->mount_generation == SdAccessMountGeneration();
        s_total = s_capacity->total_bytes;
        s_free = s_capacity->free_bytes;
        s_capacity.reset();
        if (!s_busy && s_mode == FilesMode::Browse) {
            RefreshFooter();
        }
    }
    while (s_loading) {
        SdDirectoryPage::Result result;
        bool awaiting = false;
        const bool ready = s_directory.Poll(result, &awaiting);
        if ((!ready && !awaiting) || s_mount_generation != SdAccessMountGeneration()) {
            CancelListing();
            Reload();
            return;
        }
        if (!ready) {
            return;
        }
        if (!result.ok) {
            ResetList(StorageErrorText(result.error));
        } else {
            AppendEntries(result.entries);
            if (result.more) {
                RequestBatch(result.page + 1);
                continue;
            }
            CancelListing();
            ScheduleSort(s_sort);
            return;
        }
        CancelListing();
        Rebuild();
    }
} catch (const std::bad_alloc&) {
    CancelListing();
    ResetList(LangString_COMMON_MEMORY_RETRY);
    Rebuild();
}

static void ApplySearch(const char* query) {
    if (s_busy && !s_loading) {
        return;
    }
    std::string keywords(query);
    for (size_t pos = keywords.find("　"); pos != std::string::npos; pos = keywords.find("　", pos + 1)) {
        keywords.replace(pos, sizeof("　") - 1, " ");
    }
    keywords.erase(0, keywords.find_first_not_of(' '));
    if (!keywords.empty()) {
        keywords.erase(keywords.find_last_not_of(' ') + 1);
    }
    if (keywords != query) {
        s_search.SetQuery(keywords.c_str());
    }
    if (s_query == keywords) {
        return;
    }
    CancelListing();
    s_query = std::move(keywords);
    s_mode = FilesMode::Browse;
    s_page_index = 0;
    Reload();
}

static bool CanEditSearch(bool) {
    return s_mode != FilesMode::Move && s_name_layer == nullptr && (!s_busy || s_loading);
}

static void RunJob(FilesJob* job) {
    if (job->op == FilesOp::Sort) {
        if (job->order.size() != job->rows.size()) {
            job->order.resize(job->rows.size());
            std::iota(job->order.begin(), job->order.end(), 0);
        }
        SortRows(job->rows, job->order, job->sort);
        job->status = SdFileStatus::Ok;
        return;
    }
    // 只操作用户选中条目时的介质，避免换卡后误操作同名文件。
    SdAccessTransaction transaction;
    if (!transaction || job->mount_generation != SdAccessMountGeneration()) {
        job->status = SdFileStatus::NotReady;
        return;
    }
    if (job->op == FilesOp::Make) {
        job->status = SdFileMakeDir(job->path.c_str(), job->extra.c_str());
    } else if (job->op == FilesOp::Rename) {
        job->status = SdFileRename(job->path.c_str(), job->extra.c_str());
    } else if (job->op == FilesOp::Move) {
        for (const auto& path : job->paths) {
            job->status = SdFileMove(path.c_str(), job->extra.c_str());
            job->moved += job->status == SdFileStatus::Ok;
            job->conflicts += job->status == SdFileStatus::Exists;
        }
    } else {
        bool failed = false;
        for (size_t i = 0; i < job->paths.size(); ++i) {
            uint32_t removed = 0;
            const SdFileStatus status = SdFileDelete(job->paths[i].c_str(), job->recursive[i] != 0, &removed, nullptr);
            job->deleted += removed;
            if (status == SdFileStatus::Busy) {
                job->status = SdFileStatus::Busy;
                break;
            }
            if (status != SdFileStatus::Ok) {
                failed = true;
            }
        }
        if (job->status != SdFileStatus::Busy) {
            job->status = !failed ? SdFileStatus::Ok
                                  : (job->deleted > 0 ? SdFileStatus::Partial : SdFileStatus::Failed);
        }
    }
}

static void ApplyJob(ScreenUiCompletion* completion);

static void ShowJobMemoryError(FilesOp op) {
    ESP_LOGE(TAG, "operation=%u stage=prepare result=no_memory", static_cast<unsigned>(op));
    s_busy = false;
    if (op == FilesOp::Sort && s_order.empty()) {
        // 首次排序失败时不展示尚无有效索引的数据；已有列表保留原排序。
        ResetList(LangString_COMMON_MEMORY_RETRY);
    }
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    Rebuild();
}

static std::unique_ptr<FilesJob> NewJob(FilesOp op) {
    if (s_busy || !s_screen) {
        return nullptr;
    }
    std::unique_ptr<FilesJob> job(new (std::nothrow) FilesJob());
    if (!job) {
        ShowJobMemoryError(op);
        return nullptr;
    }
    job->generation = s_page.Generation();
    job->mount_generation = s_mount_generation;
    job->op = op;
    job->apply = ApplyJob;
    return job;
}

static void StartJob(std::unique_ptr<FilesJob> job) {
    s_busy = true;
    if (job->op == FilesOp::Delete || job->op == FilesOp::Sort) {
        const char* text = job->op == FilesOp::Delete ? LangString_BOOK_DELETING : LangString_FILES_SORTING;
        if (!s_busy_dialog.Show(s_screen, text, UiFont())) {
            ShowJobMemoryError(job->op);
            return;
        }
    }
    if (job->op == FilesOp::Sort) {
        // 任务独占数据，离开页面时可安全释放界面。
        job->rows = std::move(s_rows);
        job->order = std::move(s_order);
    }
    if (TaskExecutor::Schedule([job = job.get()] {
        try {
            RunJob(job);
        } catch (const std::bad_alloc&) {
            job->status = SdFileStatus::Memory;
        }
        if (job->status == SdFileStatus::Failed || job->status == SdFileStatus::Partial ||
            job->status == SdFileStatus::Memory) {
            ESP_LOGE(TAG, "operation=%u stage=execute status=%u moved=%d deleted=%u",
                     static_cast<unsigned>(job->op), static_cast<unsigned>(job->status), job->moved,
                     static_cast<unsigned>(job->deleted));
        }
        ScreenCompleteWork(job);
    }, TaskDomain::Storage)) {
        job.release();  // 完成回调接管
        return;
    }
    if (job->op == FilesOp::Move) {
        s_move_paths = std::move(job->paths);
    } else if (job->op == FilesOp::Sort) {
        s_rows = std::move(job->rows);
        s_order = std::move(job->order);
    }
    s_busy_dialog.Close();
    ShowJobMemoryError(job->op);
}

static void ScheduleMove() {
    if (auto job = NewJob(FilesOp::Move)) {
        job->extra = s_path;
        job->paths = std::move(s_move_paths);
        StartJob(std::move(job));
    }
}

static void ScheduleDelete(std::vector<std::string> paths, std::vector<uint8_t> recursive) {
    if (auto job = NewJob(FilesOp::Delete)) {
        job->paths = std::move(paths);
        job->recursive = std::move(recursive);
        StartJob(std::move(job));
    }
}

static lv_obj_t* ShowFileChoices(const char* title, ScreenDialogAction* actions, size_t count) {
    return ScreenShowChoiceDialog(s_screen, title, actions, count, nullptr, true, UiModalPolicy::DismissibleWithHome);
}

static void ApplyMove(FilesJob& job) {
    const int failed = static_cast<int>(job.paths.size()) - job.moved - job.conflicts;
    const bool batch_move = s_batch_move;
    if (job.moved > 0) {
        s_mode = FilesMode::Browse;
        s_batch_move = false;
        Reload();
    } else {
        s_move_paths = std::move(job.paths);
        Rebuild();
    }
    if (batch_move) {
        char result[128];
        std::snprintf(result, sizeof(result), LangString_FILES_MOVE_RESULT_FMT, job.moved, job.conflicts, failed);
        ScreenDialogAction actions[] = {{LangString_SETTINGS_OK, {}}};
        if (ShowFileChoices(result, actions, 1) == nullptr) {
            ScreenShowToast(result);
        }
    } else if (const char* message = StatusText(job.op, job.status)) {
        ScreenShowToast(message);
    }
}

static void ApplyJob(ScreenUiCompletion* completion) {
    std::unique_ptr<FilesJob> job(static_cast<FilesJob*>(completion));
    if (!s_page.IsCurrent(job->generation)) {
        return;
    }
    s_busy = false;
    s_busy_dialog.Close();
    if (job->mount_generation != SdAccessMountGeneration()) {
        s_mode = FilesMode::Browse;
        s_move_paths.clear();
        s_batch_move = false;
        s_page_index = 0;
        s_path = SD_MOUNT_POINT;
        ClearSearch();
        ScreenShowToast(LangString_TRANSFER_DIRECTORY_FAILED);
        Reload();
        return;
    }
    if (job->op == FilesOp::Sort) {
        s_rows = std::move(job->rows);
        s_order = std::move(job->order);
        if (job->status == SdFileStatus::Ok) {
            s_sort = job->sort;
            s_page_index = 0;
        } else {
            ShowJobMemoryError(job->op);
            return;
        }
        Rebuild();
        return;
    }
    if (job->op == FilesOp::Move) {
        ApplyMove(*job);
        return;
    }
    const FilesOp op = job->op;
    const SdFileStatus status = job->status;
    const uint32_t deleted = job->deleted;
    if (const char* message = StatusText(op, status)) {
        ScreenShowToast(message);
    }
    if (status != SdFileStatus::Ok && status != SdFileStatus::Partial && deleted == 0) {
        if (op == FilesOp::Delete) {
            Rebuild();
        }
        return;
    }
    if (op == FilesOp::Delete) {
        s_mode = FilesMode::Browse;
    }
    Reload();
}

static void OnDirectoryMenu(lv_event_t*);

static void CloseName() {
    if (s_name_layer != nullptr) {
        s_name_modal.Unbind();
        lv_obj_delete(s_name_layer);
    }
}

static void BackFromName() {
    CloseName();
    if (s_rename_index < 0) {
        OnDirectoryMenu(nullptr);
    }
}

static void SubmitName() {
    if (s_input == nullptr || s_busy) {
        return;
    }
    const char* text = lv_textarea_get_text(s_input);
    const std::string name = text != nullptr ? text : "";
    if (!AcceptedName(name)) {
        return;
    }
    const bool rename = s_rename_index >= 0;
    if (rename && s_rename_index >= static_cast<int>(s_rows.size())) {
        return;
    }
    if (auto job = NewJob(rename ? FilesOp::Rename : FilesOp::Make)) {
        job->path = rename ? RowPath(s_rows[static_cast<size_t>(s_rename_index)]) : s_path;
        job->extra = name;
        CloseName();
        StartJob(std::move(job));
    }
}

static void OpenName(int index) {
    if (s_screen == nullptr || s_busy || s_name_layer != nullptr || index >= static_cast<int>(s_rows.size())) {
        return;
    }
    s_breadcrumb.Dismiss();
    const bool rename = index >= 0;
    s_rename_index = index;
    auto* layer = lv_obj_create(s_screen);
    if (!layer) {
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
        return;
    }
    s_name_layer = layer;
    lv_obj_remove_style_all(layer);
    lv_obj_set_size(layer, LV_HOR_RES, LV_VER_RES - ScreenStatusBarHeight());
    lv_obj_align(layer, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(layer, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(layer, LV_OPA_COVER, 0);
    lv_obj_clear_flag(layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(layer, [](lv_event_t*) {
        s_name_layer = nullptr;
        s_input = nullptr;
    }, LV_EVENT_DELETE, nullptr);

    const auto* name = rename ? LangString_FILES_RENAME : LangString_FILES_NEW_FOLDER;
    auto* header = ScreenCreatePageHeader(layer, 0);
    auto* back = ScreenCreateBackButton(header, [](lv_event_t*) { BackFromName(); });
    const auto back_x = ScreenPageInset(0);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, back_x, 0);
    ScreenCreatePageTitle(header, name, back_x + kScreenBackButtonWidth);

    const auto width = LV_HOR_RES - 2 * ScreenPageInset(kSettingsContentPad);
    auto* input_row = lv_obj_create(layer);
    lv_obj_remove_style_all(input_row);
    lv_obj_set_size(input_row, width, UiSy(48));
    lv_obj_align(input_row, LV_ALIGN_TOP_MID, 0, kScreenListContentTop);
    ScreenStyleOutlineInputContainer(input_row);
    auto* input = lv_textarea_create(input_row);
    s_input = input;
    lv_obj_remove_style_all(input);
    lv_obj_set_width(input, 0);
    lv_obj_set_height(input, UiSy(36));
    lv_obj_set_flex_grow(input, 1);
    lv_obj_set_style_text_font(input, UiFont(), 0);
    lv_obj_set_style_text_color(input, UiColorForeground(), 0);
    lv_textarea_set_one_line(input, true);
    lv_textarea_set_max_length(input, SD_FILE_NAME_MAX_BYTES);
    lv_obj_set_scroll_dir(input, LV_DIR_HOR);
    lv_textarea_set_placeholder_text(input, LangString_FILES_NAME_HINT);
    if (rename) {
        lv_textarea_set_text(input, s_rows[static_cast<size_t>(index)].Name());
    }
    auto* confirm = ScreenCreateOutlineButton(layer, LangString_SETTINGS_OK, width, UiSy(48),
                                              [](lv_event_t*) { SubmitName(); });
    lv_obj_align(confirm, LV_ALIGN_BOTTOM_MID, 0, -UiSy(14));
    if (!ScreenPinyinInputBindForm(layer, input, confirm)) {
        CloseName();
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
        return;
    }
    s_name_modal.Bind(layer, [](void*) { BackFromName(); }, nullptr, UiModalPolicy::DismissibleWithHome,
                      [](void*) { CloseName(); });
}

static int PageSize() {
    auto* content = s_frame.Content();
    if (content == nullptr) {
        return 1;
    }
    const int rows = lv_obj_get_content_height(content) / kRowH;
    return std::max(1, rows);
}

static int FilesCompareIndices(const void* left_value, const void* right_value, void* context) {
    const int left = *static_cast<const int*>(left_value);
    const int right = *static_cast<const int*>(right_value);
    const auto& state = *static_cast<const FilesSortContext*>(context);
    const auto& a = state.rows[static_cast<size_t>(left)];
    const auto& b = state.rows[static_cast<size_t>(right)];
    if (a.directory != b.directory) {
        return a.directory ? -1 : 1;
    }
    if (state.sort == FilesSort::ModifiedTime && a.mtime != b.mtime) {
        return a.mtime > b.mtime ? -1 : 1;
    }
    if (!a.directory && state.sort == FilesSort::Type) {
        const int type_order = strcasecmp(FileType(a.Name()), FileType(b.Name()));
        if (type_order != 0) {
            return type_order;
        }
    }
    const bool size_sort = state.sort == FilesSort::SizeDescending || state.sort == FilesSort::SizeAscending;
    if (!a.directory && size_sort && a.size != b.size) {
        const bool before = state.sort == FilesSort::SizeDescending ? a.size > b.size : a.size < b.size;
        return before ? -1 : 1;
    }
    const int order = strcasecmp(a.Name(), b.Name());
    if (order != 0) {
        return order;
    }
    if (left == right) {
        return 0;
    }
    return left < right ? -1 : 1;
}

static void SortRows(const std::vector<FilesRow>& rows, std::vector<int>& indices, FilesSort sort) {
    if (indices.size() < 2) {
        return;
    }
    // 只排序显示索引，保留目录遍历顺序及其勾选状态；上下文仅在本次后台排序期间使用。
    FilesSortContext context{rows, sort};
    qsort_r(indices.data(), indices.size(), sizeof(indices[0]), FilesCompareIndices, &context);
}

static bool ShowParentRow() {
    return s_mode == FilesMode::Move && !AtRoot();
}

static int VisibleCount() {
    if (s_loading) {
        return 0;
    }
    return s_mode == FilesMode::Move ? s_directory_count + ShowParentRow() : static_cast<int>(s_order.size());
}

static int PageCount() {
    const int count = VisibleCount();
    const int size = PageSize();
    return std::max(1, (count + size - 1) / size);
}

static std::pair<int, int> PageRange() {
    const int size = PageSize();
    const int count = VisibleCount();
    const int begin = std::min(s_page_index * size, count);
    return {begin, std::min(begin + size, count)};
}

static bool TurnPage(int delta) {
    if (delta == 0 || s_busy || s_name_layer != nullptr || s_search.IsEditing()) {
        return false;
    }
    const int last = PageCount() - 1;
    int next = s_page_index + delta;
    if (next < 0) {
        next = 0;
    } else if (next > last) {
        next = last;
    }
    if (next == s_page_index) {
        return false;
    }
    s_page_index = next;
    Rebuild();
    return true;
}

static void Enter(const std::string& path) {
    if (s_busy && !s_loading) {
        return;
    }
    s_breadcrumb.Dismiss();
    s_path = path;
    ClearSearch();
    s_page_index = 0;
    if (s_mode == FilesMode::Select) {
        s_mode = FilesMode::Browse;
    }
    Reload();
}

static void BeginMove(std::vector<std::string> paths) {
    if (s_busy || paths.empty()) {
        return;
    }
    s_batch_move = s_mode == FilesMode::Select;
    s_move_paths = std::move(paths);
    s_mode = FilesMode::Move;
    s_page_index = 0;
    if (!s_query.empty()) {
        ClearSearch();
        Reload();
    } else {
        Rebuild();
    }
}

static void ConfirmDelete(std::vector<std::string> paths, std::vector<uint8_t> recursive,
                          const char* title = nullptr) {
    ScreenConfirmDelete(s_screen, [paths = std::move(paths), recursive = std::move(recursive)]() mutable {
        ScheduleDelete(std::move(paths), std::move(recursive));
    }, title, UiModalPolicy::DismissibleWithHome);
}

static void ShowActions(int index) {
    if (s_busy || s_mode != FilesMode::Browse || index < 0 || index >= static_cast<int>(s_rows.size())) {
        return;
    }
    ScreenDialogAction actions[] = {
        {LangString_FILES_RENAME, [index] { OpenName(index); }},
        {LangString_FILES_MOVE, [index] {
            BeginMove({RowPath(s_rows[static_cast<size_t>(index)])});
        }},
        {LangString_COMMON_DELETE, [index] {
            const auto& row = s_rows[static_cast<size_t>(index)];
            ConfirmDelete({RowPath(row)}, {static_cast<uint8_t>(row.directory)});
        }},
    };
    ShowFileChoices(s_rows[static_cast<size_t>(index)].label.c_str(), actions, 3);
}

static void OnRowClicked(lv_event_t* event) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    if (s_busy) {
        return;
    }
    if (s_mode == FilesMode::Select) {
        if (index >= 0 && index < static_cast<int>(s_rows.size())) {
            auto& row = s_rows[static_cast<size_t>(index)];
            row.selected = !row.selected;
            RefreshSelection();
        }
        return;
    }
    if (index < 0) {
        Enter(ParentPath(s_path));
        return;
    }
    if (index >= static_cast<int>(s_rows.size())) {
        return;
    }
    if (s_rows[static_cast<size_t>(index)].directory) {
        Enter(RowPath(s_rows[static_cast<size_t>(index)]));
    } else if (s_mode == FilesMode::Browse) {
        ShowActions(index);
    }
}

static void OnRowLongPressed(lv_event_t* event) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    if (s_busy || s_mode == FilesMode::Move || index < 0 || index >= static_cast<int>(s_rows.size())) {
        return;
    }
    auto& row = s_rows[static_cast<size_t>(index)];
    if (s_mode == FilesMode::Select && row.selected) {
        return;
    }
    s_mode = FilesMode::Select;
    row.selected = true;
    RefreshSelection();
}

static void OnMenuClicked(lv_event_t* event) {
    ShowActions(static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event))));
}

static lv_obj_t* MakePageIndicator(lv_obj_t* footer) {
    char line[24];
    std::snprintf(line, sizeof(line), "%d/%d", s_loading ? 1 : s_page_index + 1, PageCount());
    auto* label = lv_label_create(footer);
    lv_label_set_text(label, line);
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_align(label, LV_ALIGN_RIGHT_MID, -2 * kFooterInset, 0);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

static void ScheduleSort(FilesSort sort) {
    if (auto job = NewJob(FilesOp::Sort)) {
        job->sort = sort;
        StartJob(std::move(job));
    }
}

static void SelectSort(FilesSort sort) {
    if (s_loading) {
        s_sort = sort;
        return;
    }
    if (s_busy) {
        return;
    }
    if (s_list_note != nullptr) {
        s_sort = sort;
        Reload();
        return;
    }
    if (sort == s_sort) {
        if (s_page_index != 0) {
            s_page_index = 0;
            Rebuild();
        }
        return;
    }
    ScheduleSort(sort);
}

static const char* SortLabel(FilesSort sort) {
    switch (sort) {
        case FilesSort::Name:
            return LangString_FILES_SORT_NAME;
        case FilesSort::ModifiedTime:
            return LangString_FILES_SORT_MODIFIED;
        case FilesSort::Type:
            return LangString_FILES_SORT_TYPE;
        case FilesSort::SizeDescending:
            return LangString_FILES_SORT_SIZE_DESC;
        case FilesSort::SizeAscending:
            return LangString_FILES_SORT_SIZE_ASC;
    }
    return LangString_FILES_SORT_NAME;
}

static void BackFromSort(void*) {
    ScreenDismissChoiceDialog();
    OnDirectoryMenu(nullptr);
}

static void ShowSortOptions() {
    char title[128];
    std::snprintf(title, sizeof(title), "%s\n%s", LangString_FILES_SORT_TITLE, SortLabel(s_sort));
    ScreenDialogAction actions[] = {
        {LangString_FILES_SORT_NAME, +[] { SelectSort(FilesSort::Name); }},
        {LangString_FILES_SORT_MODIFIED, +[] { SelectSort(FilesSort::ModifiedTime); }},
        {LangString_FILES_SORT_TYPE, +[] { SelectSort(FilesSort::Type); }},
        {LangString_FILES_SORT_SIZE_DESC, +[] { SelectSort(FilesSort::SizeDescending); }},
        {LangString_FILES_SORT_SIZE_ASC, +[] { SelectSort(FilesSort::SizeAscending); }},
    };
    // 加载中从列表直接进入排序，没有上级菜单。
    lv_obj_t* label = nullptr;
    if (!ScreenShowChoiceDialog(s_screen, title, actions, 5, &label, true, UiModalPolicy::DismissibleWithHome,
                                s_loading ? nullptr : BackFromSort)) {
        return;
    }
    auto* back = ScreenCreateBackButton(lv_obj_get_parent(label), s_loading
        ? +[](lv_event_t*) { ScreenDismissChoiceDialog(); }
        : +[](lv_event_t*) { BackFromSort(nullptr); });
    lv_obj_add_flag(back, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 0, 0);
}

static void OnDirectoryMenu(lv_event_t*) {
    if (s_loading) {
        ShowSortOptions();
        return;
    }
    if (s_busy || s_mode != FilesMode::Browse) {
        return;
    }
    ScreenDialogAction actions[] = {
        {LangString_FILES_NEW_FOLDER, +[] { OpenName(-1); }},
        {LangString_FILES_SORT_TITLE, ShowSortOptions},
    };
    ShowFileChoices(LangString_HOME_APP_FILES, actions, 2);
}

static void OnSelectAll(lv_event_t*) {
    if (s_busy || s_mode != FilesMode::Select) {
        return;
    }
    const bool select = std::any_of(s_rows.begin(), s_rows.end(), [](const auto& row) { return !row.selected; });
    for (auto& row : s_rows) {
        row.selected = select;
    }
    RefreshSelection();
}

static std::vector<std::string> SelectedPaths(std::vector<uint8_t>* recursive = nullptr) try {
    std::vector<std::string> paths;
    const std::string* parent = nullptr;
    for (const auto& row : s_rows) {
        if (!row.selected) {
            continue;
        }
        // 深度优先遍历时子项紧跟父目录，已选父目录下的内容只处理一次。
        if (parent && row.label.size() > parent->size() && row.label[parent->size()] == '/' &&
            row.label.compare(0, parent->size(), *parent) == 0) {
            continue;
        }
        parent = row.directory && !s_query.empty() ? &row.label : nullptr;
        paths.push_back(RowPath(row));
        if (recursive != nullptr) {
            recursive->push_back(static_cast<uint8_t>(row.directory));
        }
    }
    return paths;
} catch (const std::bad_alloc&) {
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    return {};
}

static void OnMoveSelected(lv_event_t*) {
    if (!s_busy && s_mode == FilesMode::Select) {
        BeginMove(SelectedPaths());
    }
}

static void OnDeleteSelected(lv_event_t*) {
    if (s_busy || s_mode != FilesMode::Select) {
        return;
    }
    std::vector<uint8_t> recursive;
    auto paths = SelectedPaths(&recursive);
    if (paths.empty()) {
        return;
    }
    char title[96];
    std::snprintf(title, sizeof(title), LangString_FILES_DELETE_SELECTED_CONFIRM_FMT,
                  static_cast<int>(paths.size()));
    ConfirmDelete(std::move(paths), std::move(recursive), title);
}

static void OnMoveHere(lv_event_t*) {
    if (!s_busy && s_mode == FilesMode::Move && !s_move_paths.empty()) {
        ScheduleMove();
    }
}

static void LeaveUp() {
    if (s_busy && !s_loading) {
        return;
    }
    if (s_mode != FilesMode::Browse) {
        const bool moving = s_mode == FilesMode::Move;
        s_mode = FilesMode::Browse;
        std::vector<std::string>().swap(s_move_paths);
        for (auto& row : s_rows) {
            row.selected = false;
        }
        s_batch_move = false;
        if (moving) {
            Rebuild();
        } else {
            RefreshSelection();
        }
        return;
    }
    if (!s_query.empty()) {
        ClearSearch();
        s_page_index = 0;
        Reload();
    } else if (!AtRoot()) {
        Enter(ParentPath(s_path));
    }
}

static void OnBack(lv_event_t*) {
    if (AtRoot() && s_mode == FilesMode::Browse && s_query.empty()) {
        ScreenNavigateBack();
        return;
    }
    LeaveUp();
}

static void UpdateSelectionStatus(bool selecting, int selected_count) {
    if (!selecting && !s_selection_status_active) {
        return;
    }
    auto* display = Board::GetInstance().GetDisplay();
    if (selecting) {
        char text[32];
        std::snprintf(text, sizeof(text), LangString_BOOK_SELECTED_FMT, selected_count);
        if (std::strcmp(lv_label_get_text(s_selection_status), text) != 0) {
            lv_label_set_text(s_selection_status, text);
        }
        display->SetIdleStatusMode(IdleStatusMode::kFixedText, text);
    } else {
        display->SetIdleStatusMode(IdleStatusMode::kClock);
        UiRestoreIdleStatus();
    }
    s_selection_status_active = selecting;
}

static void AddCapacityLabel(lv_obj_t* footer, lv_coord_t available_width) {
    char status[96];
    if (s_capacity && !s_cap_ok) {
        std::snprintf(status, sizeof(status), "%s", LangString_SETTINGS_STORAGE_INSERTED);
    } else if (!SdCardManager::GetInstance().IsMounted()) {
        std::snprintf(status, sizeof(status), "%s", LangString_SETTINGS_STORAGE_USB_HINT_NO_SD);
    } else if (!s_cap_ok) {
        std::snprintf(status, sizeof(status), "%s", LangString_SETTINGS_STORAGE_CAP_FAIL);
    } else {
        const double gb = 1024.0 * 1024.0 * 1024.0;
        std::snprintf(status, sizeof(status), LangString_SETTINGS_STORAGE_CAP_FMT,
                      static_cast<double>(s_total - s_free) / gb, static_cast<double>(s_total) / gb);
    }
    auto* label = lv_label_create(footer);
    lv_obj_set_width(label, available_width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_label_set_text(label, status);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
}

static void AddSelectionActions(lv_obj_t* footer, lv_coord_t width, int selected_count) {
    constexpr lv_coord_t gap = UiSx(4);
    const auto* font = UiFont(UiFontRole::Caption);
    auto* group = lv_obj_create(footer);
    lv_obj_remove_style_all(group);
    lv_obj_set_size(group, width, kScreenListFooterH);
    lv_obj_set_flex_flow(group, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(group, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(group, gap, 0);
    lv_obj_center(group);
    lv_obj_clear_flag(group, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));

    const auto fixed_width = ScreenMeasureTextWidth(font, LangString_FILES_MOVE) +
        ScreenMeasureTextWidth(font, LangString_COMMON_DELETE) + ScreenMeasureTextWidth(font, LangString_COMMON_CANCEL) +
        8 * kScreenFooterUnderlinePad + 3 * kScreenFooterDotSize + 6 * gap;
    const auto select_text = ScreenEllipsizeText(LangString_COMMON_SELECT_ALL, font,
                                                std::max<lv_coord_t>(1, width - fixed_width));
    const bool has_selection = !s_busy && selected_count > 0;
    const struct {
        const char* text;
        lv_event_cb_t callback;
        bool enabled;
    } actions[] = {
        {LangString_FILES_MOVE, OnMoveSelected, has_selection},
        {LangString_COMMON_DELETE, OnDeleteSelected, has_selection},
        {select_text.c_str(), OnSelectAll, !s_busy && !s_rows.empty()},
        {LangString_COMMON_CANCEL, [](lv_event_t*) { LeaveUp(); }, !s_busy},
    };
    for (const auto& action : actions) {
        if (&action != actions) {
            ScreenAddFooterActionDot(group);
        }
        auto* button = ScreenCreateFooterTextAction(group, action.text, kScreenListFooterH, font, action.callback, 0);
        lv_obj_set_style_opa(button, LV_OPA_50, LV_STATE_DISABLED);
        lv_obj_set_state(button, LV_STATE_DISABLED, !action.enabled);
    }
}

static void RefreshFooter() {
    if (s_screen == nullptr || s_frame.Footer() == nullptr) {
        return;
    }
    auto* footer = s_frame.Footer();
    lv_obj_clean(footer);
    const bool selecting = s_mode == FilesMode::Select;
    const int selected_count = selecting ? static_cast<int>(std::count_if(
        s_rows.begin(), s_rows.end(), [](const auto& row) { return row.selected; })) : 0;
    UpdateSelectionStatus(selecting, selected_count);
    auto* page_indicator = MakePageIndicator(footer);
    const lv_coord_t page_reserve = ScreenMeasureTextWidth(UiFont(), lv_label_get_text(page_indicator)) + 2 * kFooterInset;
    const lv_coord_t width = lv_obj_get_content_width(footer);
    if (selecting) {
        const lv_coord_t actions_width = std::max<lv_coord_t>(1, width - 2 * (page_reserve + kFooterInset));
        AddSelectionActions(footer, actions_width, selected_count);
    } else if (s_mode == FilesMode::Move) {
        auto* button = ScreenCreateOutlineButton(footer, LangString_FILES_MOVE_HERE, LV_SIZE_CONTENT,
                                                 kScreenListFooterH, OnMoveHere, 0, kActionPad, false);
        lv_obj_set_style_opa(button, LV_OPA_50, LV_STATE_DISABLED);
        lv_obj_set_state(button, LV_STATE_DISABLED, s_busy);
        lv_obj_center(button);
    } else {
        AddCapacityLabel(footer, std::max<lv_coord_t>(1, width - page_reserve - kFooterInset));
    }
    lv_obj_move_foreground(page_indicator);
}

static void RefreshRowSelection(lv_obj_t* row, const FilesRow& entry) {
    const bool selecting = s_mode == FilesMode::Select;
    auto* checkbox = lv_obj_get_child(row, 0);
    lv_obj_set_flag(checkbox, LV_OBJ_FLAG_HIDDEN, !selecting);
    lv_obj_set_flag(lv_obj_get_child(row, 1), LV_OBJ_FLAG_HIDDEN, selecting);
    if (entry.directory) {
        SetMoreButtonVisible(lv_obj_get_child(row, -1), !selecting);
    }
    ScreenSetSelectionCheckMark(checkbox, UiFont(), entry.selected);
}

static void RefreshSelection() {
    SetMoreButtonVisible(s_directory_menu_button, s_mode == FilesMode::Browse);
    auto* content = s_frame.Content();
    const auto [begin, end] = PageRange();
    for (int slot = begin; slot < end; ++slot) {
        const auto& entry = s_rows[static_cast<size_t>(s_order[static_cast<size_t>(slot)])];
        RefreshRowSelection(lv_obj_get_child(content, slot - begin), entry);
    }
    RefreshFooter();
}

static void Rebuild() {
    if (s_screen == nullptr || s_frame.Content() == nullptr || s_frame.Footer() == nullptr) {
        return;
    }
    auto* content = s_frame.Content();
    lv_obj_set_flag(s_search_row, LV_OBJ_FLAG_HIDDEN, s_mode == FilesMode::Move);
    lv_obj_set_flag(s_directory_menu_button, LV_OBJ_FLAG_HIDDEN, s_mode == FilesMode::Move);
    SetMoreButtonVisible(s_directory_menu_button, s_mode == FilesMode::Browse);
    lv_obj_set_state(s_directory_menu_button, LV_STATE_DISABLED, s_busy && !s_loading);
    s_breadcrumb.Update(SD_MOUNT_POINT, LangString_SETTINGS_TEST_SDCARD, s_path);
    lv_obj_clean(content);

    if (!s_loading) {
        s_page_index = std::min(s_page_index, PageCount() - 1);
    }
    const auto [begin, end] = PageRange();
    const bool selectable = s_mode != FilesMode::Move;
    const char* note = s_loading ? LangString_FILES_LOADING : s_list_note;
    if (note == nullptr && VisibleCount() == 0) {
        note = s_query.empty() ? LangString_BOOK_FOLDER_EMPTY : LangString_FILES_SEARCH_EMPTY;
    }
    if (note != nullptr) {
        auto* label = lv_label_create(content);
        lv_label_set_text(label, note);
        lv_obj_set_width(label, lv_pct(100));
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(label, UiFont(), 0);
        lv_obj_set_style_text_color(label, UiColorForeground(), 0);
        lv_obj_set_style_pad_top(label, UiSy(24), 0);
    } else {
        const auto* font = UiFont();
        const lv_coord_t text_h = ScreenTextHeight(font);
        const auto icon_size = ScreenFileIconSize(text_h, kRowH - 1);
        const lv_coord_t name_h = std::max<lv_coord_t>(1, (kRowH - 1) / text_h) * text_h;
        const int offset = ShowParentRow() ? 1 : 0;
        for (int slot = begin; slot < end; ++slot) {
            const int index = slot < offset ? -1 : s_order[static_cast<size_t>(slot - offset)];
            const auto* entry = index < 0 ? nullptr : &s_rows[static_cast<size_t>(index)];
            const bool directory = entry == nullptr || entry->directory;
            auto* row = lv_obj_create(content);
            lv_obj_remove_style_all(row);
            lv_obj_set_size(row, lv_pct(100), kRowH);
            lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
            lv_obj_set_style_border_width(row, 1, 0);
            lv_obj_set_style_border_color(row, UiColorForeground(), 0);
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_hor(row, kScreenOptionPad, 0);
            lv_obj_set_style_pad_column(row, kGap, 0);
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
            HapticAttachClick(row);
            const auto user = reinterpret_cast<void*>(static_cast<intptr_t>(index));
            lv_obj_add_event_cb(row, OnRowClicked, LV_EVENT_SHORT_CLICKED, user);
            lv_obj_add_event_cb(row, OnRowLongPressed, LV_EVENT_LONG_PRESSED, user);
            if (selectable) {
                // 复选框与图标共用同宽的首列，切换时保持文字位置不变。
                auto* checkbox = ScreenCreateSelectionCheckbox(row, kCheck, font, false);
                const lv_coord_t margin = icon_size.width - kCheck;
                lv_obj_set_style_margin_left(checkbox, margin / 2, 0);
                lv_obj_set_style_margin_right(checkbox, margin - margin / 2, 0);
            }
            ScreenAddFileIcon(row, directory, icon_size);
            auto* name = lv_label_create(row);
            lv_label_set_text(name, entry ? entry->label.c_str() : LangString_FILES_PARENT);
            lv_obj_set_width(name, 0);
            lv_obj_set_flex_grow(name, 1);
            lv_obj_set_style_max_height(name, name_h, 0);
            lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_font(name, font, 0);
            lv_obj_set_style_text_color(name, UiColorForeground(), 0);
            lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);
            if (!directory) {
                char bytes[24];
                FormatFileSize(bytes, sizeof(bytes), entry->size, FileSizeStyle::Bytes);
                auto* tail = lv_label_create(row);
                lv_label_set_text(tail, bytes);
                lv_obj_set_width(tail, UiSx(88));
                lv_obj_set_style_text_align(tail, LV_TEXT_ALIGN_RIGHT, 0);
                lv_obj_set_style_text_font(tail, font, 0);
                lv_obj_set_style_text_color(tail, UiColorForeground(), 0);
                lv_obj_clear_flag(tail, LV_OBJ_FLAG_CLICKABLE);
            } else if (selectable) {
                MakeMoreButton(row, kRowH - UiSy(8), OnMenuClicked, index);
            }
            if (selectable) {
                RefreshRowSelection(row, *entry);
            }
        }
    }

    RefreshFooter();
}

static void OnGesture(lv_event_t* event) {
    ScreenHandlePagedGesture(event, [](void*, int direction) { return TurnPage(direction); }, nullptr);
}

static bool OnPageKey(const char* key, bool long_press) {
    if (s_name_layer != nullptr || s_search.IsEditing()) {
        return true;
    }
    if (long_press) {
        VkPageRepeatTryStart(key, TurnPage);
    } else {
        TurnPage(std::strcmp(key, "vk_prev") == 0 ? -1 : 1);
    }
    return true;
}

static bool OnVkLong(const char* key) {
    if (std::strcmp(key, "vk_home") == 0) {
        return false;
    }
    return s_search.IsEditing() || VkPageRepeatTryStart(key, TurnPage);
}

static bool OnVkKey(const char* key) {
    if (key == nullptr) {
        return false;
    }
    const bool back = std::strcmp(key, "vk_home") == 0;
    const bool previous = std::strcmp(key, "vk_prev") == 0;
    if (s_search.IsEditing()) {
        if (back || previous) {
            s_search.Cancel();
        }
        return true;
    }
    if (back || previous) {
        if (back || !TurnPage(-1)) {
            OnBack(nullptr);
        }
        return true;
    }
    if (std::strcmp(key, "vk_next") == 0) {
        TurnPage(1);
        return true;
    }
    return false;
}

lv_obj_t* FilesScreen::Create() {
    CloseName();
    s_search.Cancel();
    ClearSearch();
    s_busy = false;
    s_loading = false;
    s_mode = FilesMode::Browse;
    s_path = SD_MOUNT_POINT;
    s_move_paths.clear();
    s_batch_move = false;
    s_page_index = 0;
    s_rename_index = -1;
    s_cap_ok = false;
    s_sort = FilesSort::Name;
    s_breadcrumb.Dismiss();
    s_input = nullptr;

    ScreenSetIsHome(false);
    auto* scr = lv_obj_create(nullptr);
    s_screen = scr;
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UiFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);

    EpdStatusBar status = ScreenCreateStatusBar(scr);
    s_selection_status = status.status_label;
    auto* body = lv_obj_create(scr);
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, LV_HOR_RES, LV_VER_RES - status.height);
    lv_obj_align(body, LV_ALIGN_TOP_MID, 0, status.height);
    lv_obj_set_style_pad_hor(body, ScreenPageInset(kSettingsContentPad), 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(body, kScreenListGap, 0);
    lv_obj_clear_flag(body, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));

    auto* title_row = ScreenCreateListHeader(body, lv_pct(100), LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(title_row, UiSx(8), 0);
    if (!UiThemeIsReading()) {
        lv_obj_set_style_pad_right(title_row, kScreenOptionPad, 0);
    }
    ScreenCreateBackButton(title_row, OnBack);
    s_breadcrumb.Create(title_row, Enter);
    s_directory_menu_button = MakeMoreButton(title_row, kScreenListHeaderH, OnDirectoryMenu);
    s_search_row = s_search.Create(body, lv_pct(100), UiFont(), LangString_FILES_SEARCH_HINT, "",
                                   ApplySearch, CanEditSearch, SD_FILE_NAME_MAX_BYTES);

    lv_obj_update_layout(body);
    s_frame.Create(body, lv_obj_get_content_width(body), 0, kScreenListFooterH, UiColorForeground());
    lv_obj_set_flex_grow(s_frame.Root(), 1);
    lv_obj_set_style_border_width(s_frame.Root(), 0, 0);
    lv_obj_set_flex_flow(s_frame.Content(), LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_border_width(s_frame.Footer(), 0, 0);
    ScreenConfigurePagedViewport(s_frame.Content(), true, OnGesture, s_frame.Root());

    VkKeyScreenDesc keys;
    keys.factory = FilesScreen::Create;
    keys.on_key = OnVkKey;
    keys.on_key_long_press = OnVkLong;
    keys.on_page_key = OnPageKey;
    VkKey_AttachScreen(scr, "Files", keys);
    s_page.Bind(scr, {PollDirectory, nullptr, [] {
        if (s_selection_status_active) {
            Board::GetInstance().GetDisplay()->SetIdleStatusMode(IdleStatusMode::kClock);
            s_selection_status_active = false;
        }
        s_search.Cancel();
        CancelListing();
        s_busy_dialog.Close();
        ResetList(nullptr);
        s_capacity.reset();
        std::vector<std::string>().swap(s_move_paths);
        s_breadcrumb.Dismiss();
        s_screen = nullptr;
    }, 100});
    Reload();
    return scr;
}
