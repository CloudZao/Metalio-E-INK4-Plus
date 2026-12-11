#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <esp_log.h>
#include <font_awesome.h>
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/widgets/fixed_footer.h"
#include "ui/apps/app_store/app_store_screen.h"
#include "ui/apps/settings/settings_common.h"
#include "assets/lang_app_store.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "infra/storage/sd_paths.h"
#include "infra/diagnostics/firmware_memory.h"
#include "business/app_store/app_store_icons.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/storage/settings.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/widgets/ime/zh_CN/screen_pinyin_input.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/runtime/screen_common_nav.h"

LV_FONT_DECLARE(font_awesome_30_1);

// 默认分类展示全部应用。
enum class AppStoreScreenFilter { All, Recommend, Game, Office, Puzzle, Focus, Trend };

struct AppStoreScreenPage {
    ScreenFixedFooter detail_frame;  // 详情滚动内容与固定操作区

    std::optional<PowerNeedHold> network_hold;                // 前台页面软保网，离页或待机时释放
    std::optional<PowerNeedHold> install_hold;                // 安装队列存续期间禁止待机
    std::vector<AppStoreItem> queue;                          // 按用户选择顺序串行安装，最多为目录应用数
    AppStoreItem installing;                                  // 当前操作目标，与详情选择独立
    uint32_t progress_tick = 0;                               // 墨水屏进度刷新限频
    unsigned progress_percent = 101;                          // 最近显示的百分比
    bool progress_verifying = false;                          // 最近显示的校验阶段
    bool active = false;                                      // 当前页面已加载
    bool standby = false;                                     // 待机暂停轮询和网络请求
    bool reload_on_wake = false;                              // 有在途操作时，唤醒后重新读取实际安装状态
    lv_obj_t* root = nullptr;                                 // 页面根对象
    lv_obj_t* list_frame = nullptr;                           // 列表外框
    lv_obj_t* count = nullptr;                                // 当前筛选及应用数量
    lv_obj_t* list = nullptr;                                 // 横向应用行列表
    lv_obj_t* page_label = nullptr;                           // 底栏页码 current/total
    lv_obj_t* detail_title = nullptr;                         // 详情标题
    lv_obj_t* toolbar = nullptr;                              // 筛选与刷新工具栏
    lv_obj_t* search_row = nullptr;                           // 标题与工具栏之间的搜索框
    lv_obj_t* search_input = nullptr;                         // 搜索输入
    lv_obj_t* search_clear = nullptr;                         // 清空搜索
    lv_obj_t* search_panel = nullptr;                         // 拼音输入遮罩层
    lv_obj_t* search_keyboard = nullptr;                      // 拼音键盘
    UiModal search_modal;                                    // 搜索输入期间的按键与离页处理
    lv_obj_t* refresh_button = nullptr;                       // 刷新入口
    lv_obj_t* notice = nullptr;                               // 仅覆盖标题区域的通知
    lv_obj_t* filter_button = nullptr;                        // 工具栏左侧筛选入口
    lv_obj_t* filter_overlay = nullptr;                       // 点击外部关闭的悬浮筛选层
    lv_obj_t* filters = nullptr;                              // 带边框的筛选面板
    lv_obj_t* choices[7] = {};                                // 应用类别筛选按钮
    lv_obj_t* status = nullptr;                               // 仅显示空状态
    lv_obj_t* detail = nullptr;                               // 应用详情页面层
    bool detail_expanded[2] = {true, true};                   // 应用描述与更新说明分别保存展开状态
    lv_obj_t* detail_buttons[4] = {};                         // 打开、检查更新、删除、反馈
    lv_obj_t* confirmation = nullptr;                         // 删除确认框
    lv_obj_t* feedback = nullptr;                             // 反馈输入层
    lv_obj_t* feedback_input = nullptr;                       // 反馈正文
    lv_obj_t* feedback_keyboard = nullptr;                    // 反馈拼音键盘
    lv_obj_t* feedback_footer = nullptr;                      // 键盘收起后的提交栏
    UiModal feedback_modal;                                  // 反馈输入期间的按键与离页处理
    AppStoreScreenFilter filter = AppStoreScreenFilter::All;  // 当前生效条件
    AppStoreOperation pending_operation = AppStoreOperation::Scan;  // 当前工作类型
    bool expanded = false;    // 筛选是否展开
    bool empty = true;        // 当前筛选没有应用
    uint32_t retry_tick = 0;  // 跨页面请求收尾后的有限频率重试
    bool loading = false;     // 本地扫描与远端获取组成的一轮刷新
    AppStoreOperation next_load = AppStoreOperation::Scan;  // 等待启动的加载阶段
    bool catalog_failed = false;                                        // 最近一次目录请求失败
    bool catalog_stale = false;                                         // 队列处理完后刷新不可用版本所在的目录
    bool notice_sticky = false;                                         // 进度通知保留到阶段结束
    uint32_t notice_tick = 0;                                           // 结果通知开始时间
    AppStoreItem update_candidate;                                      // 已检查并等待用户确认的版本快照
    AppStoreItem selected;                                              // 详情或操作目标快照
    std::string server;                                                 // 已配置的商店 API 基址
    std::string scan_error;                                             // 本轮本地扫描错误，保留到加载结果提示
    std::string search_query;                                           // 应用名称搜索关键字
    AppStoreCatalogPage pagination;                                     // 在线目录进度；catalog 累计已拉取页
    size_t local_page = 1;                                              // 本地列表页，从一开始
    size_t list_pages = 1;                                              // 当前筛选结果总页数
    std::vector<AppStoreItem> catalog;                                  // UI 线程持有的已累计服务器应用
    std::vector<AppStoreItem> installed;                                // UI 线程持有的已安装应用
    std::shared_ptr<AppStoreResult> pending;                      // 在途操作
};

static constexpr int kStoreSearchH = 84;   // 与工具栏同高
static constexpr int kStoreSearchGap = 12; // 搜索框与工具栏间距
// 列表下边与百问底栏操作条下边线对齐（操作条 BOTTOM_MID 且 y=-UiSy(4)）
static constexpr lv_coord_t kStoreListBottomInset = UiSy(4);
static constexpr lv_coord_t kStorePageLabelH = UiSy(28);  // 框内页码带，对齐百问 kPageIndicatorH

static constexpr lv_coord_t kStoreListIcon = UiSx(84);
static constexpr lv_coord_t kStoreListRowMin = UiSy(96);
static constexpr lv_coord_t kStoreListPadVer = UiSy(12);
static constexpr lv_coord_t kStoreListPadHor = UiSx(6);
static constexpr lv_coord_t kStoreListPadCol = UiSx(16);
static constexpr lv_coord_t kStoreListTextGap = UiSy(6);
static constexpr lv_coord_t kStoreListActionW = UiSx(96);
static constexpr lv_coord_t kStoreListActionH = UiSy(42);
static size_t StoreListPageSize(lv_obj_t* list) {
    lv_obj_update_layout(list);
    const int height = lv_obj_get_content_height(list);
    const int text_height = UiFont(UiFontRole::Large)->line_height +
                            2 * UiFont(UiFontRole::Caption)->line_height + 2 * kStoreListTextGap;
    const int row_body = std::max<int>(kStoreListRowMin,
                                      std::max<int>(kStoreListIcon, text_height) + 2 * kStoreListPadVer);
    const int row_pitch = row_body + 1;
    if (height <= 0) {
        return 1;
    }
    // n 行占 n * body + (n - 1) 条分隔线
    return std::max<size_t>(1, static_cast<size_t>((height + 1) / row_pitch));
}

struct AppStoreScreenRow {
    AppStoreScreenPage* page;    // 所属页面，仅在 UI 线程访问
    AppStoreItem item;           // 行内应用快照
    bool installed;              // 操作按钮是否打开应用
    lv_obj_t* action = nullptr;  // 安装、打开或取消按钮
};

static UiPageLifecycle s_page_lifecycle;

static constexpr lv_obj_flag_t kAppStoreClosingLayer = LV_OBJ_FLAG_USER_3;  // 根容器持有的待清理页面层

static AppStoreScreenPage* s_current = nullptr;
static AppStoreItem s_return_item;
static AppStoreScreenFilter s_return_filter = AppStoreScreenFilter::All;

static const AppStoreItem* Find(const std::vector<AppStoreItem>& items, const std::string& id) {
    for (const auto& item : items) {
        if (item.app_id == id) {
            return &item;
        }
    }
    return nullptr;
}

static const AppStoreItem* AvailableUpdate(const AppStoreScreenPage* page, const std::string& id) {
    const auto* local = Find(page->installed, id);
    const auto* remote = Find(page->catalog, id);
    if (!local || !remote || !AppStoreNewer(remote->version, local->version)) {
        return nullptr;
    }
    return remote;
}

static bool ContainsIgnoreAsciiCase(const std::string& text, const std::string& query) {
    return query.empty() || std::search(text.begin(), text.end(), query.begin(), query.end(),
        [](unsigned char a, unsigned char b) {
            const auto lower = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
            return lower(a) == lower(b);
        }) != text.end();
}

static bool NameMatches(const AppStoreItem& item, const std::string& query) {
    return ContainsIgnoreAsciiCase(item.name, query) || ContainsIgnoreAsciiCase(item.name_en, query);
}

static bool EqualsIgnoreAsciiCase(const std::string& text, const char* value) {
    return text.size() == std::strlen(value) && ContainsIgnoreAsciiCase(text, value);
}

