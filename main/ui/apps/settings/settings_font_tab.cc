#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <strings.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include "assets/lang_config.h"
#include "assets/lang_reader.h"
#include "boards/common/storage/sd_access.h"
#include "boards/common/storage/sd_directory_page.h"
#include "infra/storage/sd_paths.h"
#include "infra/storage/settings.h"
#include "infra/diagnostics/firmware_memory.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_font_tab.h"
#include "ui/apps/settings/settings_screen.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_scrollbar.h"

static constexpr const char* TAG = "SettingsFont";
static constexpr size_t kFontRowMemoryEstimate = 2 * 1024; // 追加单行控件及名称前的保守内存预留
static unsigned s_mount_generation = UINT32_MAX; // 当前字体目录所属介质
static int s_font_batch = 1; // 页面完成布局后按视口更新

struct SettingsFontLoad {
    int error = 0; // 字体加载原始错误，-1 表示存储卡不可访问
    std::string file;  // 后台作业独占的文件名
    bool apply = false;  // 成功后保存选择并接入系统字体
    UiFontResourcePtr resource;  // 当前后台加载结果
    bool ok = false;  // 完成标记发布前写入
    std::atomic<bool> done{false};  // 后台结果已发布
};

static UiPageLifecycle s_page;
static SdDirectoryPage s_directory;
static lv_obj_t* s_root = nullptr;
static lv_obj_t* s_viewport = nullptr;
static int s_list_scroll = 0;
static lv_obj_t* s_list = nullptr;
static lv_obj_t* s_list_section = nullptr;
static lv_obj_t* s_font_help = nullptr;
static lv_obj_t* s_preview_page = nullptr;
static unsigned s_view_generation = UINT32_MAX;
static int s_requested_page = 0;
static bool s_scan_loading = false;
static bool s_memory_wait = false;
static bool s_preview = false;
static bool s_preview_pending = false; // 进入页面后的下一次轮询启动后台加载
static std::string s_selected;
static std::string s_shown_file;
static UiFontResourcePtr s_preview_resource;

static std::shared_ptr<SettingsFontLoad> s_load;

static void BuildFontList();
static void RequestFontPage(int page);
static void ShowFontList();
static void ApplyFontPageResult(const SdDirectoryPage::Result& result);

static bool FontFilter(const char* path, bool directory) {
    const char* extension = std::strrchr(path, '.');
    return !directory && extension &&
           (strcasecmp(extension, ".ttf") == 0 || strcasecmp(extension, ".otf") == 0);
}

static bool StartFontLoad(const std::string& file, bool apply) try {
    if (s_load && !s_load->done.load(std::memory_order_acquire)) {
        return false;
    }
    auto job = std::make_shared<SettingsFontLoad>();
    job->file = file;
    job->apply = apply;
    const bool scheduled = TaskExecutor::Schedule([job]() {
        try {
            job->resource = UiFontLoadFile(job->file.c_str(), !job->apply, &job->error);
            job->ok = UiFontPreview(job->resource) != nullptr;
            if (job->ok && job->apply) {
                Settings settings("display", true);
                const auto previous = settings.GetString("system_font");
                job->ok = settings.SetString("system_font", job->file) && settings.Commit();
                if (job->ok) {
                    job->ok = UiFontSetFile(job->resource);
                    if (!job->ok && (!settings.SetString("system_font", previous) || !settings.Commit())) {
                        ESP_LOGE(TAG, "operation=apply stage=restore_preference result=failed");
                    }
                }
            }
        } catch (const std::bad_alloc&) {
            job->error = 0x40;
            job->ok = false;
            ESP_LOGE(TAG, "operation=load stage=execute result=no_memory");
        }
        job->done.store(true, std::memory_order_release);
    }, TaskDomain::Storage);
    if (!scheduled) {
        return false;
    }
    s_load = std::move(job);
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=load stage=prepare result=no_memory");
    return false;
}

