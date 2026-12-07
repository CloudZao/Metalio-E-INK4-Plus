#include <stdint.h>
#include "app_api.h"

static const xz_app_api_t* app;
static int chinese;
static int current_orientation;
static unsigned layout_count;
static unsigned touch_count;
static void* status_label;
static char status_text[192];
static unsigned text_length;
static int directions[] = {XZ_APP_ORIENT_PORTRAIT, XZ_APP_ORIENT_LAND_LEFT,
                           XZ_APP_ORIENT_LAND_RIGHT, XZ_APP_ORIENT_PORTRAIT_DOWN};
static int corners[] = {0, 1, 2, 3};

static void Append(const char* value) {
    while (*value && text_length + 1 < sizeof(status_text)) {
        status_text[text_length++] = *value++;
    }
    status_text[text_length] = 0;
}

static void AppendNumber(unsigned value) {
    char digits[10];
    unsigned count = 0;
    do {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (count) {
        char digit[] = {digits[--count], 0};
        Append(digit);
    }
}

static const char* DirectionName(int direction) {
    static const char* const zh[] = {"竖屏", "左横屏", "右横屏", "倒置竖屏"};
    static const char* const en[] = {"Portrait", "Landscape left", "Landscape right", "Upside down"};
    return chinese ? zh[direction] : en[direction];
}

static void ShowStatus(const char* message) {
    text_length = 0;
    Append(DirectionName(current_orientation));
    Append("  ");
    AppendNumber((unsigned)app->width);
    Append(" x ");
    AppendNumber((unsigned)app->height);
    Append(chinese ? "  布局：" : "  Layout: ");
    AppendNumber(layout_count);
    Append("\n");
    Append(message);
    app->set_text(status_label, status_text);
}

static void Style(void* widget, unsigned size, unsigned border) {
    const xz_app_style_t style = {(uint16_t)size, XZ_APP_ALIGN_CENTER, 0, (uint8_t)border, 0};
    if (widget) {
        app->set_style(widget, &style);
    }
}

static void RequestOrientation(void* context) {
    const int direction = *(const int*)context;
    const int result = app->set_orientation(app->host_context, direction);
    if (result == XZ_APP_OK) {
        ShowStatus(direction == current_orientation
                       ? (chinese ? "已是该方向" : "Already in this direction")
                       : (chinese ? "等待旋转" : "Waiting for rotation"));
    } else {
        ShowStatus(chinese ? "无法旋转，请稍后重试" : "Rotation unavailable. Try again.");
    }
}

static void ToggleStatusBar(void* context) {
    (void)context;
    const int visible = app->get_status_bar_visible(app->host_context);
    if (visible < 0 || app->set_status_bar_visible(app->host_context, !visible) != XZ_APP_OK) {
        ShowStatus(chinese ? "无法切换，请稍后重试" : "Cannot change bar. Try again.");
        return;
    }
    ShowStatus(chinese ? "等待切换状态栏" : "Waiting for status bar");
}

static void TouchCorner(void* context) {
    const int corner = *(const int*)context;
    static const char* const zh[] = {"已点击左上", "已点击右上", "已点击左下", "已点击右下"};
    static const char* const en[] = {"Top left tapped", "Top right tapped", "Bottom left tapped", "Bottom right tapped"};
    ShowStatus(chinese ? zh[corner] : en[corner]);
    Append(chinese ? "  次数：" : "  Count: ");
    AppendNumber(++touch_count);
    app->set_text(status_label, status_text);
}

static void RebuildLayout(void* context, int orientation, int width, int height) {
    (void)context;
    current_orientation = orientation;
    ++layout_count;
    app->clear_children(app->root);
    void* title = app->label(app->root, 12, 8, width - 24, 38,
                             chinese ? "屏幕旋转测试" : "Screen rotation test");
    Style(title, 30, 0);
    status_label = app->label(app->root, 12, 50, width - 24, 76, "");
    Style(status_label, 25, 0);
    const int button_width = (width - 36) / 2;
    for (int index = 0; index < 4; ++index) {
        void* button = app->button(app->root, 12 + (index % 2) * (button_width + 12),
                                    134 + (index / 2) * 62, button_width, 54,
                                    DirectionName(directions[index]), RequestOrientation, &directions[index]);
        Style(button, 25, 2);
    }
    static const char* const zh[] = {"左上触点", "右上触点", "左下触点", "右下触点"};
    static const char* const en[] = {"Top L", "Top R", "Bottom L", "Bottom R"};
    for (int index = 0; index < 4; ++index) {
        void* button = app->button(app->root, 12 + (index % 2) * (width - 156),
                                    height - 124 + (index / 2) * 68, 132, 48,
                                    chinese ? zh[index] : en[index], TouchCorner, &corners[index]);
        Style(button, 25, 2);
    }
    const int visible = app->get_status_bar_visible(app->host_context);
    void* toggle = app->button(app->root, (width - 144) / 2, height - 56, 144, 48,
                                chinese ? (visible ? "隐藏状态栏" : "显示状态栏")
                                        : (visible ? "Hide bar" : "Show bar"),
                                ToggleStatusBar, 0);
    Style(toggle, 25, 2);
    ShowStatus(chinese ? "点击四个触点核对位置" : "Tap the four corner targets");
}

/**
 * @brief 创建屏幕旋转测试应用
 */
int app_main(int argc, char** argv) {
    if (argc != 1 || !argv || !argv[0]) {
        return XZ_APP_ERR_INVALID;
    }
    app = (const xz_app_api_t*)argv[0];
    if (app->abi_version != XZ_APP_ABI_VERSION || !XZ_APP_HAS_FIELD(app, get_status_bar_visible) ||
        !(app->capabilities & XZ_APP_CAP_ORIENTATION) ||
        !(app->capabilities & XZ_APP_CAP_STATUS_BAR) || !app->set_status_bar_visible ||
        !app->get_status_bar_visible || !app->set_orientation ||
        !app->get_orientation || !app->set_on_layout || !app->clear_children ||
        !app->set_style || !app->label || !app->button || !app->set_text) {
        return XZ_APP_ERR_UNSUPPORTED;
    }
    if (app->width < 480 || app->height < 380) {
        return XZ_APP_ERR_UNSUPPORTED;
    }
    chinese = app->language && app->language[0] == 'z';
    layout_count = 0;
    touch_count = 0;
    return app->set_on_layout(app->host_context, RebuildLayout, 0);
}