static bool CategoryMatches(const AppStoreItem& item, AppStoreScreenFilter filter) {
    if (filter == AppStoreScreenFilter::All) {
        return true;
    }
    static const char* zh[] = {"", "推荐", "游戏", "办公", "益智", "专注", "潮流"};
    static const char* en[] = {"", "Recommended", "Games", "Office", "Puzzle", "Focus", "Trend"};
    const int index = static_cast<int>(filter);
    return EqualsIgnoreAsciiCase(item.category, zh[index]) || EqualsIgnoreAsciiCase(item.category, en[index]) ||
           EqualsIgnoreAsciiCase(item.category_en, zh[index]) || EqualsIgnoreAsciiCase(item.category_en, en[index]);
}

static void Layout(AppStoreScreenPage* page);
static void Render(AppStoreScreenPage* page);
static void RefreshStoreSearchClear(AppStoreScreenPage* page);
static void ApplyStoreSearch(AppStoreScreenPage* page, const char* query);
static void CloseStoreSearch(bool apply);
static void OpenStoreSearch(lv_event_t* event);

static UiModal s_window_modal;

static void Fixed(lv_obj_t* object) {
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(object, UiColorBackground(), 0);
    lv_obj_set_style_text_color(object, UiColorForeground(), 0);
    lv_obj_set_style_border_color(object, UiColorForeground(), 0);
    lv_obj_set_style_shadow_width(object, 0, 0);
}

static lv_obj_t* Container(lv_obj_t* parent) {
    auto* object = lv_obj_create(parent);
    Fixed(object);
    lv_obj_set_style_border_width(object, 0, 0);
    lv_obj_set_style_pad_all(object, 0, 0);
    lv_obj_set_style_radius(object, 0, 0);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_CLICKABLE);
    return object;
}

static void Frame(lv_obj_t* object, int border, int offset) {
    lv_obj_set_style_border_width(object, border, 0);
    lv_obj_set_style_border_post(object, true, 0);
    lv_obj_set_style_radius(object, 12, 0);
    lv_obj_set_style_shadow_color(object, UiColorForeground(), 0);
    lv_obj_set_style_shadow_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(object, 1, 0);
    lv_obj_set_style_shadow_offset_x(object, offset, 0);
    lv_obj_set_style_shadow_offset_y(object, offset, 0);
}

static bool FlipStoreList(int direction);

static bool ScrollStorePage(int direction) {
    auto* page = s_current;
    if (!page || page->expanded || page->confirmation || page->search_panel || page->feedback) {
        return false;
    }
    if (page->detail) {
        return ScreenScrollViewportPage(page->detail_frame.Content(), direction, nullptr);
    }
    return FlipStoreList(direction);
}

static void StoreViewportGesture(lv_event_t* event) {
    ScreenHandlePagedGesture(event, [](void*, int direction) { return ScrollStorePage(direction); }, nullptr);
}

static lv_obj_t* Label(lv_obj_t* parent, const char* text, int width, UiFontRole role = UiFontRole::Body) {
    auto* label = lv_label_create(parent);
    lv_obj_set_width(label, width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(label, UiFont(role), 0);
    lv_label_set_text(label, text);
    return label;
}

static lv_obj_t* Title(lv_obj_t* parent, const char* text, int top) {
    auto* title = Label(parent, text, LV_HOR_RES - 48, UiFontRole::Title);
    const auto* bold = UiFont(UiFontRole::TitleEmphasis);
    lv_obj_set_style_text_font(title, bold ? bold : UiFont(UiFontRole::Title), 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(title, 24, top + 24);
    return title;
}

static void BackButton(lv_obj_t* parent, lv_obj_t* title, lv_event_cb_t callback, void* context) {
    auto* back = SettingsCreateBackButton(parent, nullptr);
    lv_obj_update_layout(title);
    lv_obj_set_pos(back, UiSx(6), lv_obj_get_y(title) + (lv_obj_get_height(title) - UiSy(48)) / 2);
    lv_obj_add_event_cb(back, callback, LV_EVENT_CLICKED, context);
    lv_obj_move_foreground(back);
}

static lv_obj_t* Button(lv_obj_t* parent, const char* text, int width, int height, lv_event_cb_t callback,
                        void* context, bool primary = false) {
    auto* button = lv_button_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(button, LV_OPA_50, LV_STATE_DISABLED);
    Fixed(button);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_border_width(button, 2, 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_radius(button, 10, 0);
    lv_obj_set_style_pad_all(button, 6, 0);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_EVENT_BUBBLE);
    if (primary) {
        lv_obj_set_style_bg_color(button, UiColorForeground(), 0);
        lv_obj_set_style_text_color(button, UiColorBackground(), 0);
    }
    auto* label = Label(button, text, width - 16, UiFontRole::Body);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    ScreenLayoutTextButton(button, label, height);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, context);
    return button;
}

static void Icon(lv_obj_t* parent, const AppStoreItem& item, int edge) {
    auto* icon = lv_image_create(parent);
    AppStoreIconsSetSource(icon, AppStoreIconsSource(item), edge);
    lv_obj_set_size(icon, edge, edge);
    lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CONTAIN);
    lv_image_set_antialias(icon, false);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE);
}

static void Details(AppStoreScreenPage* page);

static void RefreshStoreSearchClear(AppStoreScreenPage* page) {
    lv_obj_set_flag(page->search_clear, LV_OBJ_FLAG_HIDDEN, lv_textarea_get_text(page->search_input)[0] == '\0');
}

static void ApplyStoreSearch(AppStoreScreenPage* page, const char* query) {
    if (page->search_query != query) {
        page->search_query = query;
        page->local_page = 1;
        Render(page);
    }
}

static void CloseStoreSearch(bool apply) {
    auto* page = s_current;
    if (!page || !page->search_panel) {
        return;
    }
    if (apply) {
        ApplyStoreSearch(page, lv_textarea_get_text(page->search_input));
    } else {
        lv_textarea_set_text(page->search_input, page->search_query.c_str());
    }
    lv_obj_remove_state(page->search_input, LV_STATE_FOCUSED);
    lv_obj_set_style_opa(page->search_input, LV_OPA_TRANSP, LV_PART_CURSOR);
    page->search_modal.Unbind();
    lv_obj_delete(page->search_panel);
    page->search_panel = nullptr;
    page->search_keyboard = nullptr;
}

static void OpenStoreSearch(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    if (!page || page->search_panel || page->detail || page->confirmation) {
        return;
    }
    page->expanded = false;
    Layout(page);
    auto* panel = lv_obj_create(page->root);
    page->search_panel = panel;
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, lv_pct(100), lv_pct(100));
    Fixed(panel);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(panel, [](lv_event_t* e) {
        if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
            CloseStoreSearch(false);
        }
    }, LV_EVENT_CLICKED, nullptr);
    auto* keyboard = ScreenPinyinInputCreate(panel, page->search_input, []() { CloseStoreSearch(true); });
    if (!keyboard) {
        lv_obj_delete(panel);
        page->search_panel = nullptr;
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
        return;
    }
    page->search_keyboard = keyboard;
    lv_obj_set_style_opa(page->search_input, LV_OPA_COVER, LV_PART_CURSOR);
    lv_obj_add_state(page->search_input, LV_STATE_FOCUSED);
    page->search_modal.Bind(panel, [](void*) { CloseStoreSearch(false); });
    lv_obj_move_foreground(page->search_row);
}

static bool CanOpen(const AppStoreScreenPage* page) {
    return !page->pending || page->pending_operation == AppStoreOperation::Scan ||
           page->pending_operation == AppStoreOperation::Refresh;
}

static bool Working(const AppStoreScreenPage* page) {
    return page->loading || page->pending || !page->queue.empty();
}

static bool CurrentInstall(const AppStoreScreenPage* page, const std::string& id) {
    return page->pending &&
           (page->pending_operation == AppStoreOperation::Install ||
            page->pending_operation == AppStoreOperation::Update) &&
           page->installing.app_id == id;
}

static bool HasDownloads(const AppStoreScreenPage* page) {
    return !page->queue.empty() || CurrentInstall(page, page->installing.app_id);
}

static bool Queued(const AppStoreScreenPage* page, const std::string& id) {
    return Find(page->queue, id) || CurrentInstall(page, id);
}

static std::string InstallStatus(const AppStoreScreenPage* page, const std::string& id) {
    if (!CurrentInstall(page, id)) {
        return Find(page->queue, id) ? LangString_STORE_QUEUED : "";
    }
    if (page->pending->cancelled.load()) {
        return LangString_STORE_CANCELLING;
    }
    const auto& progress = page->pending->progress;
    const size_t total = progress.total.load(), bytes = progress.bytes.load();
    if (!total) {
        return LangString_STORE_INSTALLING;
    }
    if (progress.verifying.load()) {
        return LangString_STORE_VERIFYING;
    }
    char text[8];
    std::snprintf(text, sizeof(text), "%u%%", unsigned(bytes * 100 / total));
    return text;
}

static void ActionText(lv_obj_t* button, const AppStoreScreenPage* page, const std::string& id, bool installed) {
    const bool queued = Queued(page, id);
    auto* label = lv_obj_get_child(button, 0);
    const auto status = InstallStatus(page, id);
    const bool update = AvailableUpdate(page, id) != nullptr;
    lv_label_set_text(label, queued ? status.c_str()
                           : update ? LangString_STORE_UPDATE
                           : installed ? LangString_STORE_RUN : LangString_STORE_INSTALL);
    lv_obj_set_style_text_font(label, UiFont(queued ? UiFontRole::Caption : UiFontRole::Title), 0);
}

static bool CanInstall(const AppStoreScreenPage* page) {
    return !page->standby && !page->loading &&
           (!page->pending || page->pending_operation == AppStoreOperation::Install ||
            page->pending_operation == AppStoreOperation::Update);
}

