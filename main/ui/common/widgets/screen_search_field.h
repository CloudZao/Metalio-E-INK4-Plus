#pragma once

#include <cstdint>
#include <string>
#include <lvgl.h>
#include "ui/common/drawing/ui_scale.h"

/** @brief 带拼音键盘和清除按钮的搜索框，编辑期间保留上一次提交的文字。 */
class ScreenSearchField {
public:
    static constexpr lv_coord_t kHeight = UiSy(52);
    using Apply = void (*)(const char* query);
    using CanEdit = bool (*)(bool opening);

    ScreenSearchField() = default;

    /** @brief 释放搜索框及其编辑层。 */
    ~ScreenSearchField();
    ScreenSearchField(const ScreenSearchField&) = delete;
    ScreenSearchField& operator=(const ScreenSearchField&) = delete;

    /** @brief 创建搜索框；apply 只在提交或清空已提交的内容时调用。 */
    lv_obj_t* Create(lv_obj_t* parent, lv_coord_t width, const lv_font_t* font, const char* hint,
                     const char* query, Apply apply, CanEdit can_edit = nullptr, uint32_t max_length = 80,
                     const lv_image_dsc_t* search_icon = nullptr);

    /** @brief 查询是否正在编辑搜索关键词。 */
    bool IsEditing() const { return keyboard_ != nullptr; }

    /** @brief 取消编辑并恢复上一次提交的关键词。 */
    void Cancel();

    /** @brief 取消当前编辑并更新显示的关键词，不触发搜索。 */
    void SetQuery(const char* query);

private:
    void Open();
    void Close(bool apply);
    void Clear();
    void RefreshClear();

    lv_obj_t* row_ = nullptr;
    lv_obj_t* input_ = nullptr;
    lv_obj_t* clear_ = nullptr;
    lv_obj_t* keyboard_ = nullptr;
    Apply apply_ = nullptr;
    CanEdit can_edit_ = nullptr;
    std::string previous_;
};
