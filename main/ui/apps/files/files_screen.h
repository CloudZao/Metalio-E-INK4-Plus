#pragma once

#include "lvgl.h"

/** @brief 本机文件管理。从内存卡根目录列出、新建、改名、移动和删除，规则与网页文件页相同。 */
class FilesScreen {
public:
    static lv_obj_t* Create();
};