static void ShowPreview() {
    const auto* font = UiFontPreview(s_preview_resource);
    if (s_preview_page) {
        lv_obj_delete(s_preview_page);
        s_preview_page = nullptr;
    }
    const auto name = s_selected.empty() ? std::string(LangString_SETTINGS_FONT_DEFAULT_FONT) : s_selected.substr(0, s_selected.find_last_of('.'));
    SettingsScreen::SetTitle(name.c_str());
    lv_obj_add_flag(s_list_section, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_font_help, LV_OBJ_FLAG_HIDDEN);
    s_preview_page = SettingsCreateSection(s_viewport);
    lv_obj_set_height(s_preview_page, lv_obj_get_content_height(s_viewport));
    lv_obj_scroll_to_y(s_viewport, 0, LV_ANIM_OFF);
    if (!font) {
        auto* loading = lv_label_create(s_preview_page);
        lv_obj_set_width(loading, lv_pct(100));
        lv_obj_set_style_text_align(loading, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(loading, LV_LABEL_LONG_WRAP);
        lv_label_set_text(loading, LangString_BOOK_FONT_LOADING);
        ScreenScrollbarShow(s_root);
        return;
    }
    auto* sample = lv_obj_create(s_preview_page);
    lv_obj_remove_style_all(sample);
    lv_obj_set_size(sample, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_border_side(sample, static_cast<lv_border_side_t>(LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_BOTTOM), 0);
    lv_obj_set_style_border_width(sample, 1, 0);
    lv_obj_set_style_border_color(sample, UiColorForeground(), 0);
    lv_obj_set_style_pad_hor(sample, UiSx(8), 0);
    lv_obj_set_style_pad_ver(sample, UiSy(21), 0);
    lv_obj_set_flex_flow(sample, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(sample, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    auto* preview = lv_label_create(sample);
    lv_obj_set_width(preview, lv_pct(100));
    lv_label_set_long_mode(preview, LV_LABEL_LONG_WRAP);
    lv_label_set_text(preview, LangString_SETTINGS_FONT_THE_WORLD_IS_FULL_OF_STORIES_MAKE_TIME_FOR_A_LITTLE_READING_01234);
    lv_obj_set_style_text_font(preview, font, 0);
    auto* space = lv_obj_create(s_preview_page);
    lv_obj_remove_style_all(space);
    lv_obj_set_size(space, 1, 0);
    lv_obj_set_flex_grow(space, 1);
    lv_obj_clear_flag(space, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    auto* apply = ScreenCreateSelectableOption(s_preview_page, LangString_SETTINGS_FONT_APPLY, [](lv_event_t*) {
        if (s_load) {
            return;
        }
        // 先移除引用预览字体的控件，再释放资源，降低正式加载峰值。
        lv_obj_clean(s_preview_page);
        s_preview_resource.reset();
        if (!StartFontLoad(s_selected, true)) {
            s_preview = false;
            ShowFontList();
            ScreenShowToast(LangString_SETTINGS_FONT_UNABLE_TO_APPLY_TRY_AGAIN);
        }
    }, 0);
    ScreenStyleSelectable(apply, lv_obj_get_child(apply, 0), true);
    ScreenScrollbarShow(s_root);
}

static void AddFontRow(const char* file) {
    const size_t file_size = std::strlen(file);
    char* owned = nullptr;
    if (file_size != 0) {
        owned = static_cast<char*>(heap_caps_malloc(file_size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!owned) {
            ESP_LOGE(TAG, "operation=list stage=row_name result=no_memory bytes=%u", unsigned(file_size + 1));
            return;
        }
        std::memcpy(owned, file, file_size + 1);
    }
    char name[SD_FILE_NAME_CAPACITY];
    std::snprintf(name, sizeof(name), "%s", file_size ? file : LangString_SETTINGS_FONT_DEFAULT_FONT);
    if (file_size) {
        if (char* extension = std::strrchr(name, '.')) {
            *extension = '\0';
        }
    }
    auto* row = SettingsCreateListRow(s_list, name,
        "", [](lv_event_t* event) {
            if (s_scan_loading) {
                return;
            }
            auto* row = lv_event_get_current_target_obj(event);
            const char* file = lv_obj_get_user_data(row) ? static_cast<const char*>(lv_obj_get_user_data(row)) : "";
            s_selected = file;
            s_list_scroll = lv_obj_get_scroll_y(s_viewport);
            s_preview = true;
            s_preview_resource.reset();
            ShowPreview();
            s_preview_pending = true;
        });
    lv_label_set_long_mode(lv_obj_get_child(row, 0), LV_LABEL_LONG_DOT);
    SettingsSetListRowCurrent(row, std::strcmp(file, UiFontFile()) == 0);
    if (owned) {
        lv_obj_set_user_data(row, owned);
        lv_obj_add_event_cb(row, [](lv_event_t* event) {
            heap_caps_free(lv_event_get_user_data(event));
        }, LV_EVENT_DELETE, owned);
    }
}

static void UpdateFontRows() {
    if (!s_list) {
        return;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(s_list); ++i) {
        auto* row = lv_obj_get_child(s_list, i);
        const auto* file = static_cast<const char*>(lv_obj_get_user_data(row));
        SettingsSetListRowCurrent(row, std::strcmp(UiFontFile(), file ? file : "") == 0);
    }
    s_shown_file = UiFontFile();
}

static void FontViewportGesture(lv_event_t* event) {
    ScreenHandlePagedGesture(event, [](void*, int direction) {
        return SettingsFontTab_Scroll(direction);
    }, nullptr);
}

static void FinishFontScan() {
    s_scan_loading = false;
    s_view_generation = SdAccessMountGeneration();
    s_shown_file = UiFontFile();
    lv_obj_clear_flag(s_font_help, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_list_section, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t* selected = nullptr;
    for (uint32_t i = 0; i < lv_obj_get_child_count(s_list); ++i) {
        auto* row = lv_obj_get_child(s_list, i);
        const auto* file = static_cast<const char*>(lv_obj_get_user_data(row));
        if (std::strcmp(UiFontFile(), file ? file : "") == 0) {
            selected = row;
            break;
        }
    }
    SettingsScrollToListRow(s_viewport, selected);
    ScreenScrollbarShow(s_root);
}

static bool FontListWorkMemoryAvailable() {
    if (FirmwarePsramCanAllocate(0)) {
        s_memory_wait = false;
        return true;
    }
    if (!s_memory_wait) {
        ScreenShowToast(LangString_SETTINGS_FONT_NOT_ENOUGH_MEMORY_TRY_AGAIN_LATER);
    }
    s_memory_wait = true;
    return false;
}

static void RequestFontPage(int page) {
    FirmwareMemoryDemand demand(0);
    s_requested_page = page;
    if (!FontListWorkMemoryAvailable()) {
        return;
    }
    s_scan_loading = true;
    s_directory.Request({SD_PATH_FONT_SRC}, FontFilter, page, s_font_batch, false, nullptr, true);
}

static void ShowFontList() {
    if (s_preview_page) {
        lv_obj_delete(s_preview_page);
        s_preview_page = nullptr;
    }
    s_preview_resource.reset();
    SettingsScreen::SetTitle(LangString_SETTINGS_FONT_SYSTEM_FONT);
    if (s_list_section) {
        lv_obj_clear_flag(s_font_help, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_list_section, LV_OBJ_FLAG_HIDDEN);
        UpdateFontRows();
        lv_obj_update_layout(s_viewport);
        lv_obj_scroll_to_y(s_viewport, s_list_scroll, LV_ANIM_OFF);
        ScreenScrollbarShow(s_root);
        if (s_view_generation != SdAccessMountGeneration()) {
            BuildFontList();
        }
    } else {
        BuildFontList();
    }
}

static void PollFontPage() {
    if (s_preview_pending) {
        s_preview_pending = false;
        if (!StartFontLoad(s_selected, false)) {
            s_preview = false;
            ShowFontList();
            ScreenShowToast(LangString_SETTINGS_FONT_UNABLE_TO_PREVIEW_TRY_AGAIN);
        }
    }
    const unsigned generation = SdAccessMountGeneration();
    if (s_mount_generation != generation) {
        s_mount_generation = generation;
        s_directory.Cancel();
        s_scan_loading = false;
        if (!s_preview) {
            BuildFontList();
        }
    }
    if (s_load && s_load->done.load(std::memory_order_acquire)) {
        const auto job = std::move(s_load);
        if (!job->ok) {
            s_preview = false;
            ShowFontList();
            const char* message = job->apply ? LangString_SETTINGS_FONT_UNABLE_TO_APPLY_TRY_AGAIN
                                             : LangString_SETTINGS_FONT_UNABLE_TO_PREVIEW_TRY_AGAIN;
            if (job->error == 0x40) {
                message = LangString_SETTINGS_FONT_NOT_ENOUGH_MEMORY_TRY_AGAIN_LATER;
            } else if (job->error == -1 || job->error == 0x54 || job->error == 0x55) {
                message = LangString_STORAGE_NOT_READY;
            } else if (job->error == 0x01) {
                message = LangString_TTF_SOURCE_OPEN_FAILED;
            } else if (job->error == 0x02 || job->error == 0x03 || job->error == 0x08) {
                message = LangString_SETTINGS_FONT_LOAD_FORMAT;
            }
            ScreenShowToast(message);
        } else if (job->apply) {
            s_preview = false;
            ShowFontList();
            return;
        } else if (s_preview) {
            s_preview_resource = job->resource;
            ShowPreview();
        }
    }
    if (s_preview) {
        if (s_preview_resource && !UiFontPreview(s_preview_resource)) {
            s_preview = false;
            ShowFontList();
        }
        return;
    }
    if (s_shown_file != UiFontFile()) {
        UpdateFontRows();
    }
    if (s_memory_wait && FirmwarePsramCanAllocate(0)) {
        RequestFontPage(s_requested_page);
    }
    SdDirectoryPage::Result result;
    if (!s_scan_loading || !s_directory.Poll(result)) {
        return;
    }
    ApplyFontPageResult(result);
}

static void ApplyFontPageResult(const SdDirectoryPage::Result& result) {
    FirmwareMemoryDemand demand(0);
    s_scan_loading = false;
    if (!result.ok) {
        FinishFontScan();
        ScreenShowToast(LangString_SETTINGS_FONT_UNABLE_TO_READ_THE_FONT_LIST_TRY_AGAIN_LATER);
        return;
    }
    for (const auto& entry : result.entries) {
        if (!FirmwarePsramCanAllocate(kFontRowMemoryEstimate)) {
            ESP_LOGW(TAG, "operation=list stage=append result=memory_reserve fallback=partial_list");
            FinishFontScan();
            ScreenShowToast(LangString_SETTINGS_FONT_NOT_ENOUGH_MEMORY_TRY_AGAIN_LATER);
            return;
        }
        const auto slash = entry.path.find_last_of('/');
        const uint32_t before = lv_obj_get_child_count(s_list);
        AddFontRow(entry.path.c_str() + (slash == std::string::npos ? 0 : slash + 1));
        if (lv_obj_get_child_count(s_list) == before) {
            FinishFontScan();
            ScreenShowToast(LangString_SETTINGS_FONT_NOT_ENOUGH_MEMORY_TRY_AGAIN_LATER);
            return;
        }
    }
    if (result.more && !result.entries.empty()) {
        RequestFontPage(result.page + 1);
        return;
    }
    FinishFontScan();
}

static void BuildFontList() {
    SettingsScreen::SetTitle(LangString_SETTINGS_FONT_SYSTEM_FONT);
    s_preview_resource.reset();
    s_directory.Cancel();
    s_memory_wait = false;
    s_list_scroll = 0;
    if (s_list_section) {
        lv_obj_delete(s_list_section);
    }
    s_list_section = SettingsCreateSection(s_viewport, LangString_SETTINGS_FONT_AVAILABLE_FONTS);
    s_list = SettingsCreateListGroup(s_list_section);
    AddFontRow("");
    if (lv_obj_get_child_count(s_list) == 0) {
        ESP_LOGE(TAG, "operation=list stage=default_row result=unavailable");
        return;
    }
    lv_obj_update_layout(s_viewport);
    const int row_height = std::max<int>(1, lv_obj_get_height(lv_obj_get_child(s_list, 0)));
    s_font_batch = std::max<int>(1, lv_obj_get_content_height(s_viewport) / row_height);
    lv_obj_add_flag(s_list_section, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_font_help, LV_OBJ_FLAG_HIDDEN);
    lv_obj_scroll_to_y(s_viewport, 0, LV_ANIM_OFF);
    RequestFontPage(0);
}

void SettingsFontTab_Build(lv_obj_t* page) {
    SettingsFontTab_Reset();
    s_root = page;
    SettingsSetPagedRange(page, 0, 0);
    lv_obj_update_layout(page);
    s_viewport = lv_obj_create(page);
    lv_obj_remove_style_all(s_viewport);
    lv_obj_set_size(s_viewport, lv_pct(100), lv_obj_get_content_height(page));
    lv_obj_set_flex_flow(s_viewport, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_viewport, kSettingsSectionGap, 0);
    ScreenConfigurePagedViewport(s_viewport, false, FontViewportGesture, nullptr, page);
    s_font_help = SettingsCreateSection(s_viewport, LangString_SETTINGS_FONT_OFFICIAL_GUIDE);
    auto* guide = SettingsCreateListGroup(s_font_help);
    SettingsCreateListRow(guide, LangString_SETTINGS_FONT_OPERATION_HELP, "", [](lv_event_t* event) {
        SettingsShowBookFontHelp(lv_obj_get_screen(lv_event_get_target_obj(event)));
    });
    s_page.Bind(page, {PollFontPage, nullptr, SettingsFontTab_Reset, 100}, true);
    s_mount_generation = SdAccessMountGeneration();
    BuildFontList();
}

void SettingsFontTab_Reset() {
    s_page.Unbind();
    if (s_root && lv_obj_is_valid(s_root)) {
        SettingsSetPagedRange(s_root, 0, 1);
    }
    s_directory.Cancel();
    s_load.reset();
    s_root = s_viewport = s_list = s_list_section = s_font_help = s_preview_page = nullptr;
    s_scan_loading = s_memory_wait = false;
    s_preview = false;
    s_preview_pending = false;
    s_selected.clear();
    s_shown_file.clear();
    s_preview_resource.reset();
}

bool SettingsFontTab_Back() {
    if (!s_root || !s_preview) {
        return false;
    }
    s_preview = false;
    s_preview_pending = false;
    s_load.reset();
    ShowFontList();
    return true;
}

bool SettingsFontTab_Scroll(int direction) {
    if (!s_viewport || s_scan_loading || s_memory_wait ||
        (s_load && !s_load->done.load(std::memory_order_acquire))) {
        return false;
    }
    return ScreenScrollViewportPage(s_viewport, direction, s_preview ? nullptr : s_list);
}
