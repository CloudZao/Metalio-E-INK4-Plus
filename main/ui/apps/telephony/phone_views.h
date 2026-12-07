#pragma once

#include <string>
#include <string_view>
#include <lvgl.h>

LV_FONT_DECLARE(font_awesome_30_1);

// 电话页面与各分栏共用的内部接口

struct PhoneContact;

struct PhoneViewArea {
    lv_obj_t* root = nullptr;  // 内容区，切页时清空
    lv_coord_t width = 0;      // 内容区宽度
    lv_coord_t height = 0;     // 内容区高度
};

// 共用控件
/** @brief 创建电话页描边按钮并绑定触觉反馈，调用方保留各自尺寸与圆角。 */
lv_obj_t* PhoneCreateOutlinedButton(lv_obj_t* parent, lv_coord_t width, lv_coord_t height, lv_coord_t radius);

/** @brief 创建圆角描边图标按钮并绑定触觉反馈。 */
lv_obj_t* PhoneCreateIconButton(lv_obj_t* parent, const char* glyph, lv_coord_t size);

/** @brief 创建圆角头像，显示姓名首字或默认人像图标。 */
lv_obj_t* PhoneCreateAvatar(lv_obj_t* parent, std::string_view name, lv_coord_t size);

/** @brief 将以 1 开头的 11 位纯数字号码按 3-4-4 分组，其他号码原样返回。 */
std::string PhoneFormatNumber(std::string_view raw);

/** @brief 创建内容区居中的空状态提示。 */
void PhoneCreateEmptyHint(lv_obj_t* parent, const char* text);

/** @brief 创建文字垂直居中的单行输入框，支持横向滚动，光标默认隐藏。 */
lv_obj_t* PhoneCreateSingleLineInput(lv_obj_t* parent, const char* hint, lv_coord_t width, lv_coord_t height,
                                    lv_coord_t cursor_width);

/** @brief 创建页面键盘浮层，点击输入区外部时调用 dismiss，键盘确认时调用 confirm。 */
lv_obj_t* PhoneCreateKeyboardOverlay(lv_obj_t* input, lv_obj_t* field, lv_event_cb_t dismiss, void (*confirm)());

/** @brief 处理通话列表的触摸翻页手势。 */
void PhoneListGesture(lv_event_t* event);

/** @brief 按键翻动通话列表，列表到顶时允许返回上一屏。 */
bool PhoneListPage(lv_obj_t* list, int delta);

/** @brief 列表重建后恢复滚动位置，超出范围时停在边界。 */
void PhoneRestoreListScroll(lv_obj_t* list, int32_t scroll_y);

/** @brief 创建列表行及头像，保留调用方指定的尺寸和位置。 */
lv_obj_t* PhoneCreateListRow(lv_obj_t* list, std::string_view name, lv_coord_t width, lv_coord_t height,
                            lv_coord_t y, lv_coord_t inset, lv_coord_t avatar_size);

/** @brief 创建单行标题，文字超出可用宽度时省略。 */
void PhoneCreateListTitle(lv_obj_t* row, const char* text, lv_coord_t x, lv_coord_t y, lv_coord_t width);

/** @brief 创建列表右侧拨号按钮并绑定该行的点击事件。 */
lv_obj_t* PhoneCreateListCallButton(lv_obj_t* row, lv_coord_t x, lv_coord_t y, lv_coord_t size,
                                   lv_event_cb_t callback, void* data);

/** @brief 创建列表分隔线。 */
void PhoneCreateListDivider(lv_obj_t* parent, lv_coord_t x, lv_coord_t y, lv_coord_t width);

/** @brief 创建电话页底部操作区的分隔线。 */
void PhoneCreateFooterRule(lv_obj_t* parent, lv_coord_t width, lv_coord_t y);

// 页面调度
/**
 * @brief 下一轮 UI 打开联系人表单并隐藏底部分栏
 * @param contact 空指针表示新增，否则在调度前复制要编辑的联系人
 */
void PhoneShellShowContactForm(const PhoneContact* contact = nullptr);

/** @brief 回到通讯录分栏；推迟到下一轮 UI 执行。 */
void PhoneShellShowContacts();

/** @brief 切到拨号键盘页、填入号码并立即拨出；推迟到下一轮 UI 执行，可在列表按钮事件里调用。 */
void PhoneShellDial(const std::string& number);

// 拨号键盘
/** @brief 创建拨号键盘和通话状态控件。 */
void DialpadViewCreate(const PhoneViewArea& area);

/** @brief 按状态快照更新拨号键盘。 */
void DialpadViewPoll();

/** @brief 填入号码并请求拨号。 */
void DialpadViewDial(const std::string& number);

/** @brief 清空尚未拨出的号码。 */
void DialpadViewClearNumber();

/** @brief 释放拨号页借用的控件引用。 */
void DialpadViewDestroy();

// 通讯录
/** @brief 创建通讯录并请求后台加载。 */
void ContactsViewCreate(const PhoneViewArea& area);

/** @brief 处理通讯录快照变化及保存失败。 */
void ContactsViewPoll();

/** @brief 按指定方向翻动通讯录，返回是否消费按键。 */
bool ContactsViewPage(int delta);

/** @brief 关闭屏幕上的搜索键盘和删除确认浮层；仅在切页时调用，离页删除时随屏幕回收。 */
void ContactsViewCloseOverlay();

/** @brief 释放通讯录页面状态。 */
void ContactsViewDestroy();

// 联系人表单
/** @brief 创建联系人表单，底部操作区沿用上一级分栏高度；editing 非空时编辑该联系人。 */
void AddContactViewCreate(const PhoneViewArea& area, lv_coord_t footer_height, const PhoneContact* editing);

/** @brief 关闭挂在屏幕上的输入键盘浮层；仅在切页时调用，离页删除时随屏幕回收。 */
void AddContactViewCloseOverlay();

/** @brief 释放联系人表单状态。 */
void AddContactViewDestroy();

// 通话记录
/** @brief 创建通话记录并请求后台加载。 */
void CallLogViewCreate(const PhoneViewArea& area);

/** @brief 处理通话记录及联系人快照变化。 */
void CallLogViewPoll();

/** @brief 按指定方向翻动通话记录，返回是否消费按键。 */
bool CallLogViewPage(int delta);

/** @brief 释放通话记录页面状态。 */
void CallLogViewDestroy();
