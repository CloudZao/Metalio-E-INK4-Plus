#pragma once
/** @brief 在顶部显示包含目标 SIM 卡名称的切卡提示。 */
void ScreenShowSimToast(const char* format, int slot);

#include <cstddef>
#include <functional>
#include "lvgl.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/modal.h"

struct EpdStatusBar {
    lv_obj_t* bar = nullptr;
    lv_obj_t* overlay = nullptr;
    lv_obj_t* network_label = nullptr;
    lv_obj_t* mute_label = nullptr;
    lv_obj_t* battery_pct_label = nullptr;
    lv_obj_t* battery_label = nullptr;
    lv_obj_t* status_label = nullptr;
    lv_obj_t* notification_label = nullptr;
    lv_obj_t* low_battery_popup = nullptr;
    lv_coord_t height = 0;
};

/** @brief 获取通用顶部状态栏高度 */
lv_coord_t ScreenStatusBarHeight();

/** @brief 按当前主题创建状态栏，使用中央标题的阅读正文可关闭左侧时钟布局。 */
EpdStatusBar ScreenCreateStatusBar(lv_obj_t* scr, bool left_clock = UiThemeIsReading());

/**
 * @brief 创建统一的顶部居中提示（文案 + 分隔线 + 可点关闭），由调用方管理内容和生命周期
 * @note 须在 LVGL 线程或持有 UI 锁时调用；更新文案请用 ScreenSetToastText
 */
// A custom close handler owns dismissal. By default the toast is deleted.
lv_obj_t* ScreenCreateToast(lv_obj_t* parent, const char* text, lv_event_cb_t on_close = nullptr,
                            void* user_data = nullptr);
void ScreenAddToastCloseButton(lv_obj_t* bar, lv_event_cb_t on_close = nullptr, void* user_data = nullptr);

/** @brief 更新顶部提示文案；toast 须由 ScreenCreateToast 创建。 */
void ScreenSetToastText(lv_obj_t* toast, const char* text);

/** @brief 应用顶部提示的公共外观和位置，内容与生命周期由调用方管理。 */
void ScreenStyleToast(lv_obj_t* notice);

/**
 * @brief 在顶部状态栏下方显示黑底白字圆角提示，3 秒后自动消失；可点右侧关闭
 * @param text 提示文本，调用时复制；空指针或空字符串不显示
 * @note 须在 LVGL 线程或持有 UI 锁时调用；连续调用替换提示并重新计时
 */
void ScreenShowToast(const char* text);

/** @brief 显示带操作按钮的顶部提示，回调的用户数据为提示容器。 */
void ScreenShowActionToast(const char* text, const char* action, lv_event_cb_t clicked);

/** @brief 蜂窝操作进行中时显示顶部提示，返回是否已拦截本次点击。 */
bool ScreenShowCellularBusy();

/** @brief 应用网点背景样式；尺寸与位置由调用方布局管理，全局显示入口负责边界裁剪 */
void ScreenApplyDotBackdrop(lv_obj_t* obj);

/** @brief 应用公共弹窗卡片样式并限制可视高度；溢出时纵向滚动，padding 为卡片内边距 */
void ScreenStyleDialogCard(lv_obj_t* card, lv_coord_t padding);

struct ScreenDialogAction {
    const char* text; // 按钮文案
    std::function<void()> run; // 选择后执行的操作，空表示取消
};

/** @brief 取消公共居中选项窗，不执行操作 */
void ScreenDismissChoiceDialog();

/**
 * @brief 创建无网点遮罩的居中选项窗，按钮竖排；选项较多时纵向滚动
 * @param title_label 可选输出标题标签，允许所属界面更新进度，寿命随弹窗
 * @param dismiss_on_outside_click 是否允许点击卡片外关闭
 * @param policy 弹窗对返回和回主页按键的处理策略
 * @param on_back 可选的短按返回处理，提供时由回调关闭弹窗
 * @note 在 LVGL 线程调用；接纳后接管 actions 中的回调
 */
lv_obj_t* ScreenShowChoiceDialog(lv_obj_t* parent, const char* title, ScreenDialogAction* actions, size_t count,
                                 lv_obj_t** title_label = nullptr, bool dismiss_on_outside_click = true,
                                 UiModalPolicy policy = UiModalPolicy::Dismissible, void (*on_back)(void*) = nullptr);

/**
 * @brief 显示删除确认窗，仅在点击确认后执行回调。未指定标题时使用通用删除提示。
 * @return 弹窗根对象，未创建时返回 nullptr。
 */
lv_obj_t* ScreenConfirmDelete(lv_obj_t* parent, std::function<void()> confirmed, const char* title = nullptr,
                              UiModalPolicy policy = UiModalPolicy::Dismissible);

/** @brief 后台操作提示，未提供取消回调时由业务完成后关闭。 */
class ScreenBusyDialog {
public:
    bool Show(lv_obj_t* screen, const char* text, const lv_font_t* font, void (*cancel)(void*) = nullptr);
    void SetText(const char* text);
    void Close();

private:
    UiModal modal_;
    lv_obj_t* root_ = nullptr;
    lv_obj_t* message_ = nullptr;
};