static void PumpQueue(AppStoreScreenPage* page);
static void QueueInstall(AppStoreScreenPage* page, const AppStoreItem& item);

static void CancelInstall(AppStoreScreenPage* page, const std::string& id) {
    if (CurrentInstall(page, id)) {
        page->pending->cancelled.store(true);
        page->progress_tick = 0;
        page->notice_sticky = false;
        lv_obj_add_flag(page->notice, LV_OBJ_FLAG_HIDDEN);
    } else {
        page->queue.erase(std::remove_if(page->queue.begin(), page->queue.end(),
                                         [&](const AppStoreItem& item) { return item.app_id == id; }),
                          page->queue.end());
        if (!Working(page)) {
            page->install_hold.reset();
        }
    }
}

static void Layout(AppStoreScreenPage* page) {
    const int bar = ScreenStatusBarHeight();
    const int search_top = bar + 8;
    const int toolbar_top = search_top + kStoreSearchH + kStoreSearchGap;
    const int top = toolbar_top + kStoreSearchH + 16;
    if (page->search_row) {
        lv_obj_set_pos(page->search_row, 20, search_top);
        lv_obj_set_size(page->search_row, LV_HOR_RES - 40, kStoreSearchH);
    }
    if (page->toolbar) {
        lv_obj_set_pos(page->toolbar, 20, toolbar_top);
        lv_obj_set_size(page->toolbar, LV_HOR_RES - 40, kStoreSearchH);
    }
    if (page->filters) {
        lv_obj_set_pos(page->filters, 20, top);
    }
    lv_obj_set_pos(page->list_frame, 20, top);
    lv_obj_set_size(page->list_frame, LV_HOR_RES - 40, LV_VER_RES - top - kStoreListBottomInset);
    if (page->page_label) {
        lv_obj_set_width(page->page_label, LV_PCT(100));
        lv_obj_set_height(page->page_label, kStorePageLabelH);
    }
    lv_obj_move_foreground(page->status);
    if (page->expanded) {
        lv_obj_remove_flag(page->filter_overlay, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(page->filter_overlay);
    } else {
        lv_obj_add_flag(page->filter_overlay, LV_OBJ_FLAG_HIDDEN);
    }
    const bool searching = !page->search_query.empty();
    const bool no_installed = !searching && page->filter == AppStoreScreenFilter::All && page->catalog_failed &&
                              page->catalog.empty();
    lv_label_set_text(page->status, no_installed ? LangString_STORE_NO_INSTALLED
                                    : searching || page->filter != AppStoreScreenFilter::All
                                        ? LangString_STORE_NO_MATCH
                                        : LangString_STORE_EMPTY);
    lv_obj_set_style_text_align(page->status, LV_TEXT_ALIGN_CENTER, 0);
    if (page->detail || !page->empty || Working(page)) {
        lv_obj_add_flag(page->status, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(page->status, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(page->status, LV_ALIGN_CENTER, 0, top / 2);
    }
    const bool notice_visible = !lv_obj_has_flag(page->notice, LV_OBJ_FLAG_HIDDEN);
    if (page->detail_title) {
        lv_obj_set_flag(page->detail_title, LV_OBJ_FLAG_HIDDEN, notice_visible);
    }
    if (notice_visible) {
        lv_obj_move_foreground(page->notice);
    }
}

static void Notice(AppStoreScreenPage* page, const char* text, bool sticky = false) {
    page->notice_sticky = sticky;
    page->notice_tick = lv_tick_get();
    lv_label_set_text(page->notice, text);
    lv_obj_align(page->notice, LV_ALIGN_TOP_MID, 0, ScreenStatusBarHeight() + 8);
    lv_obj_remove_flag(page->notice, LV_OBJ_FLAG_HIDDEN);
    Layout(page);
}

static void SetBlocked(lv_obj_t* button, bool blocked) {
    if (blocked) {
        lv_obj_add_state(button, LV_STATE_DISABLED);
    } else {
        lv_obj_remove_state(button, LV_STATE_DISABLED);
    }
}

static void Feedback(AppStoreScreenPage* page) {
    const char* labels[] = {LangString_STORE_CAT_OFFICIAL, LangString_STORE_CAT_RECOMMEND, LangString_STORE_CAT_GAME,
                            LangString_STORE_CAT_OFFICE,   LangString_STORE_CAT_PUZZLE,    LangString_STORE_CAT_FOCUS,
                            LangString_STORE_CAT_TREND};
    unsigned counts[7] = {};
    unsigned matched = 0;
    auto count_item = [&](const AppStoreItem& item) {
        ++counts[0];
        for (int i = 1; i < 7; ++i) {
            if (CategoryMatches(item, static_cast<AppStoreScreenFilter>(i))) {
                ++counts[i];
            }
        }
        if (CategoryMatches(item, page->filter) && NameMatches(item, page->search_query)) {
            ++matched;
        }
    };
    for (const auto& remote : page->catalog) {
        const auto* local = Find(page->installed, remote.app_id);
        count_item(local ? *local : remote);
    }
    for (const auto& item : page->installed) {
        if (!Find(page->catalog, item.app_id)) {
            count_item(item);
        }
    }
    lv_label_set_text_fmt(page->count, "%s %u", labels[static_cast<int>(page->filter)], matched);
    for (int i = 0; i < 7; ++i) {
        lv_label_set_text_fmt(lv_obj_get_child(page->choices[i], 0), "%s %u", labels[i], counts[i]);
    }
    Layout(page);
    SetBlocked(page->refresh_button, Working(page));
    for (unsigned i = 0; i < lv_obj_get_child_count(page->list); ++i) {
        auto* object = lv_obj_get_child(page->list, i);
        auto* row = static_cast<AppStoreScreenRow*>(lv_obj_get_user_data(object));
        if (row) {
            auto* action = row->action;
            const bool queued = Queued(page, row->item.app_id);
            const bool update = AvailableUpdate(page, row->item.app_id) != nullptr;
            ActionText(action, page, row->item.app_id, row->installed);
            SetBlocked(action, queued ? (CurrentInstall(page, row->item.app_id) && page->pending->cancelled.load())
                               : update || !row->installed ? !CanInstall(page)
                                                           : !CanOpen(page));
        }
    }
    for (int i = 0; i < 4; ++i) {
        auto* button = page->detail_buttons[i];
        if (button) {
            if (i == 1) {
                SetBlocked(button, Working(page) && !HasDownloads(page));
                continue;
            }
            if (i != 0) {
                SetBlocked(button, Working(page));
                continue;
            }
            const bool installed = Find(page->installed, page->selected.app_id);
            const bool update = AvailableUpdate(page, page->selected.app_id) != nullptr;
            const bool queued = Queued(page, page->selected.app_id);
            ActionText(button, page, page->selected.app_id, installed);
            SetBlocked(button, queued ? (CurrentInstall(page, page->selected.app_id) && page->pending->cancelled.load())
                              : update || !installed ? !CanInstall(page)
                                                     : !CanOpen(page));
        }
    }
}

static bool Start(AppStoreScreenPage* page, AppStoreOperation operation, const AppStoreItem& item = {},
                  size_t number = 1, const std::string& message = {}) {
    if (page->pending || page->standby) {
        return false;
    }
    if (operation != AppStoreOperation::Scan && operation != AppStoreOperation::Remove &&
        operation != AppStoreOperation::Feedback &&
        !AppStoreNormalizeServer(page->server)) {
        ESP_LOGW("AppStore", "operation=start stage=server_config result=invalid");
        Notice(page, LangString_STORE_SERVER_ERROR);
        return false;
    }
    if (operation == AppStoreOperation::PageFetch &&
        !FirmwarePsramCanAllocate(sizeof(AppStoreItem) * (page->catalog.size() + 1))) {
        ESP_LOGW("AppStore", "operation=catalog stage=prefetch result=memory_budget count=%zu", page->catalog.size());
        Notice(page, LangString_STORE_MEMORY_ERROR);
        return false;
    }
    if (AppStoreBusy()) {
        Notice(page, LangString_STORE_BUSY);
        return false;
    }
    auto pagination = page->pagination;
    pagination.number = number;
    if (operation == AppStoreOperation::Refresh) {
        pagination = AppStoreCatalogPage{};
    }
    auto result = AppStoreSubmit(operation, page->server, item, std::move(pagination), message);
    if (!result) {
        Notice(page, LangString_STORE_MEMORY_ERROR);
        return false;
    }
    page->installing = item;
    page->progress_percent = 101;
    page->progress_verifying = false;
    page->progress_tick = 0;
    page->pending = result;
    page->pending_operation = operation;
    const char* progress =
        operation == AppStoreOperation::Scan     ? LangString_STORE_READING_INSTALLED
        : operation == AppStoreOperation::Detail ? LangString_STORE_FETCHING_DETAIL
        : (operation == AppStoreOperation::Refresh || operation == AppStoreOperation::PageFetch)
            ? LangString_STORE_FETCHING
        : operation == AppStoreOperation::CheckUpdate ? LangString_STORE_CHECKING
        : operation == AppStoreOperation::Remove      ? LangString_STORE_REMOVING
        : operation == AppStoreOperation::Feedback    ? LangString_STORE_FEEDBACK_SENDING
                                                            : LangString_STORE_INSTALLING;
    // 事件回调内保留被点击按钮，只更新通知与可用状态。
    if (operation == AppStoreOperation::Install || operation == AppStoreOperation::Update) {
        page->notice_sticky = false;
        lv_obj_add_flag(page->notice, LV_OBJ_FLAG_HIDDEN);
    } else {
        Notice(page, progress, true);
    }
    Feedback(page);
    return true;
}

static void PumpQueue(AppStoreScreenPage* page) {
    if (page->pending || page->standby || page->queue.empty() || AppStoreBusy()) {
        return;
    }
    const AppStoreItem item = page->queue.front();
    page->queue.erase(page->queue.begin());
    const auto operation =
        Find(page->installed, item.app_id) ? AppStoreOperation::Update : AppStoreOperation::Install;
    if (!Start(page, operation, item)) {
        page->queue.clear();
        page->install_hold.reset();
    }
    Feedback(page);
}

static void QueueInstall(AppStoreScreenPage* page, const AppStoreItem& item) {
    if (Queued(page, item.app_id)) {
        CancelInstall(page, item.app_id);
        Feedback(page);
        return;
    }
    if (!CanInstall(page) || page->queue.size() >= 32) {
        return;
    }
    page->queue.push_back(item);
    if (!page->install_hold) {
        page->install_hold.emplace(PowerNeed::OtaDownload);
    }
    PumpQueue(page);
    Feedback(page);
}

static void TryLoad(AppStoreScreenPage* page) {
    if (!page->loading || page->pending || AppStoreBusy()) {
        return;
    }
    page->retry_tick = lv_tick_get();
    if (!Start(page, page->next_load)) {
        if (page->next_load == AppStoreOperation::Refresh) {
            page->catalog_failed = true;
        }
        page->loading = false;
        Feedback(page);
    }
}

static void BeginRefresh(AppStoreScreenPage* page) {
    if (Working(page) || page->standby) {
        return;
    }
    page->loading = true;
    page->next_load = AppStoreOperation::Scan;
    page->scan_error.clear();
    page->expanded = false;
    Notice(page, LangString_STORE_READING_INSTALLED, true);
    Feedback(page);
    TryLoad(page);
}

static void Refresh(lv_event_t* event) {
    BeginRefresh(static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event)));
}

static void DeferLayerDeletion(lv_obj_t* layer) {
    if (layer != nullptr) {
        // 事件中的控件保留到下次页面轮询；根容器继续持有它，不依赖异步队列接纳。
        lv_obj_add_flag(layer, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_HIDDEN | kAppStoreClosingLayer));
    }
}

