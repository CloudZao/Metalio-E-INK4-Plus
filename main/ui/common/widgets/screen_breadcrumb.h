#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "ui/common/runtime/modal.h"

/** @brief 可逐级跳转的目录标题，超宽时将中间目录收进弹出菜单。 */
class ScreenBreadcrumb {
public:
    using Navigate = void (*)(const std::string& path);

    /** @brief 创建目录导航栏，点击目录时通知所属页面。 */
    void Create(lv_obj_t* parent, Navigate navigate);

    /** @brief 更新根目录标题与当前路径，并折叠超宽的中间目录。 */
    void Update(const char* root, const char* title, const std::string& path);

    /** @brief 关闭折叠目录菜单。 */
    void Dismiss();

private:
    struct Segment {
        std::string name;
        size_t path_length; // 当前目录在完整路径中的前缀字节数
        lv_coord_t width;
    };

    void OpenMenu(lv_obj_t* anchor);
    void AddItem(lv_obj_t* parent, int index, const char* text, lv_coord_t width);

    lv_obj_t* bar_ = nullptr;
    lv_obj_t* menu_ = nullptr;
    UiModal modal_;
    Navigate navigate_ = nullptr;
    std::string path_; // 各层目录共用的完整路径
    std::vector<Segment> segments_;
    lv_coord_t layout_width_ = 0;
    int first_visible_ = 1;
};
