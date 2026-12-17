#include <atomic>
#include <mutex>
#include <new>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "src/core/lv_obj_private.h"
#include "src/core/lv_obj_style_private.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui_theme.h"
#include "infra/storage/settings.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "config.h"

static_assert(BOARD_THEME_DARK_DEFAULT == 0 || BOARD_THEME_DARK_DEFAULT == 1);

static bool s_reading = false; // 启动时初始化，切换主题时由 UI 线程更新
static std::atomic<int> s_dark{-1};  // 首次读取后供绘制和工作任务共享
static std::mutex s_persist_mutex;   // 保护保存快照与写入任务归属
static int s_pending = -1;           // 最新待保存模式，成功提交后清空
static bool s_writer = false;        // 同时只运行一个内部 RAM 写入任务

static lv_obj_tree_walk_res_t InvertLocalColors(lv_obj_t* object, void*) {
    // 原生主题负责共享样式；只原地转换已有局部颜色，不更改照片、二维码等图像像素。
    static constexpr lv_style_prop_t properties[] = {
        LV_STYLE_BG_COLOR, LV_STYLE_BG_GRAD_COLOR, LV_STYLE_BORDER_COLOR, LV_STYLE_OUTLINE_COLOR,
        LV_STYLE_SHADOW_COLOR, LV_STYLE_TEXT_COLOR, LV_STYLE_IMAGE_RECOLOR, LV_STYLE_BG_IMAGE_RECOLOR,
        LV_STYLE_LINE_COLOR, LV_STYLE_ARC_COLOR,
    };
    bool changed = false;
    for (unsigned i = 0; i < object->style_cnt; ++i) {
        const auto& entry = object->styles[i];
        if (!entry.is_local) {
            continue;
        }
        for (auto property : properties) {
            lv_style_value_t value;
            if (lv_style_get_prop(entry.style, property, &value) != LV_STYLE_RES_FOUND) {
                continue;
            }
            value.color = lv_color_make(255 - value.color.red, 255 - value.color.green, 255 - value.color.blue);
            lv_style_set_prop(const_cast<lv_style_t*>(entry.style), property, value);
            changed = true;
        }
    }
    if (changed) {
        lv_obj_refresh_style(object, LV_PART_ANY, LV_STYLE_PROP_ANY);
    }
    return LV_OBJ_TREE_WALK_NEXT;
}

static void SaveTheme(void*) {
    unsigned failures = 0;
    for (;;) {
        int value;
        {
            std::lock_guard<std::mutex> lock(s_persist_mutex);
            value = s_pending;
        }
        bool saved = false;
        try {
            Settings settings("display", true);
            const bool written = settings.SetBool("dark", value != 0);
            saved = settings.Commit() && written;
        } catch (const std::bad_alloc&) {
            ESP_LOGE("UiTheme", "operation=save_preferences stage=allocate result=no_memory");
        }
        {
            std::lock_guard<std::mutex> lock(s_persist_mutex);
            if (value != s_pending) {
                failures = 0;
                continue;
            }
            if (saved) {
                s_pending = -1;
            }
            if (saved || ++failures >= 3) {
                s_writer = false;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(250 * failures));
    }
}

bool UiThemeIsDark() {
    int value = s_dark.load();
    if (value < 0) {
        Settings settings("display");
        const int restored = settings.GetBool("dark", BOARD_THEME_DARK_DEFAULT != 0) ? 1 : 0;
        s_dark.compare_exchange_strong(value, restored);
        value = s_dark.load();
    }
    return value != 0;
}

bool UiThemeSetDark(bool dark) {
    const bool changed = UiThemeIsDark() != dark;
    std::unique_lock<std::mutex> lock(s_persist_mutex);
    s_pending = dark ? 1 : 0;
    if (!s_writer) {
        s_writer = true;
        if (!TaskExecutor::Schedule([] { SaveTheme(nullptr); }, TaskDomain::Storage)) {
            s_writer = false;
            ESP_LOGE("UiTheme", "operation=save_preferences stage=create_task result=no_memory");
            return false;
        }
    }
    s_dark.store(dark ? 1 : 0);
    lock.unlock();
    if (!changed) {
        return true;
    }
    if (auto* display = lv_display_get_default()) {
        lv_obj_tree_walk(nullptr, InvertLocalColors, nullptr);
        UiThemeApply(display);
        if (auto* adapter = LVAdapterDisplay::Instance()) {
            adapter->RequestFullOnNextCommit();
        }
        lv_obj_invalidate(lv_display_get_screen_active(display));
    }
    ESP_LOGI("UiTheme", "operation=switch mode=%s", dark ? "night" : "day");
    return true;
}

bool UiThemeIsReading() {
    return s_reading;
}

void UiThemeSetReading(bool enabled) {
    s_reading = BOARD_SUPPORTS_READING_THEME && enabled;
}

void UiThemeApply(lv_display_t* display) {
    lv_theme_t* theme = lv_theme_mono_init(display, UiThemeIsDark(), UiFont());
    lv_display_set_theme(display, theme);
}