static void DeleteClosedLayers(AppStoreScreenPage* page) {
    uint32_t index = 0;
    while (index < lv_obj_get_child_count(page->root)) {
        auto* layer = lv_obj_get_child(page->root, index);
        if (lv_obj_has_flag(layer, kAppStoreClosingLayer)) {
            lv_obj_delete(layer);
        } else {
            ++index;
        }
    }
}

static void CloseConfirmation(AppStoreScreenPage* page) {
    DeferLayerDeletion(page->confirmation);
    page->confirmation = nullptr;
    page->update_candidate = {};
}

static void CloseFeedback(AppStoreScreenPage* page) {
    if (!page || !page->feedback) {
        return;
    }
    page->feedback_modal.Unbind();
    DeferLayerDeletion(page->feedback);
    page->feedback = nullptr;
    page->feedback_input = nullptr;
    page->feedback_keyboard = nullptr;
    page->feedback_footer = nullptr;
}

static bool Inside(const lv_obj_t* object, const lv_obj_t* ancestor) {
    while (object) {
        if (object == ancestor) {
            return true;
        }
        object = lv_obj_get_parent(object);
    }
    return false;
}

static void ShowFeedbackKeyboard(AppStoreScreenPage* page, bool show) {
    if (!page->feedback_keyboard || !page->feedback_footer) {
        return;
    }
    if (show) {
        lv_obj_remove_flag(page->feedback_keyboard, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(page->feedback_footer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_state(page->feedback_input, LV_STATE_FOCUSED);
        lv_obj_set_style_opa(page->feedback_input, LV_OPA_COVER, LV_PART_CURSOR);
    } else {
        lv_obj_add_flag(page->feedback_keyboard, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(page->feedback_footer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_state(page->feedback_input, LV_STATE_FOCUSED);
        lv_obj_set_style_opa(page->feedback_input, LV_OPA_TRANSP, LV_PART_CURSOR);
    }
    EpdRequestScreenChange();
    lv_obj_invalidate(page->root);
}

static void FeedbackOutsideClick(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    auto* target = lv_event_get_target_obj(event);
    if (!page || !page->feedback_keyboard || Inside(target, page->feedback_keyboard)) {
        return;
    }
    if (lv_obj_has_flag(page->feedback_keyboard, LV_OBJ_FLAG_HIDDEN)) {
        if (Inside(target, page->feedback_input)) {
            ShowFeedbackKeyboard(page, true);
        }
        return;
    }
    ShowFeedbackKeyboard(page, false);
}

static void SubmitFeedback(AppStoreScreenPage* page) {
    if (!page || !page->feedback_input) {
        return;
    }
    const char* text = lv_textarea_get_text(page->feedback_input);
    if (!text || text[0] == '\0') {
        ScreenShowToast(LangString_STORE_FEEDBACK_EMPTY);
        return;
    }
    const auto* installed = Find(page->installed, page->selected.app_id);
    if (!installed) {
        return;
    }
    const std::string message = text;
    if (Start(page, AppStoreOperation::Feedback, *installed, 1, message)) {
        CloseFeedback(page);
    }
}

static void OpenFeedback(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    if (!page || page->feedback || page->confirmation || Working(page) || !Find(page->installed, page->selected.app_id)) {
        return;
    }
    auto* layer = Container(page->root);
    lv_obj_set_pos(layer, 0, ScreenStatusBarHeight());
    lv_obj_set_size(layer, LV_HOR_RES, LV_VER_RES - ScreenStatusBarHeight());
    lv_obj_add_flag(layer, LV_OBJ_FLAG_CLICKABLE);
    page->feedback = layer;
    page->feedback_modal.Bind(layer, [](void* context) { CloseFeedback(static_cast<AppStoreScreenPage*>(context)); }, page);
    auto* title = Title(layer, LangString_STORE_FEEDBACK_TITLE, 0);
    BackButton(layer, title, [](lv_event_t* event) {
        CloseFeedback(static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event)));
    }, page);
    const int shell_height = LV_VER_RES - ScreenStatusBarHeight() - 100;
    ScreenFixedFooter frame;
    frame.Create(layer, LV_HOR_RES - 40, shell_height, 200, UiColorForeground());
    auto* shell = frame.Root();
    lv_obj_set_pos(shell, 20, 84);
    Frame(shell, 1, 2);
    auto* footer = frame.Footer();
    page->feedback_footer = footer;
    lv_obj_set_height(footer, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(footer, 200, 0);
    lv_obj_set_style_pad_top(footer, 16, 0);
    lv_obj_set_style_pad_hor(footer, 16, 0);
    lv_obj_set_style_border_width(footer, 1, 0);
    lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(footer, 14, 0);
    lv_obj_update_layout(footer);
    const int footer_width = lv_obj_get_content_width(footer);
    auto* limit_row = Container(footer);
    lv_obj_set_size(limit_row, LV_PCT(100), 72);
    auto* limit = Label(limit_row, LangString_STORE_FEEDBACK_LIMIT, footer_width);
    lv_obj_set_style_text_align(limit, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(limit, LV_ALIGN_CENTER, 0, 0);
    Button(footer, LangString_STORE_FEEDBACK, footer_width, 72, [](lv_event_t* event) {
        SubmitFeedback(static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event)));
    }, page);
    lv_obj_add_flag(footer, LV_OBJ_FLAG_HIDDEN);
    auto* content = frame.Content();
    lv_obj_set_style_pad_all(content, 16, 0);
    auto* input = lv_textarea_create(content);
    page->feedback_input = input;
    lv_obj_remove_style_all(input);
    lv_obj_set_size(input, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_text_font(input, UiFont(), 0);
    lv_obj_set_style_text_color(input, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(input, LV_OPA_TRANSP, 0);
    lv_textarea_set_max_length(input, 300);
    lv_textarea_set_placeholder_text(input, LangString_STORE_FEEDBACK_HINT);
    lv_obj_set_style_border_color(input, UiColorForeground(), LV_PART_CURSOR);
    lv_obj_set_style_border_width(input, 2, LV_PART_CURSOR);
    lv_obj_set_style_border_side(input, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_pad_left(input, -2, LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(input, 0, LV_PART_CURSOR);
    auto* keyboard = ScreenPinyinInputCreate(layer, input, nullptr);
    if (!keyboard) {
        CloseFeedback(page);
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
        return;
    }
    page->feedback_keyboard = keyboard;
    for (lv_obj_t* object : {title, shell, content, footer, input}) {
        lv_obj_add_flag(object, LV_OBJ_FLAG_EVENT_BUBBLE);
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(input); ++i) {
        lv_obj_add_flag(lv_obj_get_child(input, i), LV_OBJ_FLAG_EVENT_BUBBLE);
    }
    lv_obj_add_event_cb(layer, FeedbackOutsideClick, LV_EVENT_CLICKED, page);
    lv_obj_add_state(input, LV_STATE_FOCUSED);
    EpdRequestScreenChange();
    lv_obj_invalidate(page->root);
}

static void CloseDetails(AppStoreScreenPage* page) {
    CloseFeedback(page);
    CloseConfirmation(page);
    if (page->detail) {
        EpdRequestScreenChange();
        DeferLayerDeletion(page->detail);
        lv_obj_invalidate(page->root);
    }
    page->detail = nullptr;
    page->detail_title = nullptr;
    std::fill(std::begin(page->detail_buttons), std::end(page->detail_buttons), nullptr);
    Layout(page);
}

static void SetFilter(AppStoreScreenPage* page, AppStoreScreenFilter filter);

static lv_obj_t* ResumeStore() {
    auto* root = AppStoreScreen::Create();
    SetFilter(s_current, s_return_filter);

    if (!s_return_item.app_id.empty()) {
        s_current->selected = s_return_item;
        s_current->installed.push_back(s_return_item);

        Details(s_current);
    }
    Layout(s_current);
    return root;
}

static void Launch(AppStoreScreenPage* page, const AppStoreItem& item) {
    s_return_filter = page->filter;
    s_return_item = page->detail ? item : AppStoreItem{};
    AppStoreScreen::Launch(item);
}

static void Run(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    if (Queued(page, page->selected.app_id)) {
        CancelInstall(page, page->selected.app_id);
        Feedback(page);
    } else if (CanOpen(page)) {
        Launch(page, page->selected);
    }
}

static void Install(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    if (const AppStoreItem* item = Find(page->catalog, page->selected.app_id)) {
        QueueInstall(page, *item);
    }
}

static void Update(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    if (HasDownloads(page)) {
        Notice(page, LangString_STORE_DOWNLOAD_BUSY);
        return;
    }
    Start(page, AppStoreOperation::CheckUpdate, page->selected);
}

static void ConfirmRemove(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    CloseConfirmation(page);
    Start(page, AppStoreOperation::Remove, page->selected);
}

static void CancelRemove(lv_event_t* event) {
    CloseConfirmation(static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event)));
}

static void Confirmation(AppStoreScreenPage* page, const char* text, const char* confirm, lv_event_cb_t callback) {
    if (!page->detail || page->confirmation) {
        return;
    }
    auto* overlay = Container(page->root);
    lv_obj_set_size(overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(overlay, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(overlay, CancelRemove, LV_EVENT_CLICKED, page);
    page->confirmation = overlay;
    s_window_modal.Bind(overlay, [](void* context) { CloseConfirmation(static_cast<AppStoreScreenPage*>(context)); }, page);
    auto* dialog = Container(overlay);
    lv_obj_set_size(dialog, LV_HOR_RES - 80, LV_SIZE_CONTENT);
    ScreenStyleDialogCard(dialog, 22);
    lv_obj_add_flag(dialog, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(dialog, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_flex_flow(dialog, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(dialog, 22, 0);
    auto* message = Label(dialog, text, LV_PCT(100), UiFontRole::Body);
    lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
    auto* row = Container(dialog);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 16, 0);
    lv_obj_update_layout(dialog);
    const int width = (lv_obj_get_content_width(row) - 16) / 2;
    Button(row, LangString_STORE_CANCEL, width, 66, CancelRemove, page);
    Button(row, confirm, width, 66, callback, page, true);
    lv_obj_center(dialog);
}

static void ConfirmUpdate(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    const AppStoreItem candidate = page->update_candidate;
    CloseConfirmation(page);
    if (candidate.app_id.empty() || !CanInstall(page)) {
        return;
    }
    page->install_hold.emplace(PowerNeed::OtaDownload);
    if (!Start(page, AppStoreOperation::Update, candidate)) {
        page->install_hold.reset();
    }
}

static void UpdateAvailable(AppStoreScreenPage* page, const AppStoreItem& candidate) {
    if (!page->detail || page->selected.app_id != candidate.app_id) {
        return;
    }
    page->update_candidate = candidate;
    char text[192];
    std::snprintf(text, sizeof(text), LangString_STORE_UPDATE_CONFIRM_FMT, candidate.version.c_str());
    Confirmation(page, text, LangString_STORE_CONFIRM, ConfirmUpdate);
}

static void Remove(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    if (Working(page)) {
        return;
    }
    Confirmation(page, LangString_STORE_REMOVE_CONFIRM, LangString_STORE_REMOVE, ConfirmRemove);
}

static std::string SizeText(size_t bytes) {
    char text[32];
    std::snprintf(text, sizeof(text), bytes >= 1048576 ? "%.1f MiB" : "%.1f KiB",
                  bytes / (bytes >= 1048576 ? 1048576.0 : 1024.0));
    return text;
}

static std::string LanguageText(const std::string& codes) {
    if (codes.empty()) {
        return LangString_STORE_NOT_PROVIDED;
    }
    std::string result;
    for (size_t begin = 0; begin < codes.size();) {
        const auto end = codes.find(',', begin);
        const auto code = codes.substr(begin, end == std::string::npos ? end : end - begin);
        if (!result.empty()) {
            result += ", ";
        }
        result += code == "zh-CN"   ? LangString_STORE_LANGUAGE_ZH
                  : code == "en-US" ? LangString_STORE_LANGUAGE_EN
                                    : code.c_str();
        if (end == std::string::npos) {
            break;
        }
        begin = end + 1;
    }
    return result;
}

static std::string UploadTimeText(const std::string& value) {
    if (value.empty() || value == "0001-01-01T00:00:00Z") {
        return LangString_STORE_NOT_PROVIDED;
    }
    return value.substr(0, 10);
}

static void SectionArrow(lv_obj_t* arrow, bool expanded) {
    static const lv_point_precise_t down[] = {{0, 0}, {8, 8}, {16, 0}};
    static const lv_point_precise_t right[] = {{0, 0}, {8, 8}, {0, 16}};
    lv_line_set_points(arrow, expanded ? down : right, 3);
}

static void ToggleDescription(lv_event_t* event) {
    auto* heading = static_cast<lv_obj_t*>(lv_event_get_current_target(event));
    auto* expanded = static_cast<bool*>(lv_obj_get_user_data(heading));
    auto* body = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
    *expanded = !*expanded;
    if (*expanded) {
        lv_obj_remove_flag(body, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(body, LV_OBJ_FLAG_HIDDEN);
    }
    SectionArrow(lv_obj_get_child(heading, -1), *expanded);
}

static void Description(AppStoreScreenPage* page, lv_obj_t* parent, const char* title, const std::string& value,
                        unsigned index) {
    auto* section = Container(parent);
    lv_obj_set_size(section, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(section, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(section, 12, 0);
    lv_obj_set_style_pad_bottom(section, 14, 0);
    lv_obj_set_style_border_width(section, index == 0 ? 1 : 0, 0);
    lv_obj_set_style_border_color(section, UiColorForeground(), 0);
    lv_obj_set_style_border_side(section, LV_BORDER_SIDE_BOTTOM, 0);
    auto* heading = Container(section);
    lv_obj_set_size(heading, LV_PCT(100), 64);
    lv_obj_set_style_pad_ver(heading, 14, 0);
    lv_obj_add_flag(heading, LV_OBJ_FLAG_CLICKABLE);
    auto* label = Label(heading, title, LV_PCT(85), UiFontRole::Large);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 0, 0);
    auto* arrow = lv_line_create(heading);
    SectionArrow(arrow, page->detail_expanded[index]);
    lv_obj_set_style_line_color(arrow, UiColorForeground(), 0);
    lv_obj_set_style_line_width(arrow, 2, 0);
    lv_obj_remove_flag(arrow, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -4, 0);
    auto* body =
        Label(section, value.empty() ? LangString_STORE_NOT_PROVIDED : value.c_str(), LV_PCT(100), UiFontRole::Body);
    if (!page->detail_expanded[index]) {
        lv_obj_add_flag(body, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_user_data(heading, &page->detail_expanded[index]);
    lv_obj_add_event_cb(heading, ToggleDescription, LV_EVENT_CLICKED, body);
}

static void Metadata(lv_obj_t* parent, const char* title, const std::string& value) {
    auto* row = Container(parent);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(row, 64, 0);
    lv_obj_set_style_pad_ver(row, 14, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(row, UiColorForeground(), 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    auto* label = Label(row, title, LV_PCT(42), UiFontRole::Caption);
    lv_obj_set_flex_grow(label, 1);
    auto* data = Label(row, value.c_str(), LV_PCT(54), UiFontRole::Body);
    lv_obj_set_style_text_align(data, LV_TEXT_ALIGN_RIGHT, 0);
}

static void Details(AppStoreScreenPage* page) {
    if (page->confirmation || page->feedback) {
        return;
    }
    const bool entering = page->detail == nullptr;
    if (page->detail) {
        lv_obj_delete(page->detail);
    }
    std::fill(std::begin(page->detail_buttons), std::end(page->detail_buttons), nullptr);
    page->detail = Container(page->root);
    lv_obj_set_pos(page->detail, 0, ScreenStatusBarHeight());
    lv_obj_set_size(page->detail, LV_HOR_RES, LV_VER_RES - ScreenStatusBarHeight());
    lv_obj_add_flag(page->detail, LV_OBJ_FLAG_CLICKABLE);
    page->detail_title = Title(page->detail, LangString_STORE_DETAILS, 0);
    BackButton(page->detail, page->detail_title, [](lv_event_t* event) {
        CloseDetails(static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event)));
    }, page);
    const bool installed = Find(page->installed, page->selected.app_id) != nullptr;
    const int actions_height = installed ? 200 : 112;
    const int shell_height = LV_VER_RES - ScreenStatusBarHeight() - 100;
    page->detail_frame.Create(page->detail, LV_HOR_RES - 40, shell_height, actions_height, UiColorForeground());
    auto* shell = page->detail_frame.Root();
    lv_obj_set_pos(shell, 20, 84);
    Frame(shell, 1, 2);
    auto* content = page->detail_frame.Content();
    ScreenConfigurePagedViewport(content, false, StoreViewportGesture, shell);
    lv_obj_set_style_pad_top(content, 16, 0);
    lv_obj_set_style_pad_left(content, 16, 0);
    lv_obj_set_style_pad_bottom(content, 16, 0);
    lv_obj_set_style_pad_right(content, 40, 0);
    auto* info = Container(content);
    lv_obj_set_size(info, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(info, 12, 0);
    auto* heading = Container(info);
    lv_obj_set_size(heading, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(heading, 152, 0);
    lv_obj_set_flex_flow(heading, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(heading, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(heading, 28, 0);
    Icon(heading, page->selected, kStoreListIcon);
    auto* name = Label(heading, AppStoreName(page->selected), LV_HOR_RES - 240, UiFontRole::Large);
    lv_obj_set_flex_grow(name, 1);
    Metadata(info, LangString_STORE_VERSION, page->selected.version);
    Metadata(info, LangString_STORE_SIZE, SizeText(page->selected.size));
    const auto& category =
        std::strcmp(LangCurrent(), "zh-CN") == 0 ? page->selected.category : page->selected.category_en;
    Metadata(info, LangString_STORE_CATEGORY, category.empty() ? LangString_STORE_NOT_PROVIDED : category);
    Metadata(info, LangString_STORE_LANGUAGE, LanguageText(page->selected.languages));
    Metadata(info, LangString_STORE_PROVIDER,
             page->selected.provider.empty() ? LangString_STORE_NOT_PROVIDED : page->selected.provider);
    Metadata(info, LangString_STORE_LAST_UPDATED, UploadTimeText(page->selected.uploaded_at));
    if (installed) {
        const AppStoreItem* local = Find(page->installed, page->selected.app_id);
        const std::string path = std::string(SdUserPath(SD_PATH_APPS)) + "/" + local->installed_name;
        Metadata(info, LangString_STORE_LOCATION, path);
    }
    const auto& description =
        std::strcmp(LangCurrent(), "zh-CN") == 0 ? page->selected.description : page->selected.description_en;
    Description(page, info, LangString_STORE_DESCRIPTION, description, 0);
    const auto& notes =
        std::strcmp(LangCurrent(), "zh-CN") == 0 ? page->selected.release_notes : page->selected.release_notes_en;
    Description(page, info, LangString_STORE_RELEASE_NOTES, notes, 1);
    auto* actions = page->detail_frame.Footer();
    lv_obj_add_flag(actions, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_height(actions, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(actions, actions_height, 0);
    lv_obj_set_style_pad_top(actions, 16, 0);
    lv_obj_set_style_pad_hor(actions, 16, 0);
    lv_obj_set_style_border_width(actions, 1, 0);
    lv_obj_set_flex_flow(actions, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(actions, 14, 0);
    lv_obj_update_layout(actions);
    const int content_width = lv_obj_get_content_width(actions);
    const int half = (content_width - 16) / 2;
    const bool has_update = AvailableUpdate(page, page->selected.app_id) != nullptr;
    lv_obj_t* primary = nullptr;
    if (installed) {
        auto* primary_row = Container(actions);
        lv_obj_set_size(primary_row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(primary_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(primary_row, 16, 0);
        auto* feedback = Button(primary_row, LangString_STORE_FEEDBACK, half, 72, OpenFeedback, page);
        primary = Button(primary_row, has_update ? LangString_STORE_UPDATE : LangString_STORE_RUN, half, 72,
                         has_update ? Install : Run, page, true);
        page->detail_buttons[3] = feedback;
    } else {
        primary = Button(actions, LangString_STORE_INSTALL, content_width, 72, Install, page, true);
    }
    page->detail_buttons[0] = primary;
    if (installed) {
        auto* row = Container(actions);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(row, 16, 0);
        auto* update = Button(row, LangString_STORE_CHECK_UPDATE, half, 72, Update, page);
        auto* remove = Button(row, LangString_STORE_REMOVE, half, 72, Remove, page);
        page->detail_buttons[1] = update;
        page->detail_buttons[2] = remove;
    }
    lv_obj_update_layout(actions);
    Feedback(page);
    if (entering) {
        EpdRequestScreenChange();
        lv_obj_invalidate(page->root);
    }
}

static void RowEvent(lv_event_t* event) {
    auto* row = static_cast<AppStoreScreenRow*>(lv_event_get_user_data(event));
    if (lv_event_get_code(event) == LV_EVENT_DELETE) {
        delete row;
        return;
    }
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
        return;
    }
    row->page->selected = row->item;
    std::fill(std::begin(row->page->detail_expanded), std::end(row->page->detail_expanded), true);
    Details(row->page);
    if (!Working(row->page)) {
        Start(row->page, AppStoreOperation::Detail, row->item);
    }
}

static void RowAction(lv_event_t* event) {
    auto* row = static_cast<AppStoreScreenRow*>(lv_event_get_user_data(event));
    if (Queued(row->page, row->item.app_id)) {
        CancelInstall(row->page, row->item.app_id);
        Feedback(row->page);
        return;
    }
    const AppStoreItem* remote = AvailableUpdate(row->page, row->item.app_id);
    if (remote || !row->installed ? !CanInstall(row->page) : !CanOpen(row->page)) {
        return;
    }
    row->page->selected = row->item;
    if (remote) {
        QueueInstall(row->page, *remote);
    } else if (row->installed) {
        Launch(row->page, row->item);
    } else {
        QueueInstall(row->page, row->item);
    }
}

static void CollectListItems(const AppStoreScreenPage* page, std::vector<const AppStoreItem*>& items) {
    auto add_item = [&](const AppStoreItem& item) {
        if (CategoryMatches(item, page->filter) && NameMatches(item, page->search_query)) {
            items.push_back(&item);
        }
    };
    for (const auto& remote : page->catalog) {
        const auto* local = Find(page->installed, remote.app_id);
        add_item(local ? *local : remote);
    }
    for (const auto& local : page->installed) {
        if (!Find(page->catalog, local.app_id)) {
            add_item(local);
        }
    }
    std::sort(items.begin(), items.end(),
              [](const AppStoreItem* a, const AppStoreItem* b) { return a->app_id < b->app_id; });
}

static void Render(AppStoreScreenPage* page) {
    lv_obj_clean(page->list);
    std::vector<const AppStoreItem*> items;
    CollectListItems(page, items);
    const size_t page_size = StoreListPageSize(page->list);
    page->list_pages = items.empty() ? 1 : (items.size() + page_size - 1) / page_size;
    lv_obj_set_flag(page->list, kTouchUiPagedVerticalDrag, page->list_pages > 1);
    page->local_page = std::clamp<size_t>(page->local_page, 1, page->list_pages);
    const size_t first = (page->local_page - 1) * page_size;
    size_t count = 0;
    for (size_t i = first; i < items.size() && i - first < page_size; ++i) {
        const auto& item = *items[i];
        const bool installed = Find(page->installed, item.app_id) != nullptr;
        if (count > 0) {
            auto* divider = Container(page->list);
            lv_obj_set_size(divider, LV_PCT(100), 1);
            lv_obj_set_style_bg_color(divider, UiColorForeground(), 0);
        }
        ++count;
        auto* object = lv_button_create(page->list);
        lv_obj_remove_style_all(object);
        lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
        Fixed(object);
        lv_obj_set_size(object, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_min_height(object, kStoreListRowMin, 0);
        lv_obj_set_style_radius(object, 0, 0);
        lv_obj_set_style_border_width(object, 0, 0);
        lv_obj_set_style_pad_ver(object, kStoreListPadVer, 0);
        lv_obj_set_style_pad_hor(object, kStoreListPadHor, 0);
        lv_obj_set_style_pad_column(object, kStoreListPadCol, 0);
        lv_obj_set_flex_flow(object, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(object, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        Icon(object, item, kStoreListIcon);
        auto* text = Container(object);
        lv_obj_set_size(text, 0, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(text, 1);
        lv_obj_set_flex_flow(text, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(text, kStoreListTextGap, 0);
        auto* name = Label(text, AppStoreName(item), LV_PCT(100), UiFontRole::Large);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_height(name, UiFont(UiFontRole::Large)->line_height);
        const auto& summary = std::strcmp(LangCurrent(), "zh-CN") == 0 ? item.summary : item.summary_en;
        if (!summary.empty()) {
            auto* brief = Label(text, summary.c_str(), LV_PCT(100), UiFontRole::Caption);
            lv_label_set_long_mode(brief, LV_LABEL_LONG_DOT);
            lv_obj_set_height(brief, UiFont(UiFontRole::Caption)->line_height);
        }
        auto* metadata = Label(text, ("v" + item.version + "  " + SizeText(item.size)).c_str(),
                               LV_PCT(100), UiFontRole::Caption);
        lv_label_set_long_mode(metadata, LV_LABEL_LONG_DOT);
        lv_obj_set_height(metadata, UiFont(UiFontRole::Caption)->line_height);
        auto* row = new AppStoreScreenRow{page, item, installed};
        row->action = Button(object, installed ? LangString_STORE_RUN : LangString_STORE_INSTALL, kStoreListActionW,
                             kStoreListActionH, RowAction, row);
        lv_obj_set_user_data(object, row);
        lv_obj_add_event_cb(object, RowEvent, LV_EVENT_ALL, row);
    }
    page->empty = items.empty();
    if (page->page_label) {
        lv_label_set_text_fmt(page->page_label, "%zu/%zu", page->local_page, page->list_pages);
    }
    Feedback(page);
}

static bool FlipStoreList(int direction) {
    auto* page = s_current;
    if (!page || Working(page) || (direction > 0 ? page->local_page >= page->list_pages : page->local_page <= 1)) {
        return false;
    }
    page->local_page = direction > 0 ? page->local_page + 1 : page->local_page - 1;
    Render(page);
    return true;
}

static void SetFilter(AppStoreScreenPage* page, AppStoreScreenFilter filter) {
    page->local_page = 1;
    page->filter = filter;
    page->expanded = false;
    for (int i = 0; i < 7; ++i) {
        const bool selected = i == static_cast<int>(filter);
        lv_obj_set_style_bg_color(page->choices[i], selected ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_text_color(page->choices[i], selected ? UiColorBackground() : UiColorForeground(), 0);
    }
    Layout(page);
    Render(page);
}

static void OnCategoryClicked(lv_event_t* event) {
    if (s_current) {
        const auto filter = static_cast<AppStoreScreenFilter>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
        SetFilter(s_current, filter);
    }
}

static void DismissFilter(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    page->expanded = false;
    Layout(page);
}

static void ToggleFilter(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    page->expanded = !page->expanded;
    Layout(page);
}

static bool Key(const char* key) {
    auto* page = s_current;
    if (!page) {
        return false;
    }
    if ((std::strcmp(key, "vk_prev") == 0 || std::strcmp(key, "vk_next") == 0) &&
        ScrollStorePage(std::strcmp(key, "vk_next") == 0 ? 1 : -1)) {
        return true;
    }
    if (std::strcmp(key, "vk_home") != 0 && std::strcmp(key, "vk_prev") != 0) {
        return false;
    }

    if (page->detail) {
        CloseDetails(page);
        return true;
    }
    if (page->expanded) {
        page->expanded = false;
        Layout(page);
        return true;
    }
    return false;
}

static void Tick(AppStoreScreenPage* page) {
    DeleteClosedLayers(page);
    if (!page->notice_sticky && !lv_obj_has_flag(page->notice, LV_OBJ_FLAG_HIDDEN) &&
        lv_tick_elaps(page->notice_tick) >= 3000) {
        lv_obj_add_flag(page->notice, LV_OBJ_FLAG_HIDDEN);
        Layout(page);
    }
    if (!page->pending) {
        if (page->loading && lv_tick_elaps(page->retry_tick) >= 1000) {
            TryLoad(page);
        } else if (lv_tick_elaps(page->retry_tick) >= 1500) {
            PumpQueue(page);
        }
        return;
    }
    if (!page->pending->done.load()) {
        auto& progress = page->pending->progress;
        const size_t total = progress.total.load(), bytes = progress.bytes.load();
        const bool verifying = progress.verifying.load();
        const unsigned percent = total ? static_cast<unsigned>(bytes * 100 / total) : 0;
        if (total && (percent != page->progress_percent || verifying != page->progress_verifying) &&
            lv_tick_elaps(page->progress_tick) >= 1000) {
            page->progress_tick = lv_tick_get();
            page->progress_percent = percent;
            page->progress_verifying = verifying;
            Feedback(page);
        }
        return;
    }
    const auto operation = page->pending_operation;
    auto result = std::move(page->pending);
    if (result->scanned) {
        page->installed = std::move(result->installed);
    }
    if (result->fetched) {
        if (operation == AppStoreOperation::PageFetch) {
            for (auto& item : result->catalog) {
                if (!Find(page->catalog, item.app_id)) {
                    page->catalog.push_back(std::move(item));
                }
            }
            page->pagination = std::move(result->pagination);
        } else {
            page->catalog = std::move(result->catalog);
            page->pagination = std::move(result->pagination);
            page->local_page = 1;
        }
        page->catalog_failed = false;
        page->catalog_stale = false;
    }
    for (auto& local : page->installed) {
        const auto* remote = Find(page->catalog, local.app_id);
        if (!remote) {
            continue;
        }
        local.summary = remote->summary;
        local.summary_en = remote->summary_en;
        local.category = remote->category;
        local.category_en = remote->category_en;
        if (remote->version != local.version || remote->sha256 != local.sha256) {
            continue;
        }
        local.languages = remote->languages;
        local.provider = remote->provider;
        local.release_notes = remote->release_notes;
        local.release_notes_en = remote->release_notes_en;
        local.uploaded_at = remote->uploaded_at;
    }
    const bool catalog_op =
        operation == AppStoreOperation::Refresh || operation == AppStoreOperation::PageFetch;
    const bool catalog_more = catalog_op && result->ok && result->fetched && page->pagination.more;
    if (operation == AppStoreOperation::Scan) {
        page->scan_error = result->error;
        page->next_load = AppStoreOperation::Refresh;
    } else {
        if (operation == AppStoreOperation::Refresh) {
            page->catalog_failed = !result->fetched;
        }
        if (catalog_op && !catalog_more) {
            page->loading = false;
        }
        if (!result->ok) {
            const bool offline_installed = operation == AppStoreOperation::Refresh && page->scan_error.empty() &&
                                           !page->installed.empty() && result->error == LangString_STORE_NETWORK_ERROR;
            Notice(page, offline_installed ? LangString_STORE_OFFLINE_INSTALLED
                         : operation == AppStoreOperation::Refresh && !page->scan_error.empty()
                             ? page->scan_error.c_str()
                             : result->error.c_str());
        } else if (result->latest) {
            Notice(page, LangString_STORE_CURRENT);
        } else if (catalog_op && !catalog_more) {
            Notice(page, page->scan_error.empty() ? LangString_STORE_REFRESHED : page->scan_error.c_str());
        } else if (operation == AppStoreOperation::Feedback) {
            Notice(page, LangString_STORE_FEEDBACK_DONE);
        } else if (operation == AppStoreOperation::CheckUpdate || operation == AppStoreOperation::Detail) {
            page->notice_sticky = false;
            lv_obj_add_flag(page->notice, LV_OBJ_FLAG_HIDDEN);
        } else if (!catalog_op) {
            Notice(page, operation == AppStoreOperation::Remove   ? LangString_STORE_REMOVED
                         : operation == AppStoreOperation::Update ? LangString_STORE_UPDATED
                                                                        : LangString_STORE_INSTALLED_DONE);
        }
    }
    if (operation == AppStoreOperation::Detail && result->ok) {
        page->selected = std::move(result->candidate);
    }
    if (page->detail) {
        if (result->ok && operation == AppStoreOperation::Remove) {
            CloseDetails(page);
        } else {
            if (operation != AppStoreOperation::Detail) {
                if (const AppStoreItem* item = Find(page->installed, page->selected.app_id)) {
                    page->selected = *item;
                }
            }
            Details(page);
        }
    }
    Render(page);
    if (operation == AppStoreOperation::CheckUpdate && result->ok && !result->latest &&
        !result->cancelled.load()) {
        UpdateAvailable(page, result->candidate);
    }
    if (operation == AppStoreOperation::PageFetch && result->pagination.expired) {
        BeginRefresh(page);
        return;
    }
    if (catalog_more && !page->standby &&
        Start(page, AppStoreOperation::PageFetch, {}, page->pagination.number + 1)) {
        return;
    }
    if (catalog_op) {
        page->loading = false;
    }
    if (!result->ok && result->error == LangString_STORE_UNAVAILABLE && operation != AppStoreOperation::Refresh &&
        operation != AppStoreOperation::PageFetch) {
        page->catalog_stale = true;
    }
    if (page->catalog_stale && page->queue.empty()) {
        page->catalog_stale = false;
        BeginRefresh(page);
        return;
    }
    if (operation == AppStoreOperation::Scan) {
        TryLoad(page);
    } else if (!page->queue.empty()) {
        page->retry_tick = lv_tick_get();
    } else {
        page->install_hold.reset();
    }
}

static void Lifecycle(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    if (lv_event_get_code(event) == LV_EVENT_SCREEN_LOADED) {
        page->active = true;
        if (!page->network_hold) {
            page->network_hold.emplace(PowerNeed::ForegroundNetwork);
        }
    } else if (lv_event_get_code(event) == LV_EVENT_SCREEN_UNLOADED) {
        page->active = false;
        page->queue.clear();
        page->install_hold.reset();
        page->network_hold.reset();
        if (page->pending) {
            page->pending->cancelled.store(true);
        }
    }
}

static void Delete(lv_event_t* event) {
    auto* page = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
    if (page->pending) {
        page->pending->cancelled.store(true);
    }
    if (s_current == page) {
        s_current = nullptr;
    }
    delete page;
}

lv_obj_t* AppStoreScreen::Create() {
    auto* page = new AppStoreScreenPage;
    s_current = page;
    ScreenSetIsHome(false);
    page->root = Container(nullptr);
    lv_obj_set_style_text_font(page->root, UiFont(), 0);
    ScreenCreateStatusBar(page->root);

    // 顶栏下方复用书架风格搜索框，高度与工具栏一致。
    page->search_row = Container(page->root);
    lv_obj_set_flex_flow(page->search_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page->search_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_border_width(page->search_row, 2, 0);
    lv_obj_set_style_radius(page->search_row, UiSx(6), 0);
    lv_obj_set_style_pad_hor(page->search_row, UiSx(10), 0);
    lv_obj_set_style_pad_column(page->search_row, UiSx(10), 0);
    Fixed(page->search_row);
    lv_obj_add_flag(page->search_row, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(page->search_row);
    lv_obj_add_event_cb(page->search_row, OpenStoreSearch, LV_EVENT_CLICKED, page);
    auto* search_icon = Label(page->search_row, FONT_AWESOME_MAGNIFYING_GLASS, UiSx(32));
    lv_obj_set_style_text_font(search_icon, &font_awesome_30_1, 0);
    page->search_input = lv_textarea_create(page->search_row);
    lv_obj_remove_style_all(page->search_input);
    lv_obj_set_width(page->search_input, 0);
    lv_obj_set_height(page->search_input, kStoreSearchH - UiSy(12));
    lv_obj_set_flex_grow(page->search_input, 1);
    lv_obj_set_style_text_font(page->search_input, UiFont(), 0);
    lv_obj_set_style_text_color(page->search_input, UiColorForeground(), 0);
    lv_textarea_set_one_line(page->search_input, true);
    lv_textarea_set_max_length(page->search_input, 80);
    lv_obj_set_scroll_dir(page->search_input, LV_DIR_HOR);
    lv_textarea_set_placeholder_text(page->search_input, LangString_STORE_SEARCH_HINT);
    lv_textarea_set_text(page->search_input, "");
    lv_obj_set_style_border_color(page->search_input, UiColorForeground(), LV_PART_CURSOR);
    lv_obj_set_style_border_width(page->search_input, 2, LV_PART_CURSOR);
    lv_obj_set_style_border_side(page->search_input, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(page->search_input, 0, LV_PART_CURSOR);
    lv_obj_set_style_opa(page->search_input, LV_OPA_TRANSP, LV_PART_CURSOR);
    HapticAttachClick(page->search_input);
    lv_obj_add_event_cb(page->search_input, OpenStoreSearch, LV_EVENT_CLICKED, page);
    page->search_clear = Container(page->search_row);
    lv_obj_set_size(page->search_clear, UiSx(36), kStoreSearchH - UiSy(8));
    Fixed(page->search_clear);
    lv_obj_add_flag(page->search_clear, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(page->search_clear);
    lv_obj_add_event_cb(page->search_clear, [](lv_event_t* event) {
        auto* current = static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event));
        if (!current) {
            return;
        }
        if (current->search_keyboard) {
            ScreenPinyinInputClear(current->search_keyboard);
        } else {
            lv_textarea_set_text(current->search_input, "");
            ApplyStoreSearch(current, "");
        }
    }, LV_EVENT_CLICKED, page);
    auto* clear_icon = Label(page->search_clear, FONT_AWESOME_XMARK, LV_SIZE_CONTENT);
    lv_obj_set_style_text_font(clear_icon, &font_awesome_30_1, 0);
    lv_obj_center(clear_icon);
    lv_obj_add_event_cb(page->search_input, [](lv_event_t* event) {
        RefreshStoreSearchClear(static_cast<AppStoreScreenPage*>(lv_event_get_user_data(event)));
    }, LV_EVENT_VALUE_CHANGED, page);
    RefreshStoreSearchClear(page);

    page->toolbar = Container(page->root);
    lv_obj_set_size(page->toolbar, LV_HOR_RES - 40, kStoreSearchH);
    lv_obj_set_style_border_width(page->toolbar, 2, 0);
    lv_obj_set_style_border_post(page->toolbar, true, 0);
    lv_obj_set_style_radius(page->toolbar, 12, 0);
    page->count = Label(page->toolbar, "", LV_HOR_RES - 220, UiFontRole::Body);
    lv_obj_align(page->count, LV_ALIGN_LEFT_MID, 86, 0);
    auto icon_button = [page](int x, lv_event_cb_t callback, const lv_point_precise_t* points, size_t count) {
        auto* button = Button(page->toolbar, "", 60, 60, callback, page);
        lv_obj_set_style_border_width(button, 1, 0);
        lv_obj_clean(button);
        lv_obj_align(button, LV_ALIGN_LEFT_MID, x, 0);
        auto* line = lv_line_create(button);
        lv_line_set_points(line, points, count);
        lv_obj_set_style_line_color(line, UiColorForeground(), 0);
        lv_obj_set_style_line_width(line, 2, 0);
        lv_obj_center(line);
        lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE);
        return button;
    };
    static const lv_point_precise_t funnel[] = {{0, 0}, {28, 0}, {17, 13}, {17, 28}, {10, 23}, {10, 13}, {0, 0}};
    static const lv_point_precise_t refresh[] = {{18, 9}, {27, 9}, {27, 0}, {27, 9},  {23, 3},  {16, 0}, {8, 2},
                                                 {2, 8},  {0, 16}, {3, 23}, {10, 28}, {18, 28}, {25, 23}};
    page->filter_button = icon_button(10, ToggleFilter, funnel, 7);
    page->refresh_button = icon_button(LV_HOR_RES - 114, Refresh, refresh, 13);
    page->filter_overlay = Container(page->root);
    lv_obj_set_pos(page->filter_overlay, 0, 0);
    lv_obj_set_size(page->filter_overlay, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_opa(page->filter_overlay, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(page->filter_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(page->filter_overlay, DismissFilter, LV_EVENT_CLICKED, page);
    page->filters = Container(page->filter_overlay);
    lv_obj_set_size(page->filters, LV_HOR_RES - 40, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(page->filters, 360, 0);
    lv_obj_set_flex_flow(page->filters, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(page->filters, 16, 0);
    lv_obj_set_style_pad_all(page->filters, 16, 0);
    lv_obj_set_style_border_width(page->filters, 2, 0);
    lv_obj_set_style_radius(page->filters, 12, 0);
    lv_obj_add_flag(page->filters, LV_OBJ_FLAG_CLICKABLE);
    auto* choices = ScreenCreateOptionGrid(page->filters, 2);
    const char* labels[] = {LangString_STORE_CAT_OFFICIAL, LangString_STORE_CAT_RECOMMEND, LangString_STORE_CAT_GAME,
                            LangString_STORE_CAT_OFFICE,   LangString_STORE_CAT_PUZZLE,    LangString_STORE_CAT_FOCUS,
                            LangString_STORE_CAT_TREND};
    const int width = (LV_HOR_RES - 92) / 2;
    for (int i = 0; i < 7; ++i) {
        page->choices[i] = Button(choices, labels[i], width, 68, OnCategoryClicked,
                                  reinterpret_cast<void*>(static_cast<intptr_t>(i)), i == 0);
    }
    page->status = Label(page->root, "", LV_HOR_RES - 48, UiFontRole::Body);
    page->list_frame = Container(page->root);
    Frame(page->list_frame, 1, 2);
    lv_obj_set_style_pad_all(page->list_frame, 8, 0);
    lv_obj_set_flex_flow(page->list_frame, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page->list_frame, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(page->list_frame, 0, 0);
    page->list = Container(page->list_frame);
    lv_obj_set_width(page->list, LV_PCT(100));
    lv_obj_set_flex_grow(page->list, 1);
    ScreenConfigurePagedViewport(page->list, false);
    lv_obj_add_event_cb(page->list, StoreViewportGesture, LV_EVENT_GESTURE, page->list);
    lv_obj_set_flex_flow(page->list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(page->list, 0, 0);
    page->page_label = Label(page->list_frame, "1/1", LV_PCT(100), UiFontRole::Body);
    lv_obj_set_style_text_align(page->page_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_height(page->page_label, kStorePageLabelH);
    Fixed(page->page_label);
    page->notice = ScreenCreateToast(page->root, "");
    lv_obj_add_flag(page->notice, LV_OBJ_FLAG_HIDDEN);
    Settings settings("app_store", false);
    page->server = kApiDefaultAppStoreUrl;
    const std::string saved_server = settings.GetString("server");
    if (!saved_server.empty()) {
        page->server = saved_server;
    }
    ESP_LOGI("AppStore", "operation=configure source=%s", !saved_server.empty() ? "saved" : "default");
    Layout(page);
    lv_obj_add_event_cb(page->root, Delete, LV_EVENT_DELETE, page);
    lv_obj_add_event_cb(page->root, Lifecycle, LV_EVENT_SCREEN_LOADED, page);
    lv_obj_add_event_cb(page->root, Lifecycle, LV_EVENT_SCREEN_UNLOADED, page);
    VkKeyScreenDesc keys;
    keys.factory = ResumeStore;
    keys.on_key = Key;
    keys.on_page_key = [](const char* key, bool long_press) {
        if (!long_press) {
            ScrollStorePage(std::strcmp(key, "vk_next") == 0 ? 1 : -1);
        }
        return true;
    };
    VkKey_AttachScreen(page->root, "AppStoreScreen", keys);
    BeginRefresh(page);
    s_page_lifecycle.Bind(page->root, {[] {
        if (s_current) {
            Tick(s_current);
        }
    }, [](UiPagePowerEvent event) {
        if (event == UiPagePowerEvent::PauseApplications || event == UiPagePowerEvent::ResumeApplications) {
            AppStoreScreen::SetStandby(event == UiPagePowerEvent::PauseApplications);
        }
    }, nullptr, 150});
    return page->root;
}

void AppStoreScreen::SetStandby(bool standby) {
    auto* page = s_current;
    if (!page || !page->active || page->standby == standby) {
        return;
    }
    page->standby = standby;
    if (standby) {
        if (page->search_panel) {
            CloseStoreSearch(false);
        }
        CloseFeedback(page);
        page->reload_on_wake = Working(page);
        if (page->pending) {
            page->pending->cancelled.store(true);
        }
        page->pending.reset();
        page->queue.clear();
        page->install_hold.reset();
        page->loading = false;
        page->network_hold.reset();
        lv_obj_add_flag(page->notice, LV_OBJ_FLAG_HIDDEN);
        page->notice_sticky = false;
    } else {
        page->network_hold.emplace(PowerNeed::ForegroundNetwork);
        if (page->reload_on_wake) {
            page->reload_on_wake = false;
            BeginRefresh(page);
        } else {
            Feedback(page);
        }
    }
}
