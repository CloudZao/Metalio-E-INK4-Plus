#pragma once

#include <string>
#include <string_view>
#include <lvgl.h>
#include "business/telephony/phone_contacts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/widgets/screen_layout.h"

LV_FONT_DECLARE(font_awesome_30_1);

// 电话页面与各分栏共用的内部接口
constexpr lv_coord_t kPhoneListPad = UiSx(14); // 普通主题的电话与短信列表左右边距
constexpr lv_coord_t kPhoneListBarTop = UiSy(12); // 列表顶部工具栏上边距
constexpr lv_coord_t kPhoneListBarH = UiSy(40); // 搜索栏与通话筛选按钮统一高度
constexpr lv_coord_t kPhoneListBarGap = UiSy(12); // 顶部工具栏与列表间距
constexpr lv_coord_t kPhoneListRowH = UiSy(76); // 联系人与通话记录统一行高
constexpr lv_coord_t kPhoneListTitleTop = UiSy(10); // 列表姓名上边距

struct PhoneViewArea {
    lv_obj_t* root = nullptr;  // 内容区，切页时清空
    lv_coord_t width = 0;      // 内容区宽度
    lv_coord_t height = 0;     // 内容区高度
};

// 共用控件
/** @brief 创建电话页描边按钮并绑定触觉反馈，调用方保留各自尺寸与圆角。 */
lv_obj_t* PhoneCreateOutlinedButton(lv_obj_t* parent, lv_coord_t width, lv_coord_t height, lv_coord_t radius);

/** @brief 创建前景色实心按钮并绑定触觉反馈，子控件文字须使用背景色。 */
lv_obj_t* PhoneCreateFilledButton(lv_obj_t* parent, lv_coord_t width, lv_coord_t height, lv_coord_t radius);

/** @brief 创建拨号键盘使用的九宫格图标。 */
void PhoneCreateGridGlyph(lv_obj_t* parent, lv_color_t color);

/** @brief 圆形拨号键网格：等距单元格（横纵 pitch 相同），剩余空间作居中边距。 */
struct PhoneDialGridLayout {
    lv_coord_t key_size = 0;  // 圆形键直径
    lv_coord_t gap = 0;       // 键间距（横纵相同）
    lv_coord_t origin_x = 0;  // 相对可用区左上角
    lv_coord_t origin_y = 0;
    lv_coord_t grid_w = 0;
    lv_coord_t grid_h = 0;
};

/**
 * @brief 在 area_w×area_h 内按 rows 行×3 列等距单元格计算网格。
 * @param rows 行数，拨号页含底部操作行时用 5，纯按键区用 4。
 */
PhoneDialGridLayout PhoneComputeDialGrid(lv_coord_t area_w, lv_coord_t area_h, int rows = 4);

/** @brief 标准 4×3 拨号键表，拨号页与通话中 DTMF 共用。 */
struct PhoneDialKey {
    const char* digit;
    const char* letters;
    int row;
    int col;
};

inline constexpr PhoneDialKey kPhoneDialKeys[] = {
    {"1", "", 0, 0},     {"2", "ABC", 0, 1}, {"3", "DEF", 0, 2},  {"4", "GHI", 1, 0},
    {"5", "JKL", 1, 1},  {"6", "MNO", 1, 2}, {"7", "PQRS", 2, 0}, {"8", "TUV", 2, 1},
    {"9", "WXYZ", 2, 2}, {"*", "", 3, 0},    {"0", "+", 3, 1},    {"#", "", 3, 2},
};

/**
 * @brief 创建圆形拨号键；数字用 LargeEmphasis，字母提示用 Caption。
 * @param size 直径；letters 为空时只显示数字。
 */
lv_obj_t* PhoneCreateDialKey(lv_obj_t* parent, const char* digit, const char* letters, lv_coord_t size,
                             lv_event_cb_t callback, void* user_data);

/** @brief 忽略非数字字符比较两个号码的末 11 位，兼容国际前缀。 */
bool PhoneNumbersMatch(std::string_view left, std::string_view right);

/** @brief 在联系人快照中查找号码匹配且有姓名的联系人，未找到或快照为空时返回空指针。 */
const PhoneContact* PhoneFindContact(const PhoneContactList& contacts, std::string_view number);

/** @brief 创建圆角描边图标按钮并绑定触觉反馈。 */
lv_obj_t* PhoneCreateIconButton(lv_obj_t* parent, const char* glyph, lv_coord_t size);

/** @brief 创建圆角头像，显示姓名首字或默认人像图标。 */
lv_obj_t* PhoneCreateAvatar(lv_obj_t* parent, std::string_view name, lv_coord_t size);

