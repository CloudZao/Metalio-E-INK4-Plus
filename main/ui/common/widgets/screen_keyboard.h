#pragma once
#include <functional>
#include <lvgl.h>

enum class ScreenKeyboardEvent {
    kInsert,     // 插入字符。
    kBackspace,  // 删除末尾字符。
    kClear,      // 清空输入。
    kConfirm,    // 勾选确认。
};
using ScreenKeyboardCallback = void (*)(ScreenKeyboardEvent, const char*, void*);  // 输入事件回调。

/** @brief 按当前屏幕高度比例获取四行键盘的首选高度。 */
lv_coord_t ScreenKeyboardPreferredHeight();

/** @brief 获取底部悬浮卡片的基础高度，包含统一留白 */
lv_coord_t ScreenKeyboardCardPreferredHeight();

/** @brief 创建父容器底部的悬浮子卡片，随父容器显隐及清理，失败返回空指针 */
lv_obj_t* ScreenKeyboardCardCreate(lv_obj_t* parent);

/**
 * @brief 创建公共键盘，失败返回空指针
 * @param input 需要编辑的输入框；非嵌入模式必须提供，创建时自动接管输入状态
 * @param embedded 为 true 时嵌入已有公共卡片，供拼音候选栏组合使用
 */
lv_obj_t* ScreenKeyboardCreate(lv_obj_t* parent, lv_obj_t* input, ScreenKeyboardCallback callback,
                               void* context = nullptr, bool embedded = false);

/** @brief 绑定输入状态；指定 content 时收缩视口，让末尾输入栏位于键盘上方，收起时恢复视口高度。 */
void ScreenKeyboardBindInput(lv_obj_t* keyboard, lv_obj_t* input,
                             std::function<void()> dismiss = {}, lv_obj_t* field = nullptr,
                             lv_obj_t* content = nullptr);

/** @brief 创建自动换行、最多四行的输入栏，右侧为保持初始高度的黑底向上箭头。 */
lv_obj_t* ScreenKeyboardCreateInputBar(lv_obj_t* parent, lv_obj_t* input, lv_coord_t height, lv_event_cb_t send);

/** @brief 初始化输入框的未编辑状态，保留内容、占位提示和容器样式 */
void ScreenKeyboardPrepareInput(lv_obj_t* input);

/** @brief 显示已创建的键盘并恢复输入焦点 */
void ScreenKeyboardShow(lv_obj_t* keyboard);

/** @brief 收起最上层可见键盘，返回是否已消费；保留输入内容 */
bool ScreenKeyboardDismiss();

/** @brief 恢复英文小写布局并重建按键 */
void ScreenKeyboardReset(lv_obj_t* keyboard);

/** @brief 将大小写键替换为语言切换键，按键布局及反馈沿用原键盘 */
void ScreenKeyboardSetLanguageKey(lv_obj_t* keyboard, const char* label, bool uppercase,
                                  void (*switch_language)(void*));
