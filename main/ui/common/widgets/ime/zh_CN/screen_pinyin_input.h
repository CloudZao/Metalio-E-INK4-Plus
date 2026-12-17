#pragma once
#include <functional>
#include <lvgl.h>

/**
 * @brief 为单行输入框创建中文拼音及英数键盘，失败返回空指针
 * @param textarea 由父页面持有的单行输入框，字符上限由该输入框设置
 * @param confirm 没有待选内容时确认键调用的函数；允许在回调中删除父页面
 * @note 键盘按屏幕比例计算尺寸并贴底显示，父页面删除时一并回收。
 */
lv_obj_t* ScreenPinyinInputCreate(lv_obj_t* parent, lv_obj_t* textarea, std::function<void()> confirm);

/**
 * @brief 为编辑层绑定可收起的拼音键盘；展开时显示光标，收起时显示提交栏。
 * @note 输入框和提交栏随编辑层销毁。点击框外收起，点回输入框展开，键盘勾只处理待选文字。
 */
bool ScreenPinyinInputBindForm(lv_obj_t* layer, lv_obj_t* textarea, lv_obj_t* footer);

/** @brief 获取候选栏收起时的底部键盘高度，包含四周留白 */
lv_coord_t ScreenPinyinInputPreferredHeight();

/** @brief 清空输入框与待选词，保持键盘展开 */
void ScreenPinyinInputClear(lv_obj_t* keyboard);