/** @brief 将以 1 开头的 11 位纯数字号码按 3-4-4 分组，其他号码原样返回。 */
std::string PhoneFormatNumber(std::string_view raw);

/** @brief 创建内容区居中的空状态提示。 */
void PhoneCreateEmptyHint(lv_obj_t* parent, const char* text);

/** @brief 创建文字垂直居中的单行输入框，支持横向滚动，光标默认隐藏。 */
lv_obj_t* PhoneCreateSingleLineInput(lv_obj_t* parent, const char* hint, lv_coord_t width, lv_coord_t height);

/**
 * @brief 创建页面键盘浮层，点击输入区外部时调用 dismiss，键盘确认时调用 confirm。
 */
lv_obj_t* PhoneCreateKeyboardOverlay(lv_obj_t* input, lv_obj_t* field, lv_event_cb_t dismiss, void (*confirm)());

/** @brief 创建共用筛选栏，统一选中样式与分隔线，返回列表起始位置；回调数据为选项索引。 */
lv_coord_t PhoneCreateListFilterBar(lv_obj_t* parent, lv_coord_t width, lv_coord_t y,
                                   const char* const* labels, unsigned count, lv_event_cb_t changed);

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

/** @brief 直接拨号并打开整屏通话页（不经拨号键盘）；推迟到下一轮 UI 执行，可在列表按钮事件里调用。 */
void PhoneShellDial(const std::string& number);

// 拨号键盘
/** @brief 创建拨号键盘和通话状态控件。 */
void DialpadViewCreate(const PhoneViewArea& area);

/** @brief 按状态快照更新拨号键盘。 */
void DialpadViewPoll();

/** @brief 清空尚未拨出的号码。 */
void DialpadViewClearNumber();

/** @brief 释放拨号页借用的控件引用。 */
void DialpadViewDestroy();

// 通话页（来电振铃、去电、通话中）
/** @brief 创建通话页：头像、姓名、号码与状态；振铃为拒接/接听，通话中为结束/拨号键盘。 */
void IncomingViewCreate(const PhoneViewArea& area);

/** @brief 按通话状态更新状态文案、计时和按钮，号码晚到或通讯录加载完成时更新姓名与号码。 */
void IncomingViewPoll();

/** @brief 释放通话页控件引用。 */
void IncomingViewDestroy();

enum class CellularListMode { Contacts, ChooseContact, Messages }; // 通讯录管理、选取联系人、短信会话

/** @brief 创建共用通讯列表，选择模式仅交付联系人，不执行编辑或拨号。 */
void CellularListViewCreate(const PhoneViewArea& area, CellularListMode mode = CellularListMode::Contacts,
                            void (*choose)(const PhoneContact&) = nullptr);

/** @brief 按对应业务快照更新列表。 */
void CellularListViewPoll();

/** @brief 翻动共用列表，返回是否消费操作。 */
bool CellularListViewPage(int delta);

/** @brief 清空当前搜索词，返回是否已处理。 */
bool CellularListViewHandleBack();

/** @brief 关闭列表的键盘和删除弹窗。 */
void CellularListViewCloseOverlay();

/** @brief 释放列表状态和数据快照。 */
void CellularListViewDestroy();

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

/** @brief 关闭通话记录的删除确认弹窗。 */
void CallLogViewCloseOverlay();

/** @brief 释放通话记录页面状态。 */
void CallLogViewDestroy();

/** @brief 创建共用消息编辑器；号码为空时显示收件人输入和联系人选择。 */
void SmsThreadViewCreate(const PhoneViewArea& area, const std::string& number);

/** @brief 完成已接纳的发送请求；失败保留正文，已发送时清空并进入对应会话。 */
void SmsThreadViewSendFinished(uint32_t sequence, bool sent);

/** @brief 数据版本变化时更新当前会话。 */
void SmsThreadViewPoll();

/** @brief 按 WorkBuddy 共用消息布局翻页，返回是否切页。 */
bool SmsThreadViewPage(int delta);

/** @brief 关闭编辑器所属的键盘和联系人选择器。 */
void SmsThreadViewCloseOverlay();

/** @brief 释放编辑器数据和 UI 引用。 */
void SmsThreadViewDestroy();

/** @brief 请求打开指定号码的短信会话。 */
void SmsShellShowThread(const std::string& number);

/** @brief 请求新建短信。 */
void SmsShellShowCompose();

/** @brief 提交短信并显示接纳结果；返回是否已接纳，忙碌时不清空输入。 */
bool SmsUiSubmitSend(const std::string& number, const std::string& text, uint32_t& completion);
