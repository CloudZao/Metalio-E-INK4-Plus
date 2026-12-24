#include <cstddef>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "sysmgmt/storage/user_config.h"
#include "sysmgmt/tasks/task_executor.h"
#include "assets/lang_app_store.h"
#include "assets/lang_bluetooth.h"
#include "assets/lang_charging.h"
#include "assets/lang_config.h"
#include "assets/lang_haptic.h"
#include "assets/lang_log.h"
#include "assets/lang_network.h"
#include "assets/lang_pixel.h"
#include "assets/lang_reading.h"
#include "assets/lang_reader.h"
#include "assets/lang_screen.h"
#include "assets/lang_wallpaper.h"
#include "assets/lang_workbuddy.h"
#include "infra/storage/settings.h"
#include "business/weather/weather_cache.h"

#define TAG "Lang"

static std::mutex s_language_persist_mutex;       // 保护最新保存请求与工作任务归属
static const char* s_pending_language = nullptr;  // 仅借用规范化后的静态语言代码
static bool s_language_writer = false;            // 同时只运行一个语言保存任务

// X(name, zh, en)
#define LANG_STRING_LIST(X)                                                                                                                                                                \
    X(SETTINGS_THEME_READING, "阅读主题", "Reading Theme")                                                                                                                                 \
    X(READING_APPS, "我的应用", "My apps")                                                                                                                                                 \
    X(READING_MANAGE, "管理", "Manage")                                                                                                                                                    \
    X(READING_SHELF, "我的书架", "Shelf")                                                                                                                                                  \
    X(READING_TODAY, "今日阅读", "Today")                                                                                                                                                  \
    X(READING_TOTAL, "累计阅读", "Total")                                                                                                                                                  \
    X(READING_MINUTES, "分钟", "min")                                                                                                                                                      \
    X(READING_HOURS, "小时", "h")                                                                                                                                                          \
    X(READING_MORE, "更多", "More")                                                                                                                                                        \
    X(READING_EMPTY, "暂无书籍", "No books")                                                                                                                                               \
    X(READING_ACTIVE, "正在阅读", "Reading")                                                                                                                                               \
    X(READING_UPLOAD, "上传书籍", "Upload books")                                                                                                                                          \
    X(READING_UPLOAD_HINT, "书架暂无书籍，请先上传书籍。", "Upload a book to start reading.")                                                                                              \
    X(READING_OPEN_SHELF, "前往书架", "Open shelf")                                                                                                                                        \
    X(READING_SHELF_HINT, "从书架中选择一本书，开始阅读。", "Choose a book from your shelf.")                                                                                              \
    X(SETTINGS_STORAGE_USB_CAMERA_RESTART, "USB摄像头占用中，请重启后再使用U盘。",                                                                                                         \
      "USB camera is in use. Restart before using USB disk.")                                                                                                                              \
    X(TOUCH_MISSING_HINT, "未检测到触摸屏，请关机后检查连接。",                                                                                                                            \
      "Touchscreen not detected. Power off and check the connection.")                                                                                                                     \
    X(STORE_READING_INSTALLED, "正在读取已安装应用…", "Reading installed apps…")                                                                                                           \
    X(STORE_FETCHING, "正在获取商店应用…", "Fetching store apps…")                                                                                                                         \
    X(STORE_FETCHING_DETAIL, "正在获取应用详情…", "Fetching app details…")                                                                                                                 \
    X(STORE_REFRESHED, "应用列表已更新", "App list updated")                                                                                                                               \
    X(STORE_OFFLINE_INSTALLED, "无法连接应用商店，已安装应用仍可使用",                                                                                                                     \
      "Cannot connect to App Store. Installed apps are still available.")                                                                                                                  \
    X(STORE_NO_INSTALLED, "暂无已安装应用", "No installed apps")                                                                                                                           \
    X(STORE_EMPTY, "暂无可用应用", "No apps available")                                                                                                                                    \
    X(STORE_QUEUED, "等待安装", "Queued")                                                                                                                                                  \
    X(STORE_CANCELLING, "正在取消", "Cancelling")                                                                                                                                          \
    X(STORE_CANCELLED, "已取消安装", "Installation cancelled")                                                                                                                             \
    X(STORE_VERIFYING, "正在校验…", "Verifying…")                                                                                                                                          \
    X(STORE_INSTALLING, "正在安装…", "Installing…")                                                                                                                                        \
    X(STORE_REMOVING, "正在删除应用…", "Uninstalling app…")                                                                                                                                \
    X(STORE_INSTALLED_DONE, "应用已安装", "App installed")                                                                                                                                 \
    X(STORE_UPDATED, "应用已更新", "App updated")                                                                                                                                          \
    X(STORE_REMOVED, "应用已删除", "App uninstalled")                                                                                                                                      \
    X(STORE_CAT_OFFICIAL, "官方推荐", "Official")                                                                                                                                          \
    X(STORE_CAT_RECOMMEND, "推荐", "Recommended")                                                                                                                                          \
    X(STORE_CAT_GAME, "游戏", "Games")                                                                                                                                                     \
    X(STORE_CAT_OFFICE, "办公", "Office")                                                                                                                                                  \
    X(STORE_CAT_PUZZLE, "益智", "Puzzle")                                                                                                                                                  \
    X(STORE_CAT_FOCUS, "专注", "Focus")                                                                                                                                                    \
    X(STORE_CAT_TREND, "潮流", "Trend")                                                                                                                                                    \
    X(STORE_SEARCH_HINT, "搜索应用名称", "Search app name")                                                                                                                            \
    X(STORE_DETAILS, "应用详情", "App details")                                                                                                                                            \
    X(STORE_VERSION, "当前版本", "Version")                                                                                                                                                \
    X(STORE_SIZE, "应用大小", "App size")                                                                                                                                                  \
    X(STORE_CATEGORY, "类别", "Category")                                                                                                                                                  \
    X(STORE_LANGUAGE, "语言", "Languages")                                                                                                                                                 \
    X(STORE_LANGUAGE_ZH, "简体中文", "Simplified Chinese")                                                                                                                                 \
    X(STORE_LANGUAGE_EN, "英语", "English")                                                                                                                                                \
    X(STORE_DESCRIPTION, "应用描述", "Description")                                                                                                                                        \
    X(STORE_RELEASE_NOTES, "更新说明", "Release notes")                                                                                                                                    \
    X(STORE_PROVIDER, "提供者", "Provider")                                                                                                                                                \
    X(STORE_LAST_UPDATED, "最近更新", "Last updated")                                                                                                                                      \
    X(STORE_NOT_PROVIDED, "未提供", "Not provided")                                                                                                                                        \
    X(STORE_LOCATION, "存储位置", "Storage")                                                                                                                                               \
    X(STORE_CANCEL, "取消", "Cancel")                                                                                                                                                      \
    X(STORE_NO_MATCH, "暂无符合条件的应用", "No matching apps")                                                                                                                            \
    X(STORE_TITLE, "应用商店", "App Store")                                                                                                                                                \
    X(STORE_INSTALL, "安装", "Install")                                                                                                                                                    \
    X(STORE_UPDATE, "更新", "Update")                                                                                                                                                      \
    X(STORE_CHECK_UPDATE, "检查更新", "Check for updates")                                                                                                                                 \
    X(STORE_UPDATE_CONFIRM_FMT, "发现新版本 %s\n是否更新？", "New version available: %s\nUpdate this app?")                                                                                \
    X(STORE_CONFIRM, "确认", "Confirm")                                                                                                                                                    \
    X(STORE_RUN, "打开", "Open")                                                                                                                                                           \
    X(STORE_REMOVE, "删除应用", "Uninstall")                                                                                                                                               \
    X(STORE_FEEDBACK, "反馈", "Feedback")                                                                                                                                                  \
    X(STORE_FEEDBACK_TITLE, "应用反馈", "App feedback")                                                                                                                                    \
    X(STORE_FEEDBACK_HINT, "描述这个应用的问题", "Describe the problem with this app")                                                                                                     \
    X(STORE_FEEDBACK_SENDING, "正在提交反馈…", "Sending feedback…")                                                                                                                         \
    X(STORE_FEEDBACK_DONE, "反馈已提交", "Feedback sent")                                                                                                                                  \
    X(STORE_FEEDBACK_EMPTY, "请先输入反馈内容", "Enter feedback first")                                                                                                                    \
    X(STORE_FEEDBACK_LIMIT, "最多300字", "Up to 300 characters")                                                                                                                      \
    X(STORE_LOADING, "正在读取应用…", "Loading apps…")                                                                                                                                     \
    X(STORE_BUSY, "正在处理，请稍候…", "Working. Please wait…")                                                                                                                            \
    X(STORE_DOWNLOAD_BUSY, "正在下载中，请稍后再试", "Download in progress. Please try again later.")                                                                                      \
    X(STORE_CURRENT, "已是最新版本", "Already up to date")                                                                                                                                 \
    X(STORE_REMOVE_CONFIRM, "确认删除此应用？本机安装文件将被删除，可从商店重新安装。",                                                                                                    \
      "Uninstall this app? Local installation files will be deleted. You can install it again from the Store.")                                                                            \
    X(STORE_SD_ERROR, "SD 卡不可用或写入失败，请检查 SD 卡及 USB 模式",                                                                                                                    \
      "SD card unavailable or write failed. Check the card and USB mode.")                                                                                                                 \
    X(STORE_FORBIDDEN, "设备未绑定或归属异常，请检查设备绑定", "Device binding unavailable. Check device binding.")                                                                        \
    X(STORE_UNAVAILABLE, "应用版本不可用，请刷新列表", "App version unavailable. Refresh the list.")                                                                                       \
    X(STORE_CATALOG_EXPIRED, "应用列表已过期，请刷新", "App list expired. Refresh the list.")                                                                                              \
    X(STORE_WITHDRAWN, "此版本已下架，请刷新列表", "This version was withdrawn. Refresh the list.")                                                                                        \
    X(STORE_PACKAGE_CHANGED, "下载信息已变化，请重新安装", "Download information changed. Install again.")                                                                                 \
    X(STORE_RANGE_ERROR, "下载进度无效，请重新安装", "Download progress invalid. Install again.")                                                                                          \
    X(STORE_UNSUPPORTED, "设备或固件不兼容，请检查固件版本", "Device or firmware incompatible. Check firmware.")                                                                           \
    X(STORE_SERVICE_BUSY, "服务繁忙，请稍后重试", "Service busy. Try again later.")                                                                                                        \
    X(STORE_NETWORK_ERROR, "无法连接应用商店，请检查网络", "Cannot connect to App Store. Check the network.")                                                                              \
    X(STORE_VERIFY_ERROR, "应用文件校验失败，请重新下载", "App file verification failed. Download it again.")                                                                              \
    X(STORE_MEMORY_ERROR, "可用内存不足，请关闭其他功能后重试",                                                                                                                            \
      "Not enough memory. Close other features and try again.")                                                                                                                            \
    X(STORE_RUN_ERROR, "应用加载失败，请检查应用与固件的兼容性",                                                                                                                           \
      "App could not load. Check app and firmware compatibility.")                                                                                                                         \
    X(STORE_INVALID, "应用目录无效或接口版本不兼容", "Invalid app catalog or incompatible API version.")                                                                                   \
    X(STORE_SERVER_ERROR, "应用商店地址无效，请检查服务配置", "Invalid store address. Check service settings.")                                                                            \
    X(DEVICE_GO_BIND, "前往绑定", "Link device")                                                                        \
    X(YUNXIN_BINDING_CHECKING, "正在检查设备绑定，请稍候…", "Checking device link. Please wait...")                                                                                        \
    X(YUNXIN_BINDING_SCAN, "请使用小程序扫码绑定设备\n完成绑定后即可使用此功能",                                                                                                           \
      "Scan with the mini program to link your device.\nThis feature is available once linking is complete.")                                                                              \
    X(YUNXIN_BINDING_RETRY, "暂时无法确认设备绑定，正在重试\n请保持网络连接",                                                                                                              \
      "Unable to confirm the device link. Retrying...\nKeep your device connected to Wi-Fi.")                                                                                              \
    X(BOOK_FONT_DECREASE, "减小字号", "Smaller text")                                                                                                                                      \
    X(BOOK_FONT_INCREASE, "增加字号", "Larger text")                                                                                                                                       \
    X(BOOK_TURN_INTERVAL, "间隔", "Interval")                                                                                                                                              \
    X(BOOK_DEFAULT, "默认", "Default")                                                                                                                                                     \
    X(BOOK_DECREASE, "减小", "Decrease")                                                                                                                                                   \
    X(BOOK_INCREASE, "增加", "Increase")                                                                                                                                                   \
    X(BOOK_LETTER_GAP, "字间距", "Letter spacing")                                                                                                                                         \
    X(BOOK_INDENT, "首行缩进", "First-line indent")                                                                                                                                        \
    X(BOOK_AA_STRENGTH, "强度", "Strength")                                                                                                                                                \
    X(BOOK_AA_LOW, "弱", "Low")                                                                                                                                                            \
    X(BOOK_AA_MEDIUM, "中", "Medium")                                                                                                                                                      \
    X(BOOK_AA_HIGH, "强", "High")                                                                                                                                                          \
    X(BOOK_FOOTER_LAYOUT, "信息布局", "Information layout")                                                                                                                                \
    X(BOOK_FOOTER_BOTTOM, "全部底部", "All at bottom")                                                                                                                                     \
    X(BOOK_CHAPTER_LOADING, "章节内容加载中…", "Loading chapter…") \
    X(BOOK_FOOTER_SPLIT, "上下分栏", "Top and bottom") \
    X(BOOK_INFO_PERCENT, "百分比进度", "Percentage") \
    X(BOOK_INFO_PAGES, "页码", "Page number") \
    X(BOOK_INFO_SELECT, "选择信息", "Information") \
    X(BOOK_POSITION_SELECT, "选择位置", "Position") \
    X(BOOK_POSITION_TOP_LEFT, "顶部左", "Top left") \
    X(BOOK_POSITION_TOP_CENTER, "顶部中", "Top center") \
    X(BOOK_POSITION_TOP_RIGHT, "顶部右", "Top right") \
    X(BOOK_POSITION_BOTTOM_LEFT, "底部左", "Bottom left") \
    X(BOOK_POSITION_BOTTOM_CENTER, "底部中", "Bottom center") \
    X(BOOK_POSITION_BOTTOM_RIGHT, "底部右", "Bottom right") \
    X(BOOK_APPLY_SETTINGS, "应用设置", "Apply settings") \
    X(BOOK_APPLY_SUCCEEDED, "应用成功", "Applied") \
    X(BOOK_APPLY_FAILED, "应用失败", "Apply failed") \
    X(BOOK_CUSTOM_LAYOUT, "自定义布局", "Custom layout") \
    X(BOOK_PREVIEW_BODY, "　　渭北春天树，江东日暮云。", "  Spring trees north of Wei; dusk clouds over Jiangdong.") \
    X(BOOK_UNDERLINE_POSITION, "上下位置", "Line position")                                                                                                                                \
    X(BOOK_INDENT_ONE, "1字", "1 char")                                                                                                                                                    \
    X(BOOK_INDENT_TWO, "2字", "2 chars")                                                                                                                                                   \
    X(BOOK_INDENT_THREE, "3字", "3 chars")                                                                                                                                                 \
    X(SETTINGS_TEST_FRONTLIGHT_START, "点击开启", "Tap to turn on")                                                                                                                        \
    X(DEVICE_ACTIVATE_FIRST, "请先前往 CloudZao App 或小程序绑定设备", "Link your device in the CloudZao app or mini program first.") \
    X(DEVICE_LINK_APP_FIRST, "请先前往 CloudZao App 绑定设备", "Link your device in the CloudZao app first.")                                                                          \
    X(STORAGE_IO_ERROR, "SD 卡读写异常，请检查后重试", "SD card read/write error. Check it and retry.")                                                                                                                       \
    X(AUDIO_SERVICE_NOT_READY, "音频服务尚未就绪，请稍后重试", "Audio service is not ready. Try again shortly.")                                                                           \
    X(AUDIO_CALLBACK_UNAVAILABLE, "录音回调不可用，请重新进入应用", "Recording is unavailable. Reopen the app.")                                                                           \
    X(AUDIO_RECORDING_BUSY, "上一轮录音尚未结束，请稍后重试",                                                                                                                              \
      "The previous recording is still finishing. Try again shortly.")                                                                                                                     \
    X(AUDIO_MIC_BUSY, "麦克风正被其他功能使用，请结束后重试",                                                                                                                              \
      "The microphone is in use. Stop the other recording and retry.")                                                                                                                     \
    X(AUDIO_RECORDING_MEMORY, "录音内存不足，请稍后重试", "Not enough memory to record. Try again shortly.")                                                                               \
    X(AUDIO_PROCESSOR_FAILED, "录音处理器初始化失败，请重新进入应用",                                                                                                                      \
      "Recording initialization failed. Reopen the app.")                                                                                                                                  \
    X(TTF_SIZE_FAILED_FMT, "无法设置字号 %d", "Cannot set font size %d")                                                                                                                   \
    X(TTF_SD_IO_FAILED, "存储卡读写失败，请检查存储卡", "SD card read/write failed. Check the card.")                                                                                      \
    X(TTF_NO_GLYPHS_FMT, "字号 %d 无可用字形", "No glyphs available at size %d")                                                                                                           \
    X(TTF_WRITE_FAILED, "字体写入失败，请检查存储卡", "Cannot write font. Check the SD card.")                                                                                             \
    X(TTF_VERIFY_FAILED, "字体校验失败，请重新转换", "Font verification failed. Convert again.")                                                                                           \
    X(TTF_TEMPLATE_INVALID, "模板字体无效，请重新导入", "Invalid template font. Import it again.")                                                                                         \
    X(TTF_ENGINE_INIT_FAILED, "字体引擎初始化失败", "Font engine initialization failed")                                                                                                   \
    X(TTF_SOURCE_OPEN_FAILED, "无法打开源字体，请检查字体文件", "Cannot open source font. Check the file.")                                                                                \
    X(TTF_JOB_INVALID, "转换任务无效，请重新转换", "Invalid conversion job. Convert again.")                                                                                               \
    X(TTF_START_FAILED, "无法启动转换，请稍后重试", "Cannot start conversion. Try again shortly.")                                                                                         \
    X(TTF_CANCELLED, "转换已取消", "Conversion cancelled")                                                                                                                                 \
    X(TTF_GLYPH_MEMORY, "字形缓存内存不足，请减小字号", "Not enough memory for glyphs. Reduce the font size.")                                                                             \
    X(TTF_CANCELLED_OR_NO_SD, "转换已取消或 SD 卡不可用", "Conversion cancelled or SD card unavailable")                                                                                   \
    X(ASSISTANT_PHOTO_FAILED, "无法拍照，请检查摄像头后重试", "Cannot capture. Check the camera and retry.")                                                                               \
    X(ASSISTANT_PHOTO_BUSY, "拍照、录音或上传正在进行，请稍后重试",                                                                                                                        \
      "Capture, recording or upload in progress. Retry shortly.")                                                                                                                          \
    X(ASSISTANT_PHOTO_CLOSE, "请先关闭图片预览", "Close the image preview first.")                                                                                                         \
    X(ASSISTANT_PHOTO_UPLOADING, "正在上传图片…", "Uploading image…")                                                                                                                      \
    X(ASSISTANT_PHOTO_ANALYSIS_FAILED, "图片分析失败，照片已保留，请重试",                                                                                                                 \
      "Image analysis failed. Photo kept. Retry.")                                                                                                                                         \
    X(ASSISTANT_PHOTO_DISABLED, "识图服务未开启，照片已保留", "Image service is disabled. Photo kept.")                                                                                    \
    X(ASSISTANT_PHOTO_SENT, "图片提问已发送", "Image question sent.")                                                                                                                      \
    X(ASSISTANT_PHOTO_QUESTION_FAILED, "提问未发送，照片已保留，请重试", "Question not sent. Photo kept. Retry.")                                                                          \
    X(ASSISTANT_PHOTO_HISTORY_FAILED, "图片已上传，未能加入聊天记录，请重试",                                                                                                              \
      "Image uploaded but not added to chat. Retry.")                                                                                                                                      \
    X(ASSISTANT_PHOTO_UPLOAD_FAILED, "图片上传失败，照片已保留，请重试", "Upload failed. Photo kept. Retry.")                                                                              \
    X(ASSISTANT_RELEASE_SEND, "松开发送", "Release to send")                                                                                                                               \
    X(ASSISTANT_SEND, "发送", "Send")                                                                                                                                                      \
    X(ASSISTANT_USER_PREFIX, "用户：", "User: ")                                                                                                                                           \
    X(ASSISTANT_CONNECTING_HOLD, "正在连接语音服务，请继续按住", "Connecting to voice service. Keep holding.")                                                                             \
    X(BOOK_IMPORT_TTF, "导入 TTF", "Import TTF")                                                                                                                                           \
    X(BOOK_ORIENT_AUTO, "自动", "Auto")                                                                                                                                                    \
    X(BOOK_ORIENT_TITLE, "阅读方向", "Orientation")                                                                                                                                        \
    X(BOOK_WRITING_HORIZONTAL, "横排", "Horizontal")                                                                                                                                       \
    X(BOOK_WRITING_VERTICAL, "竖排", "Vertical")                                                                                                                                           \
    X(BOOK_WRITING_TITLE, "文字排版", "Text layout")                                                                                                                                       \
    X(BOOK_TEXT_ALIGN, "对齐方式", "Alignment") \
    X(BOOK_TEXT_ALIGN_LEFT, "左对齐", "Left") \
    X(BOOK_TEXT_ALIGN_JUSTIFY, "两端对齐", "Justified") \
    X(BOOK_INLINE_IMAGES, "页内插图", "Illustrations") \
    X(BOOK_HYPHENATION, "自动断词", "Hyphenation") \
    X(BOOK_ILLUSTRATION, "[插图]", "[Illustration]") \
    X(BOOK_TEXT_DIRECTION, "文字方向", "Text direction")                                                                                                                                   \
    X(BOOK_TEXT_LEFT_TO_RIGHT, "从左往右", "Left to right")                                                                                                                                \
    X(BOOK_TEXT_RIGHT_TO_LEFT, "从右往左", "Right to left")                                                                                                                                \
    X(BOOK_TURN_PUSH, "推白翻页", "Wipe")                                                                                                                                                  \
    X(BOOK_TURN_TITLE, "翻页设置", "Page turn settings")                                                                                                                                   \
    X(BOOK_SHAKE_TURN, "晃动翻页", "Shake to turn")                                                                                                                                        \
    X(BOOK_SHAKE_LEVEL, "灵敏度", "Sensitivity")                                                                                                                                           \
    X(BOOK_AUTO_TURN, "定时翻页", "Auto turn")                                                                                                                                             \
    X(BOOK_SPACING_TITLE, "行距设置", "Line spacing")                                                                                                                                      \
    X(BOOK_PARA_GAP_TITLE, "段距设置", "Paragraph gap")                                                                                                                                    \
    X(BOOK_BACKGROUND_GRID, "方格", "Grid")                                                                                                                                                \
    X(BOOK_BACKGROUND_DOTS, "点阵", "Dots")                                                                                                                                                \
    X(BOOK_BACKGROUND_TITLE, "阅读背景", "Background")                                                                                                                                     \
    X(BOOK_CUSTOM, "自定义", "Custom")                                                                                                                                                     \
    X(BOOK_FONT_LOADING, "字体加载中…", "Loading fonts...")                                                                                                                                \
    X(BOOK_BOOKMARKS, "书签", "Bookmarks")                                                                                                                                                 \
    X(BOOK_LAYOUT_WAIT, "正文正在编排，请稍后操作", "Laying out text. Try again shortly.")                                                                                                 \
    X(COMMON_MEMORY_RETRY, "内存不足，请稍后操作", "Not enough memory. Try again shortly.")                                                                                                \
    X(BOOK_BOOKMARKS_EMPTY, "暂无书签", "No bookmarks")                                                                                                                                    \
    X(BOOK_DURATION_HM_FMT, "%u小时%u分钟", "%uh %um")                                                                                                                                     \
    X(BOOK_READING_PROGRESS, "阅读进度", "Reading progress")                                                                                                                               \
    X(BOOK_CHAPTER_PREV, "上一章", "Prev chapter")                                                                                                                                         \
    X(BOOK_CHAPTER_NEXT, "下一章", "Next chapter")                                                                                                                                         \
    X(BOOK_PAGE_PREV, "上一页", "Previous page")                                                                                                                                           \
    X(BOOK_PAGE_NEXT, "下一页", "Next page")                                                                                                                                               \
    X(BOOK_PAGE_FMT, "第%d页", "Page %d")                                                                                                                                                  \
    X(BOOK_COMIC_SETTING_SAVED, "设置已保存，漫画暂不支持应用此项设置",                                                                                                                    \
      "Saved. This setting does not apply to comics.")                                                                                                                                     \
    X(BOOK_FONT_SELECT, "选择字体", "Choose font")                                                                                                                                         \
    X(BOOK_READING_SETTINGS, "阅读设置", "Reading settings")                                                                                                                               \
    X(BOOK_SELECTED_ITEMS_FMT, "已选 %u 项", "Selected %u")                                                                                                                                \
    X(BOOK_TAP_MENU_REQUIRED, "至少保留一个菜单唤醒区域", "Keep at least one tap zone assigned to Menu.")                                                                                  \
    X(TTF_SOURCE, "源字体", "Source font")                                                                                                                                                 \
    X(TTF_OUTPUT, "输出", "Output")                                                                                                                                                        \
    X(TTF_SUCCESS, "字体转换成功，已加入字体列表", "Font converted and added to the font list.")                                                                                           \
    X(TTF_CONVERTING, "转换中", "Converting")                                                                                                                                              \
    X(TTF_FAILED, "转换失败", "Conversion failed")                                                                                                                                         \
    X(TTF_EMPTY, "未找到 TTF/OTF 字体\n请放入 SD 卡 metalio/e-ink/fonts_ttf 目录",                                                                                                         \
      "No TTF/OTF fonts found\nPlace fonts in metalio/e-ink/fonts_ttf on the SD card")                                                                                                     \
    X(TTF_SIZE_RANGE, "字号（20–80px）", "Font size (20–80px)")                                                                                                                            \
    X(TTF_OVERWRITE_HINT, "同名 .ef 文件将被覆盖。离开页面或待机将取消转换，请勿拔卡。\n直接应用会降低翻页速度。",                                                                         \
      "Existing .ef files with the same name will be replaced. Leaving this page or entering standby cancels conversion. Keep the SD card inserted.\nApplying directly slows page turns.") \
    X(TTF_START, "开始转换", "Convert")                                                                                                                                                    \
    X(TTF_APPLY, "直接应用", "Apply directly")                                                                                                                                             \
    X(TTF_APPLY_FAILED, "字体加载失败，请检查字体文件或减小字号",                                                                                                                          \
      "Cannot load font. Check the file or reduce the size.")                                                                                                                              \
    X(TTF_OUTPUT_NAME_TOO_LONG, "输出名称过长或无效，请缩短源字体文件名后重试",                                                                                                            \
      "Output name too long or invalid. Shorten the source filename and retry.")                                                                                                           \
    X(TTF_GENERATING, "正在生成字库", "Generating font")                                                                                                                                   \
    X(TTF_PROGRESS_HINT, "转换完成后，字库将加入字体列表。离开页面或待机将取消转换，请勿拔卡。",                                                                                           \
      "The converted font will appear in the font list. Leaving this page or entering standby cancels conversion. Keep the SD card inserted.")                                             \
    X(TTF_FAILED_FMT, "转换失败：%.60s", "Conversion failed: %.60s")                                                                                                                       \
    X(TTF_BACK_TO_LIST, "返回导入列表", "Back to imports")                                                                                                                                 \
    X(BOOK_VIEW_COVER, "封面", "Covers")                                                                                                                                                   \
    X(BOOK_VIEW_LIST, "列表", "List")                                                                                                                                                      \
    X(BOOK_WEEK_READING, "本周阅读", "This week")                                                                                                                                          \
    X(BOOK_MINUTES_FMT, "%.1f 分钟", "%.1f min")                                                                                                                                           \
    X(BOOK_WEEK_MON, "一", "M")                                                                                                                                                            \
    X(BOOK_WEEK_TUE, "二", "T")                                                                                                                                                            \
    X(BOOK_WEEK_WED, "三", "W")                                                                                                                                                            \
    X(BOOK_WEEK_THU, "四", "T")                                                                                                                                                            \
    X(BOOK_WEEK_FRI, "五", "F")                                                                                                                                                            \
    X(BOOK_WEEK_SAT, "六", "S")                                                                                                                                                            \
    X(BOOK_WEEK_SUN, "日", "S")                                                                                                                                                            \
    X(BOOK_WEEK_DURATION, "本周阅读时长", "This week")                                                                                                                                     \
    X(BOOK_TOTAL_DURATION, "总阅读时长", "Total reading time")                                                                                                                             \
    X(TRANSFER_SD_CAPACITY_FAILED, "SD 卡容量读取失败", "Cannot read SD card capacity")                                                                                                    \
    X(TRANSFER_RECOVERY_FAILED, "目录读取或上传恢复失败", "Cannot read directory or recover uploads")                                                                                      \
    X(TRANSFER_DIRECTORY_MISSING, "目录不存在", "Directory not found")                                                                                                                     \
    X(TRANSFER_DIRECTORY_FAILED, "目录读取失败，请检查 SD 卡后刷新",                                                                                                                       \
      "Cannot read directory. Check the SD card and refresh.")                                                                                                                             \
    X(TRANSFER_DOWNLOAD_BUSY, "上传期间暂不支持下载，请完成后重试",                                                                                                                        \
      "Wait for the upload to finish before downloading.")                                                                                                                                 \
    X(TRANSFER_READ_FAILED, "无法读取", "Cannot read file")                                                                                                                                \
    X(TRANSFER_SD_FULL, "SD 卡空间不足，原文件保留", "SD card is full. The original file is preserved.")                                                                                   \
    X(TRANSFER_MEMORY, "设备内存不足，上传已停止，原文件保留；请稍后重试",                                                                                                                 \
      "Not enough memory. Upload stopped; the original file is preserved. Try again shortly.")                                                                                             \
    X(STORAGE_RESTART_REQUIRED, "内存卡状态异常，请重启设备后再试",                                                                                                                        \
      "SD card error. Restart the device and try again.")                                                                                                                                  \
    X(TRANSFER_WRITE_FAILED, "SD 卡写入失败，原文件保留；请检查内存卡后重试",                                                                                                              \
      "SD card write failed. The original file is preserved. Check the card and retry.")                                                                                                   \
    X(TRANSFER_DISCONNECTED, "连接中断，未提交的文件已清理，原文件保留",                                                                                                                   \
      "Disconnected. Uncommitted files were removed; the original file is preserved.")                                                                                                     \
    X(TRANSFER_UPLOAD_BUSY, "已有上传在进行，请稍后重试", "An upload is in progress. Try again shortly.")                                                                                  \
    X(TRANSFER_INVALID_ID, "上传任务标识无效", "Invalid upload ID")                                                                                                                        \
    X(TRANSFER_ALREADY_HANDLED, "此上传任务已处理，请刷新目录确认结果",                                                                                                                    \
      "Upload already processed. Refresh the directory to check the result.")                                                                                                              \
    X(TRANSFER_ENCODING_UNSUPPORTED, "不支持此上传编码，请刷新页面重试",                                                                                                                   \
      "Unsupported upload encoding. Refresh the page and retry.")                                                                                                                          \
    X(TRANSFER_INVALID_FILE, "文件名、路径或文件大小无效", "Invalid file name, path or size")                                                                                              \
    X(TRANSFER_INVALID_SIZE, "文件大小无效", "Invalid file size")                                                                                                                          \
    X(TRANSFER_SD_CAPACITY_UNAVAILABLE, "无法读取 SD 卡容量", "Cannot read SD card capacity")                                                                                              \
    X(TRANSFER_EXISTS_CHOOSE, "已存在同名项目，请重新选择处理方式",                                                                                                                        \
      "An item with this name already exists. Choose how to proceed.")                                                                                                                     \
    X(TRANSFER_TARGET_CHECK_FAILED, "无法检查目标文件", "Cannot check the destination file")                                                                                               \
    X(TRANSFER_TEMP_FAILED, "无法创建临时文件，原文件保留",                                                                                                                                \
      "Cannot create temporary file. The original file is preserved.")                                                                                                                     \
    X(TRANSFER_INCOMPLETE, "上传不完整，原文件保留", "Incomplete upload. The original file is preserved.")                                                                                 \
    X(TRANSFER_CANCELLED, "上传已取消，原文件保留", "Upload cancelled. The original file is preserved.")                                                                                   \
    X(TRANSFER_TARGET_CHANGED, "同名项目已变化，请重新上传", "The destination item has changed. Upload again.")                                                                            \
    X(TRANSFER_TARGET_CHECK_PRESERVED, "无法检查目标文件，原文件保留",                                                                                                                     \
      "Cannot check the destination file. The original file is preserved.")                                                                                                                \
    X(TRANSFER_BACKUP_FAILED, "无法保护原文件，已取消覆盖",                                                                                                                                \
      "Cannot back up the original file. Replacement cancelled.")                                                                                                                          \
    X(TRANSFER_COMMIT_FAILED, "提交失败，原文件保留", "Save failed. The original file is preserved.")                                                                                      \
    X(TRANSFER_RESTORE_FAILED, "提交失败，原文件备份已保留，恢复 SD 卡后刷新目录重试",                                                                                                     \
      "Save failed. The original backup is preserved. Restore the SD card, refresh and retry.")                                                                                            \
    X(TRANSFER_INVALID_STREAM, "压缩流或数据长度错误，原文件保留",                                                                                                                         \
      "Invalid compressed data or length. The original file is preserved.")                                                                                                                \
    X(TRANSFER_UPLOAD_MISSING, "未找到此连接的上传任务", "No upload found for this connection")                                                                                            \
    X(TRANSFER_INVALID_COMMAND, "上传命令无效", "Invalid upload command")                                                                                                                  \
    X(TRANSFER_PATH_BUSY, "此路径正在上传，请完成后重试", "An upload is using this path. Wait for it to finish.")                                                                          \
    X(TRANSFER_CREATE_FAILED, "创建失败", "Creation failed")                                                                                                                               \
    X(TRANSFER_DELETE_ROOT_INVALID, "路径无效或不允许删除根目录",                                                                                                                          \
      "Invalid path or root directory deletion is not allowed")                                                                                                                            \
    X(TRANSFER_DIRECTORY_BUSY, "此路径包含正在上传的文件，请完成后重试",                                                                                                                   \
      "This directory contains an active upload. Wait for it to finish.")                                                                                                                  \
    X(TRANSFER_DELETE_PARTIAL,                                                                                                                                                             \
      "部分项目未删除，可能是文件使用中、路径过长或 SD 卡异常；已删除内容无法恢复，请刷新确认",                                                                                            \
      "Some items could not be deleted. Files may be in use, paths too long, or the SD card faulty. Deleted items cannot be restored. Refresh to check.")                                  \
    X(TRANSFER_PATH_UNAVAILABLE, "路径过长或目录暂不可用", "Path is too long or directory is unavailable")                                                                                 \
    X(TRANSFER_EXISTS, "已存在同名项目", "An item with this name already exists")                                                                                                          \
    X(TRANSFER_ITEM_CHECK_FAILED, "无法检查目标项目", "Cannot check the destination item")                                                                                                 \
    X(TRANSFER_RENAME_FAILED, "改名失败", "Rename failed")                                                                                                                                 \
    X(TRANSFER_MOVE_SELF, "不能移动到自身或子目录", "Cannot move into itself or a subdirectory")                                                                                           \
    X(TRANSFER_DEST_UNAVAILABLE, "路径过长或目标目录暂不可用", "Path is too long or destination is unavailable")                                                                           \
    X(TRANSFER_DEST_EXISTS, "目标已存在同名项目", "An item with this name already exists at the destination")                                                                              \
    X(TRANSFER_MOVE_FAILED, "移动失败", "Move failed")                                                                                                                                     \
    X(TRANSFER_HOTSPOT_STOPPING, "热点正在关闭", "Hotspot is shutting down")                                                                                                               \
    X(TRANSFER_REQUEST_BUSY, "文件请求繁忙，请稍后重试", "File service is busy. Try again shortly.")                                                                                       \
    X(CLOUD_WIFI_PREPARING, "正在准备WIFI传输…", "Preparing Wi-Fi transfer...")                                                                                                            \
    X(CLOUD_TAB_WIFI, "WIFI传输", "Wi-Fi")                                                                                                                                                 \
    X(COMMON_RESTART, "重启", "Restart")                                                                                                                                                   \
    X(NETWORK_SCANNING_SHORT, "正在扫描", "Scanning")                                                                                                                                      \
    X(NETWORK_SAVED_COUNT_FMT, "已保存（%d）", "Saved (%d)")                                                                                                                               \
    X(NETWORK_UNSAVED_COUNT_FMT, "未保存（%d）", "Unsaved (%d)")                                                                                                                           \
    X(NETWORK_NO_SAVED_NEARBY, "附近暂无已保存网络", "No saved networks nearby")                                                                                                           \
    X(NETWORK_NO_UNSAVED_NEARBY, "附近暂无未保存网络", "No unsaved networks nearby")                                                                                                       \
    X(NETWORK_TRANSFER_READY, "WIFI传输已就绪", "Wi-Fi transfer is ready")                                                                                                                 \
    X(NETWORK_TRANSFER_OPEN_HINT, "手机或电脑连接同一WIFI\n扫码或用浏览器打开下方网址",                                                                                                    \
      "Connect your phone or computer to the same Wi-Fi network.\nScan the code or open the address below in a browser.")                                                                  \
    X(NETWORK_TRANSFER_STOP_HINT, "切换传输方式或退出传输页将停止传输",                                                                                                                    \
      "Switching transfer mode or leaving this page stops the transfer.")                                                                                                                  \
    X(NETWORK_BACK_TO_LIST, "返回列表", "Back to list")                                                                                                                                    \
    X(NETWORK_CURRENT_SSID_FMT, "当前网络：%s", "Network: %s")                                                                                                                             \
    X(QUICK_ENABLED, "已开启", "On")                                                                                                                                                       \
    X(QUICK_DISABLED, "已关闭", "Off")                                                                                                                                                     \
    X(QUICK_SWITCHING, "切换中", "Switching")                                                                                                                                              \
    X(QUICK_FAILED, "请重试", "Retry")                                                                                                                                                     \
    X(QUICK_CONNECTED, "已连接", "Connected")                                                                                                                                              \
    X(QUICK_CONNECTING, "连接中", "Connecting")                                                                                                                                            \
    X(QUICK_DISCONNECTED, "未连接", "Offline")                                                                                                                                             \
    X(SETTINGS_DISPLAY_GRAY_HINT, "清屏后显示 16 阶原生灰度；00 为黑，15 为白。",                                                                                                          \
      "After clearing, 16 native gray levels are displayed: 00 is black; 15 is white.")                                                                                                    \
    X(SETTINGS_DISPLAY_BUSY, "屏幕忙，请稍后重试。", "Display is busy. Try again shortly.")                                                                                                \
    X(SETTINGS_TEST_DISPLAY, "显示测试", "Display test")                                                                                                                                   \
    X(SETTINGS_DISPLAY_START_HINT, "点击“16 阶灰阶”开始测试。\n下方应显示从黑到白的 16 条灰阶，编号 00–15。",                                                                              \
      "Tap 16 gray levels to start.\n16 bars from black to white should appear below, numbered 00–15.")                                                                                    \
    X(SETTINGS_DISPLAY_GRAY, "16 阶灰阶", "16 gray levels")                                                                                                                                \
    X(SETTINGS_DISPLAY_DITHER, "点阵灰阶对照", "Dither comparison")                                                                                                                        \
    X(SETTINGS_DISPLAY_DITHER_HINT, "黑白点阵对照：用黑白像素模拟灰度。",                                                                                                                  \
      "Dither comparison: black and white pixels simulate gray levels.")                                                                                                                   \
    X(SETTINGS_DISPLAY_RETEST_HINT, "可重复点击测试；NEXT 重测，PREV 返回。",                                                                                                              \
      "Tap to repeat. NEXT retests; PREV goes back.")                                                                                                                                      \
    X(WB_STATUS_QUERYING, "（状态查询中）", "(Checking)")                                                                                                                                  \
    X(WB_STATUS_FAILED, "（查询失败）", "(Check failed)")                                                                                                                                  \
    X(WB_STATUS_ONLINE, "（在线）", "(Online)")                                                                                                                                            \
    X(WB_STATUS_OFFLINE, "（离线）", "(Offline)")                                                                                                                                          \
    X(WB_STATUS_UNKNOWN, "（未知）", "(Unknown)")                                                                                                                                          \
    X(WB_AUTH_CHECKING, "正在检查 WorkBuddy 授权…", "Checking WorkBuddy authorization...")                                                                                                 \
    X(WB_SYNC_MESSAGES, "同步消息", "Sync messages")                                                                                                                                       \
    X(WB_REFRESHING, "刷新中", "Refreshing")                                                                                                                                               \
    X(WB_AUTH_SAVED_CHECKING, "设备授权已保存，正在确认电脑连接…",                                                                                                                         \
      "Authorization saved. Checking the computer connection...")                                                                                                                          \
    X(WB_CONNECTED, "电脑已连接，可以开始使用。", "Computer connected. Ready to use.")                                                                                                     \
    X(WB_BOUND_OFFLINE, "设备已绑定，电脑暂未连接。\n请在电脑打开对应账号的 WorkBuddy，连接后从菜单“同步消息”重试。",                                                                      \
      "Device linked; computer is offline.\nOpen WorkBuddy on your computer with the linked account, then choose Sync messages from the menu.")                                            \
    X(WB_BOUND_CONNECT_FAILED, "设备已绑定，暂时无法连接电脑：\n", "Device linked. Cannot connect to the computer:\n")                                                                     \
    X(WB_RELINK_HINT, "\n\n处理提示中的问题后，再点击右上角菜单“重新绑定”。",                                                                                                              \
      "\n\nResolve the issue, then choose Relink from the top-right menu.")                                                                                                                \
    X(WB_SYNC_RETRY_HINT, "\n\n无需重复扫码，可从菜单“同步消息”重试。",                                                                                                                    \
      "\n\nChoose Sync messages from the menu to retry. No need to scan again.")                                                                                                           \
    X(WB_QR_GENERATING, "正在生成新的授权二维码…", "Generating a new authorization code...")                                                                                               \
    X(WB_SCAN_FRIEND, "请朋友扫码，用自己的账号完成授权",                                                                                                                                  \
      "Ask your friend to scan and authorize with their own account.")                                                                                                                     \
    X(WB_SCAN_AUTHORIZE, "请用手机扫码登录并授权", "Scan with your phone to sign in and authorize.")                                                                                       \
    X(WB_AUTH_INCOMPLETE, "授权未完成，请刷新二维码重试", "Authorization incomplete. Refresh the code and retry.")                                                                         \
    X(WB_QR_EXPIRED, "二维码已过期，请点击刷新", "Code expired. Tap Refresh.")                                                                                                             \
    X(WB_AUTH_RECONNECTING, "网络暂时中断，正在重新查询授权…",                                                                                                                             \
      "Connection interrupted. Checking authorization again...")                                                                                                                           \
    X(WB_AUTHORIZE_PHONE, "请在手机上完成腾讯 WorkBuddy 授权",                                                                                                                             \
      "Complete Tencent WorkBuddy authorization on your phone.")                                                                                                                           \
    X(WB_WAIT_CLOSE, "正在等待上一次连接关闭…", "Waiting for the previous connection to close...")                                                                                         \
    X(WB_WAIT_MEMORY, "内存不足，正在等待资源释放…", "Not enough memory. Waiting for resources...")                                                                                        \
    X(WB_RELINK_PREPARING, "正在准备重新绑定…", "Preparing to relink...")                                                                                                                  \
    X(WB_LINK_CHECKING, "正在检查绑定，请稍候…", "Checking device link. Please wait...")                                                                                                   \
    X(WB_REPLY_INTERRUPTED, "助理指令已受理，但自动读取中断：\n",                                                                                                                          \
      "Request accepted, but reply retrieval was interrupted:\n")                                                                                                                          \
    X(WB_TASK_CONTINUES_HINT, "\n\n助理任务可能继续执行。可从菜单“同步消息”查看，请勿重复发送同一指令。",                                                                                  \
      "\n\nThe task may still be running. Choose Sync messages to check. Avoid sending the same request again.")                                                                           \
    X(WB_REPLY_TIMEOUT,                                                                                                                                                                    \
      "助理指令已受理，三分钟内暂未读到回复。助理任务仍可能继续执行，稍后可从菜单“同步消息”查看，请勿重复发送同一指令。",                                                                  \
      "Request accepted, but no reply received within three minutes. The task may still be running. Choose Sync messages later to check. Avoid sending the same request again.")           \
    X(WB_RECORDING_CANCELLED, "录音已取消", "Recording cancelled")                                                                                                                         \
    X(AUDIO_MODULE_INIT_FAILED, "音频模块初始化失败，请检查模块连接后重启设备",                                                                                                            \
      "Audio module initialization failed. Check the connection and restart the device.")                                                                                                  \
    X(AUDIO_MODULE_NOT_READY, "音频模块尚未就绪，请稍后重试", "Audio module is not ready. Try again shortly.")                                                                             \
    X(WB_RECORDING_TASK_BUSY, "录音任务暂忙，请稍后重试", "Recording is busy. Try again shortly.")                                                                                         \
    X(WB_SEND_UNCONFIRMED_HINT, "\n\n发送结果尚未确认，请先查看助理消息，避免重复发送同一指令。",                                                                                          \
      "\n\nDelivery is unconfirmed. Check assistant messages before sending the request again.")                                                                                           \
    X(WB_RECOGNITION_INCOMPLETE_HINT, "\n\n本次识别未完成，指令未发送到电脑。",                                                                                                            \
      "\n\nRecognition did not finish. The request was not sent to the computer.")                                                                                                         \
    X(WB_PREVIOUS_CLOSING, "上一轮连接正在关闭，请稍后再试", "The previous connection is closing. Try again shortly.")                                                                     \
    X(WB_CONTEXT_MEMORY, "请求上下文内存不足，请稍后再试", "Not enough memory for the request. Try again shortly.")                                                                        \
    X(WB_TASK_MEMORY, "语音或消息任务内存不足，请稍后再试",                                                                                                                                \
      "Not enough memory for voice or messages. Try again shortly.")                                                                                                                       \
    X(WB_HOLD_TO_SPEAK_HINT, "请持续按住，看到倾听波形后再说话（至少半秒）",                                                                                                               \
      "Keep holding. Speak after the listening waveform appears (at least half a second).")                                                                                                \
    X(WB_RECORDING_FINISH_BUSY, "录音收尾任务暂忙，请稍后重试", "Recording is finishing. Try again shortly.")                                                                              \
    X(WB_MINUTE_SUFFIX, " 分钟", " min")                                                                                                                                                   \
    X(WB_SECOND_SUFFIX, " 秒", " sec")                                                                                                                                                     \
    X(WB_CONFIRM_PHONE, "请在手机上确认绑定", "Confirm the device link on your phone.")                                                                                                    \
    X(WB_QR_VALIDITY_PREFIX, "手机扫码绑定助理\n二维码有效期 ",                                                                                                                            \
      "Scan with your phone to link the assistant\nCode valid for ")                                                                                                                       \
    X(WB_QR_FAILED, "二维码生成失败，请点击刷新重试。", "Cannot generate code. Tap Refresh to retry.")                                                                                     \
    X(COMMON_QR_DISPLAY_FAILED, "二维码暂时无法显示", "Cannot display the code")                                                                                                               \
    X(WB_RELINK_WAIT, "正在准备重新绑定，请稍候…", "Preparing to relink. Please wait...")                                                                                                  \
    X(WB_RECOGNIZING, "正在识别…", "Recognizing...")                                                                                                                                       \
    X(WB_SYNCING, "正在同步消息…", "Syncing messages...")                                                                                                                                  \
    X(WB_SENDING, "正在发送…", "Sending...")                                                                                                                                               \
    X(WB_PROCESSING, "助理正在处理…", "Assistant is working...")                                                                                                                           \
    X(WB_NO_MESSAGES, "暂无可同步的文本消息", "No text messages to sync")                                                                                                                  \
    X(WB_SYNCED, "消息已同步", "Messages synced")                                                                                                                                          \
    X(WB_LAYOUT_FAILED, "消息排版失败，请稍后重试", "Cannot lay out messages. Try again shortly.")                                                                                         \
    X(WB_RELINK, "重新绑定", "Relink")                                                                                                                                                     \
    X(WB_RELINK_TITLE, "重新绑定助理账号？", "Relink the assistant account?")                                                                                                              \
    X(WB_RELINK_WARNING, "新账号授权成功前，保留原绑定。已提交的任务可能继续执行。",                                                                                                       \
      "The current link is kept until the new account is authorized. Submitted tasks may continue running.")                                                                               \
    X(WB_RELINK_CANCEL, "暂不更换", "Keep current")                                                                                                                                        \
    X(WB_RELINK_CONTINUE, "继续绑定", "Continue")                                                                                                                                          \
    X(WB_SCAN_LINK, "请使用手机扫码绑定", "Scan with your phone to link the device.")                                                                                                      \
    X(WB_STOPPED_HINT, "本次录音或等待已停止。已提交的任务可能继续执行，可同步消息查看。",                                                                                                 \
      "Recording or waiting stopped. Submitted tasks may continue running. Sync messages to check.")                                                                                       \
    X(WB_STOPPED, "已停止录音或等待，可继续对话", "Recording or waiting stopped. You can continue chatting.")                                                                              \
    X(WB_WELCOME_READY, "已经准备好了，随时可以开始对话。", "Ready whenever you are. Start a conversation.")                                                                               \
    X(WB_WELCOME_TASK, "今天想处理些什么？我来帮你一起完成。", "What would you like to work on today?")                                                                                    \
    X(WB_WELCOME_IDEAS, "有什么想法或安排，都可以说给我听。", "Tell me about your ideas or plans.")                                                                                        \
    X(WB_HISTORY_MEMORY, "历史内存不足，请稍后重试", "Not enough memory for chat history. Try again shortly.")                                                                             \
    X(WB_ME_PREFIX, "我：", "Me: ")                                                                                                                                                        \
    X(WB_ASSISTANT_PREFIX, "助理：", "Assistant: ")                                                                                                                                        \
    X(AUDIO_SERVICE_START_FAILED, "音频服务启动失败，请稍后重试", "Audio service failed to start. Try again shortly.")                                                                     \
    X(WB_STORAGE_TASK_BUSY, "设备存储任务暂忙，请稍后重试", "Device storage task is busy. Try again shortly.")                                                                             \
    X(WB_STORAGE_BUSY, "设备存储暂忙，请稍后重试", "Device storage is busy. Try again shortly.")                                                                                           \
    X(WB_ENDPOINT_MISSING, "尚未配置 WorkBuddy 服务地址", "WorkBuddy service address is not configured.")                                                                                  \
    X(WB_NETWORK_SETTINGS_HINT, "网络未连接，请先在设置中连接网络", "No network. Connect in Settings first.")                                                                              \
    X(WB_CONNECTION_CREATE_FAILED, "无法创建网络连接，请稍后再试",                                                                                                                         \
      "Cannot create a network connection. Try again shortly.")                                                                                                                            \
    X(WB_SERVICE_TIMEOUT, "服务连接失败或请求超时，请稍后重试",                                                                                                                            \
      "Service connection failed or request timed out. Try again shortly.")                                                                                                                \
    X(WB_RESPONSE_TIMEOUT, "等待服务响应超时，请稍后重试", "Service response timed out. Try again shortly.")                                                                               \
    X(WB_RESPONSE_READ_FAILED, "服务响应读取失败，请稍后重试", "Cannot read service response. Try again shortly.")                                                                         \
    X(WB_RESPONSE_TOO_LONG, "服务响应过长，请稍后重试", "Service response is too long. Try again shortly.")                                                                                \
    X(WB_HTTP_ERROR_PREFIX, "服务暂时不可用（HTTP ", "Service unavailable (HTTP ")                                                                                                         \
    X(WB_RESPONSE_INVALID, "服务返回异常，请稍后重试", "Invalid service response. Try again shortly.")                                                                                     \
    X(WB_NO_REPLY, "服务没有返回回复，请稍后重试", "No reply from the service. Try again shortly.")                                                                                        \
    X(WB_VOICE_ENDPOINT_MISSING, "尚未配置实时语音服务地址", "Live voice service address is not configured.")                                                                              \
    X(WB_TOKEN_MISSING_SCAN, "设备授权凭证缺失，请重新扫码授权",                                                                                                                           \
      "Authorization credentials are missing. Scan again to authorize.")                                                                                                                   \
    X(WB_VOICE_ENDPOINT_INVALID, "实时语音服务地址格式无效", "Invalid live voice service address")                                                                                         \
    X(WB_RECORDING_BUFFER_MEMORY, "录音缓存内存不足，请稍后再试",                                                                                                                          \
      "Not enough recording buffer memory. Try again shortly.")                                                                                                                            \
    X(WB_TOKEN_NOT_SAVED, "设备尚未保存授权凭证", "No authorization credentials saved on the device")                                                                                      \
    X(WB_ONLINE_STATUS_INVALID, "服务没有返回有效的电脑在线状态",                                                                                                                          \
      "Service returned no valid computer connection status.")                                                                                                                             \
    X(WB_AUTH_STATUS_MISSING, "服务未返回设备授权状态", "Service returned no device authorization status.")                                                                                \
    X(WB_SCAN_CANCELLED, "扫码请求已取消", "Scan request cancelled")                                                                                                                       \
    X(WB_RELINK_UNSUPPORTED, "服务暂不支持重新绑定，请联系管理员更新服务",                                                                                                                 \
      "Relinking is unavailable. Ask the administrator to update the service.")                                                                                                            \
    X(WB_QR_RESPONSE_INVALID, "服务返回的扫码信息无效", "Service returned invalid scan information.")                                                                                      \
    X(WB_AUTH_SAVE_FAILED, "无法保存设备授权，请释放存储空间后重试",                                                                                                                       \
      "Cannot save device authorization. Free storage space and retry.")                                                                                                                   \
    X(WB_SCAN_SESSION_INVALID, "扫码会话无效，请刷新二维码", "Invalid scan session. Refresh the code.")                                                                                    \
    X(WB_AUTH_STATUS_INVALID, "服务返回的授权状态无效，请刷新二维码",                                                                                                                      \
      "Invalid authorization status. Refresh the code.")                                                                                                                                   \
    X(WB_TOKEN_SAVE_FAILED, "授权成功但设备凭证保存失败，请重新进入应用重试",                                                                                                              \
      "Authorized, but credentials could not be saved. Reopen the app and retry.")                                                                                                         \
    X(WB_ENTER_QUESTION, "请先输入问题", "Enter a question first.")                                                                                                                        \
    X(WB_QUESTION_INVALID, "问题过长或包含无效字符，请缩短后重试",                                                                                                                         \
      "Question is too long or contains invalid characters. Shorten it and retry.")                                                                                                        \
    X(WB_AUTHORIZE_FIRST, "请先扫码登录并授权 WorkBuddy", "Scan to sign in and authorize WorkBuddy first.")                                                                                \
    X(WB_TEXT_MEMORY, "内存不足，暂时无法发送文字", "Not enough memory to send text.")                                                                                                     \
    X(WB_MESSAGE_INVALID, "消息格式不正确，请更新服务后重试", "Invalid message format. Update the service and retry.")                                                                     \
    X(WB_REQUEST_ID_INVALID, "电脑受理编号无效，无法自动读取回复",                                                                                                                         \
      "Invalid computer request ID. Cannot retrieve replies automatically.")                                                                                                               \
    X(WB_TOKEN_MISSING, "设备授权凭证缺失，请重新授权", "Authorization credentials are missing. Authorize again.")                                                                         \
    X(WB_AUTO_REPLY_UNAVAILABLE, "自动回复接口尚不可用，请先更新Java服务；可点电脑消息手动查看",                                                                                           \
      "Automatic replies are unavailable. Update the Java service, or sync messages manually.")                                                                                            \
    X(WB_AUTO_REPLY_MISMATCH, "自动回复数据与本次受理编号不匹配，请稍后手动查看电脑消息",                                                                                                  \
      "Reply does not match this request. Sync messages manually later.")                                                                                                                  \
    X(WB_VOICE_RESPONSE_FORMAT, "实时语音响应格式异常", "Invalid live voice response format")                                                                                              \
    X(WB_VOICE_RESPONSE_INVALID, "实时语音响应无效", "Invalid live voice response")                                                                                                        \
    X(WB_VOICE_SESSION_MISMATCH, "实时语音会话编号不匹配", "Live voice session ID mismatch")                                                                                               \
    X(WB_VOICE_RECOGNITION_FAILED, "实时语音识别失败，请重新说话", "Live voice recognition failed. Speak again.")                                                                          \
    X(WB_VOICE_TEXT_INVALID, "实时识别文字为空、过长或顺序错误",                                                                                                                           \
      "Recognized text is empty, too long or out of order.")                                                                                                                               \
    X(WB_VOICE_VERSION, "实时语音协议版本不兼容，请更新Java服务",                                                                                                                          \
      "Incompatible live voice protocol. Update the Java service.")                                                                                                                        \
    X(WB_VOICE_BUFFER_FAILED, "实时录音缓冲申请失败", "Cannot allocate live recording buffer")                                                                                             \
    X(WB_VOICE_NETWORK_HINT, "网络未连接，请重新连接后说话", "No network. Reconnect before speaking.")                                                                                     \
    X(WB_VOICE_CONNECTION_CREATE, "无法创建实时语音连接", "Cannot create live voice connection")                                                                                           \
    X(WB_VOICE_TRANSFER_FAILED, "实时语音传输异常，请重新说话", "Live voice transfer failed. Speak again.")                                                                                \
    X(WB_VOICE_CONNECTION_FAILED, "实时语音连接失败，请检查Java版本、WebSocket代理和设备授权",                                                                                             \
      "Live voice connection failed. Check the Java service version, WebSocket proxy and device authorization.")                                                                           \
    X(WB_VOICE_EARLY_END, "识别提前结束，指令未发送", "Recognition ended early. Request not sent.")                                                                                        \
    X(WB_VOICE_DISCONNECTED, "语音连接中断，指令未发送，请重新说话",                                                                                                                       \
      "Voice disconnected. Request not sent. Speak again.")                                                                                                                                \
    X(WB_VOICE_READY_TIMEOUT, "等待语音服务就绪超时，请稍后重试",                                                                                                                          \
      "Voice service did not become ready in time. Try again shortly.")                                                                                                                    \
    X(WB_VOICE_FINAL_TIMEOUT, "等待最终识别结果超时，请重新说话", "Final recognition result timed out. Speak again.")                                                                      \
    X(WB_VOICE_OVERFLOW, "实时音频待发送缓冲已满，请检查网络后重试",                                                                                                                       \
      "Pending audio buffer is full. Check the network and retry.")                                                                                                                        \
    X(WB_VOICE_BUFFER_UNAVAILABLE, "实时录音缓冲不可用，请重新进入应用",                                                                                                                   \
      "Live recording buffer is unavailable. Reopen the app.")                                                                                                                             \
    X(WB_VOICE_PACKET_INVALID, "录音数据无效，请重新进入应用", "Recording data is invalid. Reopen the app.")                                                                               \
    X(WB_VOICE_SEND_FAILED, "实时音频发送失败，请重新说话", "Live audio send failed. Speak again.")                                                                                        \
    X(WB_AUDIO_CAPTURE_FAILED, "语音采集或编码失败，请重新说话", "Audio capture or encoding failed. Speak again.")                                                                         \
    X(WB_VOICE_TOO_SHORT, "录音不足半秒，请按住并说话更久",                                                                                                                                \
      "Recording is shorter than half a second. Hold and speak longer.")                                                                                                                   \
    X(WB_VOICE_INCOMPLETE, "录音发送字节数不匹配，请重新说话",                                                                                                                             \
      "Sent audio byte count does not match the recording. Speak again.")                                                                                                                  \
    X(WB_VOICE_FINISH_FAILED, "语音结束确认发送失败", "Cannot send end-of-voice confirmation")                                                                                             \
    X(WB_VOICE_CANCELLED, "本次语音已取消，指令未发送", "Voice cancelled. Request not sent.")                                                                                              \
    X(BOOK_BOOKMARK_LAYOUT_BUSY, "正文正在编排，请稍后添加书签", "Laying out text. Add the bookmark shortly.")                                                                             \
    X(BOOK_BOOKMARK_ADD_MEMORY, "内存不足，无法添加书签", "Not enough memory to add a bookmark")                                                                                           \
    X(BOOK_BOOKMARK_LOCATE_FAILED, "无法定位书签，请检查书籍是否发生变化",                                                                                                                 \
      "Cannot locate bookmark. Check whether the book has changed.")                                                                                                                       \
    X(ASSISTANT_AI_PREFIX, "AI：", "AI: ")                                                                                                                                                 \
    X(BOOK_BOOKMARK_IMAGE_SUFFIX, "（图片或章节页）", " (Image or chapter page)")                                                                                                          \
    X(BOOK_BOOKMARK_IMAGE, "图片或章节页", "Image or chapter page")                                                                                                                        \
    X(WIFI_DISABLED_RETRY, "Wi-Fi 已关闭，请打开 Wi-Fi 后重试", "Wi-Fi is off. Turn it on and try again.")                                                                                 \
    X(AUDIO_INIT_FAILED, "音频初始化失败", "Audio initialization failed")                                                                                                                  \
    X(SETTINGS_TEST_CAMERA_DETECTED, "已检测到", "Detected")                                                                                                                               \
    X(SETTINGS_TEST_CAMERA_NOT_DETECTED, "未检测到", "Not detected")                                                                                                                       \
    X(SETTINGS_TEST_CAMERA_SHOT, "拍照", "Capture")                                                                                                                                        \
    X(SETTINGS_TEST_CAMERA_RESULT, "拍照结果", "Camera result")                                                                                                                            \
    X(SETTINGS_TEST_CAPTURING, "拍照中…", "Capturing…")                                                                                                                                    \
    X(SETTINGS_TEST_DETECTING, "检测中…", "Detecting…")                                                                                                                                    \
    X(SETTINGS_TEST_TASK_CREATE_FAIL, "任务创建失败", "Task creation failed")                                                                                                              \
    X(SETTINGS_TEST_CELL_EXT, "4G·外置", "4G·External")                                                                                                                                    \
    X(SETTINGS_TEST_CELL_INT, "4G·内置", "4G·Internal")                                                                                                                                    \
    X(SETTINGS_TEST_SCANNING, "扫描中…", "Scanning…")                                                                                                                                      \
    X(SETTINGS_TEST_WIFI_CLOSE, "关闭", "Close")                                                                                                                                           \
    X(SETTINGS_TEST_WIFI_RECONNECT, "重连", "Reconnect")                                                                                                                                   \
    X(REGISTERING_NETWORK, "等待网络...", "Waiting for network...")                                                                                                                        \
    X(SETTINGS_NET_NOT_4G, "当前不在 4G 模式，无法切换", "Not in 4G mode, cannot switch")                                                                                                  \
    X(SETTINGS_NET_NO_4G, "未检测到 4G 模块", "No 4G module")                                                                                                                              \
    X(SETTINGS_NET_SIM_EXT, "外置卡", "External SIM")                                                                                                                                      \
    X(SETTINGS_NET_SIM_INT, "内置卡", "Internal SIM")                                                                                                                                      \
    X(SETTINGS_NET_SIM_TASK_FAIL, "无法启动 SIM 切换任务", "Cannot start SIM switch task")                                                                                                 \
    X(SETTINGS_NET_SIM_TITLE, "SIM 卡", "SIM")                                                                                                                                             \
    X(SETTINGS_NET_SWITCHED_FMT, "已切换到%s", "Switched to %s")                                                                                                                           \
    X(SETTINGS_NET_SWITCH_SIM_FMT, "正在切换到%s…", "Switching to %s…")                                                                                                                    \
    X(SETTINGS_TEST_CELL_CANCELLED, "测试已取消", "Test cancelled")                                                                                                                        \
    X(SETTINGS_TEST_CELL_CFUN0_FAIL, "无法关闭蜂窝网络", "Could not turn off 4G")                                                                                                          \
    X(SETTINGS_TEST_CELL_CFUN1_FAIL, "无法恢复蜂窝网络", "Could not restore 4G")                                                                                                           \
    X(SETTINGS_TEST_CELL_LOSS_FMT, "丢包 %d/%d", "Loss %d/%d")                                                                                                                             \
    X(SETTINGS_TEST_CELL_MODEM_NOT_READY, "模组未就绪", "Modem not ready")                                                                                                                 \
    X(SETTINGS_TEST_CELL_MODEM_NO_RESP, "模组无响应", "Modem no response")                                                                                                                 \
    X(SETTINGS_TEST_CELL_NEED_4G, "需切到4G模式", "Switch to 4G mode")                                                                                                                     \
    X(SETTINGS_TEST_CELL_NO_RESOURCE, "资源不足", "Out of resources")                                                                                                                      \
    X(SETTINGS_TEST_CELL_NO_SIM, "未检测到SIM卡", "No SIM detected")                                                                                                                       \
    X(SETTINGS_TEST_CELL_PING_CMD_FAIL, "PING命令失败", "PING command failed")                                                                                                             \
    X(SETTINGS_TEST_CELL_PING_FAIL, "PING失败", "PING failed")                                                                                                                             \
    X(SETTINGS_TEST_CELL_PING_OK, "PING成功", "PING OK")                                                                                                                                   \
    X(SETTINGS_TEST_CELL_PING_WAIT_TIMEOUT, "PING等待超时", "PING wait timeout")                                                                                                           \
    X(SETTINGS_TEST_CELL_REG_REJECT, "网络注册被拒绝", "Registration rejected")                                                                                                            \
    X(SETTINGS_TEST_CELL_SEARCH_TIMEOUT, "搜网超时", "Network search timeout")                                                                                                             \
    X(SETTINGS_TEST_CELL_SIM_SWITCH_FAIL, "切换SIM失败", "SIM switch failed")                                                                                                              \
    X(SETTINGS_TEST_CELL_SLOT_FAIL, "SIM槽位未生效", "SIM slot not applied")                                                                                                               \
    X(SETTINGS_TEST_CELL_TESTING, "测试中…", "Testing…")                                                                                                                                   \
    X(SETTINGS_TEST_CELL_TEST_FAIL, "测试失败", "Test failed")                                                                                                                             \
    X(SETTINGS_TEST_CELL_WAIT_RESOURCE, "等待资源…", "Waiting for resources…")                                                                                                             \
    X(SETTINGS_TEST_SIGNAL_BOARD_UNSUP, "板型不支持", "Board unsupported")                                                                                                                 \
    X(SETTINGS_TEST_SIGNAL_CELL_CSQ_FMT, "4G CSQ %2d", "4G CSQ %2d")                                                                                                                       \
    X(SETTINGS_TEST_SIGNAL_CELL_CSQ_UNKNOWN, "4G CSQ 未知", "4G CSQ unknown")                                                                                                              \
    X(SETTINGS_TEST_SIGNAL_CELL_UNAVAIL, "4G 不可用", "4G unavailable")                                                                                                                    \
    X(SETTINGS_TEST_SIGNAL_ICCID_TITLE, "ICCID：", "ICCID:")                                                                                                                               \
    X(SETTINGS_TEST_SIGNAL_ICCID_UNKNOWN, "--", "--")                                                                                                                                      \
    X(SETTINGS_TEST_SIGNAL_READING, "读取中…", "Reading…")                                                                                                                                 \
    X(SETTINGS_TEST_SIGNAL_TITLE, "网络信号", "Signal")                                                                                                                                    \
    X(SETTINGS_TEST_SIGNAL_WIFI_DISCONNECTED, "WiFi 未连接", "Wi-Fi disconnected")                                                                                                         \
    X(SETTINGS_TEST_SIGNAL_WIFI_READ_FAIL, "WiFi 读取失败", "Wi-Fi read failed")                                                                                                           \
    X(SETTINGS_TEST_SIGNAL_WIFI_RSSI_FMT, "WiFi %d dBm", "Wi-Fi %d dBm")                                                                                                                   \
    X(SWITCH_TO_4G_NETWORK, "切换到 4G...", "Switching to 4G...")                                                                                                                          \
    X(SWITCH_TO_WIFI_NETWORK, "切换到 Wi-Fi...", "Switching to Wi-Fi...")                                                                                                                  \
    X(SETTINGS_TAB_LOG, "日志", "Logs")                                                                                                                                                    \
    X(SETTINGS_LOG_ON, "开启", "On")                                                                                                                                                       \
    X(SETTINGS_LOG_OFF, "关闭", "Off")                                                                                                                                                     \
    X(SETTINGS_LOG_CLEAR, "清除日志", "Clear logs")                                                                                                                                        \
    X(SETTINGS_LOG_CLEAR_CONFIRM, "确认清除所有本地日志？", "Clear all local logs?")                                                                                                        \
    X(SETTINGS_LOG_CLEARING, "正在清理…", "Clearing…")                                                                                                                                     \
    X(SETTINGS_LOG_CLEAR_OK, "日志已清除", "Logs cleared")                                                                                                                                 \
    X(SETTINGS_LOG_CLEAR_FAIL, "清理失败，请检查SD卡或稍后重试", "Clear failed. Check SD card or try again.")                                                                              \
    X(SETTINGS_LOG_UPLOAD, "上传日志", "Upload logs")                                                                                                                                      \
    X(SETTINGS_LOG_CONNECTING_NET, "正在连接网络", "Connecting to network")                                                                                                                \
    X(SETTINGS_LOG_UPLOAD_COUNT_FMT, "已完成 %u，待上传 %u", "Completed %u, remaining %u")                                                                                                 \
    X(SETTINGS_LOG_UPLOADING, "正在上传日志", "Uploading logs")                                                                                                                            \
    X(SETTINGS_LOG_UPLOAD_OK, "日志上传成功", "Logs uploaded")                                                                                                                             \
    X(SETTINGS_LOG_UPLOAD_FAIL, "日志上传失败，请重试", "Upload failed. Please retry")                                                                                                     \
    X(SETTINGS_LOG_UPLOAD_NO_FILE, "没有可上传的日志", "No logs to upload")                                                                                                                \
    X(SETTINGS_LOG_CANCELLING, "正在取消，请稍候", "Cancelling, please wait")                                                                                                              \
    X(SETTINGS_LOG_PREPARING, "正在准备日志", "Preparing logs")                                                                                                                            \
    X(SETTINGS_LOG_SD_UNAVAILABLE, "SD卡不可用，请关闭虚拟U盘后重试", "SD unavailable. Disable USB disk and retry")                                                                        \
    X(SETTINGS_LOG_NO_MEMORY, "内存不足，请稍后重试", "Not enough memory. Please retry later")                                                                                             \
    X(HOME_APP_TASK, "每日清单", "Tasks")                                                                                                                                                  \
    X(HOME_APP_BOOK, "阅读", "Books")                                                                                                                                                      \
    X(HOME_APP_WALLPAPER, "壁纸", "Walls")                                                                                                                                                 \
    X(HOME_APP_CLOUD, "传输", "Transfer")                                                                                                                                                  \
    X(HOME_APP_SETTINGS, "设置", "Settings")                                                                                                                                               \
    X(HOME_APP_PHONE, "电话", "Phone")                                                                                                                                                     \
    X(HOME_APP_FILES, "文件管理", "Files")                                                                                                                                                 \
    X(PHONE_END_CALL, "结束", "End") \
    X(PHONE_COLLAPSE_KEYPAD, "收起键盘", "Hide keypad") \
    X(HOME_APP_SMS, "短信", "SMS")                                                                                                                                                         \
    X(SMS_ME, "我", "Me") \
    X(SMS_SENT_STORE_FAILED, "已发送，但记录保存失败，请检查 SD 卡", "Sent, but history could not be saved. Check the SD card.") \
    X(SMS_FILTER_UNREAD, "未读", "Unread")                                                                                                                                                 \
    X(SMS_FILTER_READ, "已读", "Read")                                                                                                                                                     \
    X(SMS_SEARCH_HINT, "搜索姓名、号码或短信", "Search messages")                                                                                                               \
    X(SMS_SEARCH_TITLE, "搜索短信", "Search SMS")                                                                                                                                          \
    X(SMS_SEARCH_MATCHES, "%u 条匹配会话", "%u matching conversations")                                                                                                                    \
    X(SMS_NEW, "新建短信", "New SMS")                                                                                                                                                      \
    X(SMS_RECIPIENT, "收件人：", "To：")                                                                                                                                                       \
    X(SMS_RECIPIENT_HINT, "姓名或号码", "Name or number")                                                                                                             \
    X(SMS_INPUT_HINT, "输入短信", "Enter SMS")                                                                                                                                             \
    X(SMS_EMPTY, "暂无短信", "No messages yet")                                                                                                                                            \
    X(SMS_SEARCH_EMPTY, "未找到匹配的短信", "No matching messages.")                                                                                                                       \
    X(SMS_DELETE_TITLE, "删除短信会话?", "Delete SMS conversation?")                                                                                                                       \
    X(SMS_SENDING, "正在发送…", "Sending…")                                                                                                                                                \
    X(SMS_SEND_OK, "已发送", "Sent")                                                                                                                                                       \
    X(SMS_SEND_FAILED, "发送失败", "Send failed")                                                                                                                                          \
    X(SMS_NEED_4G, "Wi-Fi 模式无法发送短信\n请到设置中切换到 4G", "SMS needs 4G.\nSwitch to 4G in Settings.")                                                                             \
    X(SMS_CELLULAR_OFF, "4G 已关闭，无法发送短信", "4G is off. Cannot send SMS.")                                                                                                          \
    X(SMS_TOO_LONG, "短信过长，已截断发送", "Message truncated for SMS length")                                                                                                            \
    X(SMS_CONTENT_EMPTY, "请输入短信内容", "Enter a message")                                                                                                                              \
    X(PHONE_PREPARING, "正在检查网络…", "Checking network…")                                                                                                                               \
    X(PHONE_DIALING, "正在呼叫…", "Calling…")                                                                                                                                              \
    X(PHONE_ALERTING, "对方振铃中…", "Ringing…")                                                                                                                                           \
    X(PHONE_ENDING, "正在挂断…", "Ending…")                                                                                                                                                \
    X(PHONE_ENDED, "通话已结束", "Call ended")                                                                                                                                             \
    X(PHONE_REMOTE_ENDED, "对方已挂断", "Call ended by the other party")                                                                                                                   \
    X(PHONE_NEED_4G, "Wi-Fi 模式无法拨打电话\n请到设置中切换到 4G", "Calls need 4G.\nSwitch to 4G in Settings.")                                                                         \
    X(PHONE_INTERNAL_SIM, "内置卡无法拨打电话\n请到设置中切换到外置卡", "The built-in SIM can't make calls.\nSwitch to the external SIM.")                                               \
    X(PHONE_SIM_NOT_READY, "SIM 卡未就绪，请检查外置卡", "SIM not ready. Check the external SIM.")                                                                                        \
    X(PHONE_MODEM_BUSY, "4G 模块忙，请稍后重试", "4G module busy. Try again later.")                                                                                                       \
    X(PHONE_DIAL_FAILED, "拨号失败", "Call failed")                                                                                                                                        \
    X(PHONE_BUSY, "对方忙", "Line busy")                                                                                                                                                   \
    X(PHONE_NETWORK_LOST, "网络中断，通话已结束", "Network lost. Call ended.")                                                                                                             \
    X(PHONE_START_FAILED, "系统忙，请稍后重试", "System busy. Try again later.")                                                                                                           \
    X(PHONE_NO_VOLTE, "VoLTE 未注册，无法通话\n请确认 SIM 卡已开通 VoLTE", "VoLTE not registered.\nCheck that the SIM supports VoLTE.")                                                   \
    X(PHONE_AUDIO_ROUTE_FAILED, "音频切换失败，未拨号", "Audio switch failed; no call placed") \
    X(PHONE_AUDIO_ERROR_FMT, "音频切换失败：%s（%d），未拨号", "Audio switch failed: %s (%d). No call placed.") \
    X(PHONE_AUDIO_NOT_READY, "设备未就绪", "device not ready") \
    X(PHONE_AUDIO_UNSUPPORTED, "设备不支持通话音频", "call audio unsupported") \
    X(PHONE_AUDIO_TIMEOUT, "通信超时，请重试", "communication timed out; retry") \
    X(PHONE_AUDIO_IO, "通信异常，请重试", "communication error; retry") \
    X(PHONE_TAB_CALLS, "通话", "Calls")                                                                                                                                                    \
    X(PHONE_TAB_CONTACTS, "通讯录", "Contacts")                                                                                                                                            \
    X(PHONE_TAB_DIALPAD, "拨号键盘", "Keypad")                                                                                                                                             \
    X(PHONE_FILTER_MISSED, "未接", "Missed")                                                                                                                                               \
    X(PHONE_DIR_OUT, "已拨", "Outgoing")                                                                                                                                                   \
    X(PHONE_DIR_IN, "已接", "Incoming")                                                                                                                                                    \
    X(PHONE_CONTACTS_EMPTY, "暂无联系人\n点击右上角 + 新增", "No contacts.\nTap + to add one.")                                                                                            \
    X(PHONE_CONTACTS_SEARCH_HINT, "搜索姓名或号码", "Search name or number")                                                                                                               \
    X(PHONE_CONTACTS_SEARCH_EMPTY, "未找到匹配的联系人", "No matching contacts.")                                                                                                          \
    X(PHONE_ADD_TITLE, "新增联系人", "New contact")                                                                                                                                        \
    X(PHONE_NAME, "姓名", "Name")                                                                                                                                                          \
    X(PHONE_NUMBER, "手机号码", "Phone number")                                                                                                                                            \
    X(PHONE_NAME_HINT, "请输入姓名", "Enter a name")                                                                                                                                       \
    X(PHONE_NUMBER_HINT, "请输入手机号码", "Enter a phone number")                                                                                                                         \
    X(PHONE_NUMBER_INVALID, "请输入正确的号码", "Enter a valid number")                                                                                                                    \
    X(PHONE_CONTACT_EXISTS, "该号码已在通讯录中", "This number is already saved")                                                                                                          \
    X(PHONE_CONTACT_FULL, "通讯录已满", "Contacts are full")                                                                                                                               \
    X(PHONE_EDIT_TITLE, "修改联系人", "Edit contact")                                                                                                                                      \
    X(PHONE_CONTACT_NOT_FOUND, "联系人不存在", "Contact not found")                                                                                                                        \
    X(PHONE_CALLS_EMPTY, "暂无通话记录", "No calls yet")                                                                                                                                   \
    X(PHONE_INCOMING_TITLE, "来电", "Incoming call") \
    X(PHONE_ANSWER, "接听", "Answer") \
    X(PHONE_REJECT, "拒接", "Decline") \
    X(PHONE_UNKNOWN_NUMBER, "未知号码", "Unknown number") \
    X(PHONE_ANSWERING, "正在接听…", "Answering…") \
    X(PHONE_REJECTED, "已拒接", "Call declined") \
    X(PHONE_MISSED, "未接来电", "Missed call") \
    X(PHONE_ANSWER_FAILED, "接听失败", "Couldn't answer the call") \
    X(SETTINGS_TAB_INCOMING, "来电与通知", "Calls & notifications") \
    X(SETTINGS_INCOMING_ALERT, "来电提醒", "Incoming call alerts") \
    X(SETTINGS_INCOMING_RINGTONE, "来电铃声", "Ringtone") \
    X(SETTINGS_INCOMING_VIBRATION, "来电震动", "Incoming vibration") \
    X(SETTINGS_INCOMING_AVAILABLE, "可用铃声", "Available ringtones") \
    X(SETTINGS_INCOMING_NONE, "无", "None") \
    X(SETTINGS_INCOMING_KEY_REJECT, "拒接后保持唤醒", "Stay awake after rejecting") \
    X(SETTINGS_KEYS_REJECT_CALL, "拒接来电", "Decline incoming call") \
    X(SETTINGS_KEYS_HELP_REJECT_CALL, "振铃时拒接来电。来电设置中的「拒接后保持唤醒」默认开启；关闭后拒接并进入待机。其他状态执行同键的全局功能。", "Decline a ringing call. Stay awake after rejecting is enabled by default in Incoming call settings; turn it off to enter standby after rejecting. Outside ringing, use the same key's global action.") \
    X(HOME_DATE_PLACEHOLDER, "--月--日", "--/--")                                                                                                                                          \
    X(HOME_DATE_FMT, "%02d月%02d日", "%02d/%02d")                                                                                                                                          \
    X(HOME_DATE_SLASH_PLACEHOLDER, "----.-.--", "----.-.--")                                                                                                                               \
    X(HOME_DATE_SLASH_FMT, "%d.%d.%d", "%d.%d.%d")                                                                                                                                         \
    X(HOME_WDAY_SUN, "周日", "Sun")                                                                                                                                                        \
    X(HOME_WDAY_MON, "周一", "Mon")                                                                                                                                                        \
    X(HOME_WDAY_TUE, "周二", "Tue")                                                                                                                                                        \
    X(HOME_WDAY_WED, "周三", "Wed")                                                                                                                                                        \
    X(HOME_WDAY_THU, "周四", "Thu")                                                                                                                                                        \
    X(HOME_WDAY_FRI, "周五", "Fri")                                                                                                                                                        \
    X(HOME_WDAY_SAT, "周六", "Sat")                                                                                                                                                        \
    X(BATTERY_NEED_CHARGE, "电量不足，请充电", "Low battery, please charge")                                                                                                               \
    X(BATTERY_SHUTTING_DOWN, "当前电量过低，即将关机", "Battery critically low. Shutting down.")                                                                                           \
    X(BATTERY_LOW_VOLTAGE_SHUTTING_DOWN, "当前电池电压过低，即将关机",                                                                                                                     \
      "Battery voltage critically low. Shutting down.")                                                                                                                                    \
    X(COMMON_UNKNOWN, "未知", "Unknown")                                                                                                                                                   \
    X(COMMON_CHECKING, "正在检查", "Checking")                                                                                                                                             \
    X(COMMON_COMPLETED, "已完成", "Completed")                                                                                                                                             \
    X(COMMON_PENDING, "未完成", "Pending")                                                                                                                                                 \
    X(POWERED_OFF, "已关机", "Powered off")                                                                                                                                                \
    X(SETTINGS_TAB_NETWORK, "网络", "Network")                                                                                                                                             \
    X(SETTINGS_TAB_THEME, "主题", "Theme")                                                                                                                                                 \
    X(SETTINGS_TAB_LANGUAGE, "语言", "Language")                                                                                                                                           \
    X(SETTINGS_TAB_HAPTIC, "震动", "Haptic")                                                                                                                                               \
    X(SETTINGS_SMS_VIBRATION, "短信震动", "SMS vibration")                                                                                                                                 \
    X(SETTINGS_CHARGING_CURRENT, "充电电流", "Charge current")                                                                                                                             \
    X(SETTINGS_CHARGING_FAILED, "设置失败，请重试", "Could not apply setting. Try again.")                                                                                                 \
    X(SETTINGS_TAB_POWER, "电源", "Power")                                                                                                                                                 \
    X(SETTINGS_SCREEN_BLACK_DEPTH_TITLE, "黑色深度", "Black depth")                                                                                                                        \
    X(SETTINGS_SCREEN_BLACK_DEPTH_DEFAULT, "默认", "Default")                                                                                                                              \
    X(SETTINGS_SCREEN_BLACK_DEPTH_MEDIUM, "中", "Medium")                                                                                                                                  \
    X(SETTINGS_SCREEN_BLACK_DEPTH_STRONG, "强", "Strong")                                                                                                                                  \
    X(SETTINGS_SCREEN_BLACK_DEPTH_HINT, "提高黑色深度可能影响屏幕寿命，并增加底色变化风险，建议优先使用默认档。",                                                                           \
      "Increasing black depth may affect display lifespan and cause background discoloration. Default is recommended.")                                                                   \
    X(SETTINGS_VCOM_UNKNOWN, "未知", "Unknown")                                                                                                                                            \
    X(SETTINGS_VCOM_WRITE_OK, "VCOM 写入成功", "VCOM saved")                                                                                                                               \
    X(SETTINGS_VCOM_READ_OK, "VCOM 读取成功", "VCOM read successfully")                                                                                                                    \
    X(SETTINGS_VCOM_WRITE_FAILED, "VCOM 写入失败，请检查蓝牙芯片", "VCOM write failed; check the Bluetooth chip")                                                                          \
    X(SETTINGS_VCOM_READ_FAILED, "VCOM 读取失败，请检查蓝牙芯片", "VCOM read failed; check the Bluetooth chip")                                                                            \
    X(SETTINGS_VCOM_INVALID, "值异常：VCOM 绝对值须为 1.0～3.0V，步进 10mv",                                                                                                               \
      "Abnormal value: VCOM magnitude must be 1.0–3.0V, in 10mv steps")                                                                                                                    \
    X(SETTINGS_TEST_VCOM_QUERY, "查询", "Query")                                                                                                                                           \
    X(SETTINGS_TEST_BT_VERSION, "VERSION", "VERSION")                                                                                                                                      \
    X(SETTINGS_TEST_SD_CAP_FMT, "已用 %.1fGB / 总计 %.1fGB", "Used %.1fGB / Total %.1fGB")                                                                                                 \
    X(SETTINGS_TEST_POWER_OFF, "关机", "Power off")                                                                                                                                        \
    X(SETTINGS_TEST_MARGIN, "UI调节", "UI adjustment")                                                                                                                                     \
    X(SETTINGS_SCREEN_MARGIN_TITLE, "UI 偏移（-20~20px）：即时生效并保存。",                                                                                                               \
      "UI offset (-20~20px): Applied and saved immediately.")                                                                                                                              \
    X(SETTINGS_SCREEN_MARGIN_SET_OK, "设置成功", "Settings saved")                                                                                                                         \
    X(SETTINGS_SCREEN_MARGIN_RESET_OK, "恢复成功", "Defaults restored")                                                                                                                    \
    X(COMMON_SAVE_FAILED, "保存失败，请重试", "Could not save. Try again.")                                                                                                \
    X(SETTINGS_SCREEN_MARGIN_SET_DEFAULT, "设为默认", "Set as default")                                                                                                                    \
    X(SETTINGS_SCREEN_MARGIN_RESET, "恢复默认", "Restore defaults")                                                                                                                        \
    X(SETTINGS_SCREEN_MARGIN_VALUE_FMT, "当前值：%d", "Current value: %d")                                                                                                                 \
    X(SETTINGS_SCREEN_MARGIN_TOP, "上移", "Up")                                                                                                                                            \
    X(SETTINGS_SCREEN_MARGIN_BOTTOM, "下移", "Down")                                                                                                                                       \
    X(SETTINGS_SCREEN_MARGIN_LEFT, "左移", "Left")                                                                                                                                         \
    X(SETTINGS_SCREEN_MARGIN_RIGHT, "右移", "Right")                                                                                                                                       \
    X(SETTINGS_SCREEN_FULL_REFRESH_COUNT, "全刷间隔", "Full refresh interval")                                                                                                                  \
    X(SETTINGS_SCREEN_FULL_REFRESH_HINT, "每隔指定次数刷新触发一次全刷", "Trigger a full refresh after the selected number of refreshes.")                                                                \
    X(SETTINGS_SCREEN_PAGE_EFFECT, "翻页效果", "Page transition")                                                                                                                          \
    X(SETTINGS_SCREEN_PAGE_WIPE, "推白翻页", "White wipe")                                                                                                                                 \
    X(SETTINGS_SCREEN_PAGE_DIRECT, "直接刷新", "Direct refresh")                                                                                                                           \
    X(SETTINGS_SCREEN_REFRESH_TITLE, "刷新模式", "Refresh mode")                                                                                                                           \
    X(SETTINGS_SCREEN_REFRESH_CLEAR, "清晰", "Clear")                                                                                                                                      \
    X(SETTINGS_SCREEN_REFRESH_CLEAR_HINT, "细节更清晰，残影更少。", "Sharper detail, less ghosting.")                                                                                      \
    X(SETTINGS_SCREEN_REFRESH_BALANCED_HINT, "兼顾画质与速度，可能加重残影。",                                                                                                             \
      "Balanced quality and speed; may increase ghosting.")                                                                                                                                \
    X(SETTINGS_SCREEN_REFRESH_BALANCED, "均衡", "Balanced")                                                                                                                                \
    X(SETTINGS_SCREEN_REFRESH_FAST, "快速", "Fast")                                                                                                                                        \
    X(SETTINGS_SCREEN_REFRESH_FAST_HINT, "保留灰阶，响应更快；可能加重残影。",                                                                                                             \
      "Faster response with grayscale retained; may increase ghosting.")                                                                                                                   \
    X(SETTINGS_TAB_FRONTLIGHT, "前光", "Frontlight")                                                                                                                                           \
    X(SETTINGS_TAB_CONVERSATION, "对话", "Chat")                                                                                                                                           \
    X(SETTINGS_TAB_BLUETOOTH, "蓝牙", "Bluetooth")                                                                                                                                         \
    X(SETTINGS_PAGER, "翻页器", "Page turner")                                                                                                                                             \
    X(PAGER_SCANNING_SHORT, "正在扫描附近设备…", "Scanning nearby devices…")                                                                                                               \
    X(PAGER_SAVING, "正在保存…", "Saving…")                                                                                                                                                \
    X(PAGER_AUTO, "自动连接翻页器", "Auto-connect page turner")                                                                                                                            \
    X(PAGER_AUTO_HINT, "自动寻找附近翻页器，未找到时自动关闭",                                                                                                       \
      "Find nearby page turners automatically. Turns off if none is found.")                                                                                   \
    X(PAGER_AUTO_TIMEOUT, "无可用连接，自动连接已关闭。", "No available connection. Auto-connect is off.")                                                                                 \
    X(PAGER_CURRENT, "当前连接", "Current connection")                                                                                                                                     \
    X(PAGER_NEARBY, "附近可用", "Nearby")                                                                                                                                                  \
    X(PAGER_AWAY, "不在附近", "Not nearby")                                                                                                                                                \
    X(PAGER_CONNECTED_TAG, "已连接", "Connected")                                                                                                                                          \
    X(PAGER_CONNECTING_TAG, "连接中", "Connecting")                                                                                                                                        \
    X(PAGER_FAILED_TAG, "连接失败", "Failed")                                                                                                                                              \
    X(PAGER_NOT_NEARBY, "设备不在附近，请重新打开设备管理", "Device not nearby. Reopen Devices to scan again.")                                                                                         \
    X(PAGER_SAVED_FMT, "已保存设备（%d）", "Saved devices (%d)")                                                                                                                           \
    X(PAGER_UNSAVED_FMT, "附近未保存（%d）", "Nearby, not saved (%d)")                                                                                                                     \
    X(PAGER_NO_UNSAVED, "附近没有未保存的翻页器", "No new page turners nearby")                                                                                                            \
    X(PAGER_LEARNING_FMT, "正在设置：%s", "Setting up: %s")                                                                                                                                \
    X(SETTINGS_PAGER_MANAGE, "设备管理", "Devices")                                                                                                                                        \
    X(SETTINGS_PAGER_SUPPORT, "设备支持", "Supported devices")                                                                                                                             \
    X(SETTINGS_PAGER_CUSTOMIZE, "按键自定义", "Button mapping")                                                                                                                            \
    X(SETTINGS_PAGER_NO_SAVED, "尚无已保存设备，点击附近翻页器连接后将自动保存。",                                                                                                         \
      "No saved devices. Connect a nearby page turner to save it.")                                                                                                                        \
    X(SETTINGS_PAGER_CONNECT, "连接", "Connect")                                                                                                                                           \
    X(SETTINGS_PAGER_FORGET, "忘记设备", "Forget device")                                                                                                                                  \
    X(SETTINGS_PAGER_FORGET_HINT, "忘记后将清除该设备的配对信息和按键设置。",                                                                                                              \
      "Forgetting this device removes its pairing information and button mappings.")                                                                                                       \
    X(SETTINGS_PAGER_PREVIOUS, "上一页", "Previous page")                                                                                                                                  \
    X(SETTINGS_PAGER_NEXT, "下一页", "Next page")                                                                                                                                          \
    X(SETTINGS_PAGER_NEED_CONNECTION, "请先在设备管理中连接翻页器", "Connect a page turner in Devices first.")                                                                             \
    X(SETTINGS_PAGER_BINDING, "%s%s按键 %c", "%s%sButton %c")                                                                                                                              \
    X(SETTINGS_PAGER_UNSET, "未设置", "Not set")                                                                                                                                           \
    X(SETTINGS_PAGER_PAGE_HINT, "默认 A 上一页、B 下一页\n无需学习即可使用。",                                                                                                             \
      "Defaults: A previous, B next.\nLearning is optional.")                                                                                                                              \
    X(SETTINGS_PAGER_PRESS, "请短按一次目标按键", "Tap the button you want to use.")                                                                                                       \
    X(SETTINGS_PAGER_RELEARN, "重新学习", "Learn again")                                                                                                                                   \
    X(SETTINGS_PAGER_CLEAR, "清除绑定", "Clear mapping")                                                                                                                                   \
    X(SETTINGS_PAGER_CLEAR_CONFIRM_FMT, "确认清除「%s」的按键绑定？", "Clear the button mapping for “%s”?")                                                                               \
    X(SETTINGS_PAGER_SAVE, "保存", "Save")                                                                                                                                                 \
    X(SETTINGS_PAGER_SAVE_ERROR, "操作失败，请重试", "Operation failed. Try again.")                                                                                                       \
    X(SETTINGS_PAGER_LEARNED, "已识别：按键 %c\n用于：%s%s", "Detected: button %c\nAction: %s%s")                                                                                          \
    X(SETTINGS_PAGER_REPLACE_HINT, "\n此按键原有的翻页绑定将被替换。",                                                                                                                     \
      "\nThis replaces the other page-turn mapping for this button.")                                                                                                                      \
    X(SETTINGS_PAGER_TIMEOUT, "未识别到按键，请重新学习", "No button detected. Try learning again.")                                                                                       \
    X(SETTINGS_PAGER_DISCONNECT, "断开连接", "Disconnect")                                                                                                                                 \
    X(SETTINGS_PAGER_STARTING, "正在启用蓝牙…", "Starting Bluetooth…")                                                                                                                     \
    X(SETTINGS_PAGER_EMPTY, "未找到翻页器，请开启后重新扫描", "No page turner found. Turn it on and scan again.")                                                                          \
    X(SETTINGS_TAB_DATETIME, "日期与时间", "Date & Time")                                                                                                                                  \
    X(SETTINGS_DATETIME_AUTO_TIME, "自动校准时间", "Automatic date & time")                                                                                                                \
    X(SETTINGS_DATETIME_AUTO_TIME_HINT, "设备可通过网络自动校准日期与时间", "The device can set the date and time automatically over the network")                                         \
    X(SETTINGS_DATETIME_SYNC_NOW, "立即校准时间", "Sync time now")                                                                                                                         \
    X(SETTINGS_DATETIME_MANUAL_TIME, "设置日期与时间", "Set date & time")                                                                                                                  \
    X(SETTINGS_DATETIME_MANUAL_DISABLED, "关闭自动校准后可设置", "Turn off automatic sync to set manually")                                                                                 \
    X(SETTINGS_DATETIME_CURRENT_TZ, "时区", "Time zone")                                                                                                                                   \
    X(SETTINGS_DATETIME_MANUAL_TZ, "设置时区", "Set time zone")                                                                                                                            \
    X(SETTINGS_DATETIME_SYNC_TIME_OK, "校准时间成功", "Time calibrated")                                                                                                                    \
    X(SETTINGS_DATETIME_SYNC_FAIL, "校准失败，请稍后重试", "Sync failed. Try again later")                                                                                                  \
    X(SETTINGS_DATETIME_SET_RTC_WARN, "时间已设置，重启后可能无法保留", "Time set, but it may not keep after reboot")                                                                       \
    X(SETTINGS_DATETIME_BEIJING, "北京时间", "Beijing time")                                                                                                                               \
    X(SETTINGS_DATETIME_YEAR, "年", "Year")                                                                                                                                                \
    X(SETTINGS_DATETIME_MONTH, "月", "Month")                                                                                                                                              \
    X(SETTINGS_DATETIME_DAY, "日", "Day")                                                                                                                                                  \
    X(SETTINGS_DATETIME_HOUR, "时", "Hour")                                                                                                                                                \
    X(SETTINGS_DATETIME_MINUTE, "分", "Minute")                                                                                                                                            \
    X(SETTINGS_TAB_TEST, "测试", "Test")                                                                                                                                                   \
    X(SETTINGS_THEME_MODE, "显示模式", "Display mode") \
    X(SETTINGS_THEME_DAY, "白天模式", "Day mode") \
    X(SETTINGS_THEME_NIGHT, "黑夜模式", "Night mode") \
    X(SETTINGS_THEME_NIGHT_HINT, "黑夜模式建议搭配清晰模式使用，且可能加重残影", \
      "Night mode is recommended with Clear refresh mode and may increase ghosting.") \
    X(QUICK_FULL_REFRESH, "全刷", "Full") \
    X(QUICK_BALANCE, "余额", "Balance") \
    X(QUICK_BALANCE_EMPTY, "余额不足，请到手机应用及时充值", "Insufficient balance. Please recharge in the app.") \
    X(QUICK_THEME_DAY, "白天", "Day") \
    X(QUICK_THEME_NIGHT, "黑夜", "Night") \
    X(SETTINGS_THEME_TITLE, "首页样式", "Home style")                                                                                                                                      \
    X(SETTINGS_THEME_PIXEL, "像素视界", "Pixel Vision")                                                                                                                                    \
    X(HOME_PIXEL_TODAY, "今日事项", "Today")                                                                                                                                               \
    X(HOME_PIXEL_DAY_NOTE, "诸事皆宜", "A good day")                                                                                                                                       \
    X(HOME_PIXEL_READ, "阅读", "Read")                                                                                                                                                     \
    X(HOME_PIXEL_NOTES, "便签", "Notes")                                                                                                                                                   \
    X(SETTINGS_THEME_WHITE, "纯白背景", "White background")                                                                                                                                               \
    X(SETTINGS_THEME_GRAY, "网点灰底", "Dotted gray")                                                                                                                                      \
    X(SETTINGS_THEME_BORDER, "黑色描边", "Black border")                                                                                                                                   \
    X(SETTINGS_THEME_SLASH, "斜切棋盘", "Slash grid")                                                                                                                                      \
    X(SETTINGS_LANG_TITLE, "系统语言", "System language")                                                                                                                                         \
    X(SETTINGS_LANG_ZH_CN, "简体中文", "简体中文")                                                                                                                                         \
    X(SETTINGS_LANG_EN_US, "English", "English")                                                                                                                                           \
    X(BINDING_TITLE, "绑定", "Linking")                                                                                                                                                       \
    X(DEVICE_BIND_TITLE, "设备绑定", "Device linking")                                                                                                                                     \
    X(DEVICE_BIND_STATUS, "绑定状态", "Link status")                                                                                                                                       \
    X(DEVICE_PROFILE_FETCHING, "正在获取用户信息", "Fetching user information")                                                                                                          \
    X(DEVICE_BOUND, "已绑定", "Linked")                                                                                                                                                    \
    X(DEVICE_UNBOUND, "未绑定", "Not linked")                                                                                                                                              \
    X(DEVICE_CODE, "绑定码", "Linking code")                                                                                                                                                   \
    X(DEVICE_CODE_HINT, "请在 CloudZao App 或小程序中输入以上绑定码。", "Enter the code above in the CloudZao app or mini program.")                                                                                                \
    X(DEVICE_DOWNLOAD_APP, "扫码下载 App：", "Scan to download the app:")                                                                                                                                            \
    X(DEVICE_DOWNLOAD_APP_STEP, "1. 扫码下载 App：", "1. Scan to download the app:")                                                                                                                                 \
    X(DEVICE_SCAN_LINK, "2. 使用 App 扫码绑定设备：", "2. Scan with the app to link your device:")                                                                                                                       \
    X(DEVICE_DOWNLOAD_CLOUDZAO, "扫码下载 CloudZao App：", "Scan to download the CloudZao app:")                                                                                                                     \
    X(SETTINGS_ONBOARDING, "开机引导", "Setup guide")                                                                                                                                      \
    X(ONBOARDING_LANG_HINT, "请选择系统语言。", "Select your system language.")                                                                                                            \
    X(ONBOARDING_NETWORK_HINT, "请连接网络，也可稍后在设置中连接。", "Connect now or later in Settings.")                                                                                  \
    X(ONBOARDING_NETWORK_SELECT, "选择网络", "Select network")                                                                                                                             \
    X(ONBOARDING_SKIP, "暂时跳过", "Skip for now")                                                                                                                                         \
    X(ONBOARDING_NEXT, "下一步", "Next")                                                                                                                                                   \
    X(ONBOARDING_DONE_TITLE, "设置完成", "Setup complete")                                                                                                                                 \
    X(ONBOARDING_DONE_HINT, "之后可随时在设置中修改这些选项。", "You can change these options at any time in Settings.")                                                                   \
    X(ONBOARDING_START, "开始使用", "Get started")                                                                                                                                         \
    X(SETTINGS_HAPTIC_TITLE, "震动反馈", "Haptic feedback")                                                                                                                                  \
    X(SETTINGS_HAPTIC_INTENSITY_TITLE, "震动强度", "Intensity")                                                                                                                      \
    X(SETTINGS_HAPTIC_WEAK, "弱", "Weak")                                                                                                                                                  \
    X(SETTINGS_HAPTIC_MEDIUM, "中", "Medium")                                                                                                                                              \
    X(SETTINGS_HAPTIC_STRONG, "强", "Strong")                                                                                                                                              \
    X(SETTINGS_POWER_SECONDS_FMT, "%d 秒", "%d s") \
    X(SETTINGS_POWER_30_SEC, "30 秒", "30 s")                                                                                                                                              \
    X(SETTINGS_POWER_60_SEC, "60 秒", "60 s")                                                                                                                                              \
    X(SETTINGS_POWER_120_SEC, "120 秒", "120 s")                                                                                                                                           \
    X(SETTINGS_POWER_OFF_NEVER, "永不", "Never")                                                                                                                                           \
    X(SETTINGS_POWER_CPU_MODE_TITLE, "CPU 模式", "CPU mode") \
    X(SETTINGS_POWER_CPU_SAVING, "省电模式", "Power saving") \
    X(SETTINGS_POWER_CPU_NORMAL, "正常模式", "Normal") \
    X(SETTINGS_POWER_CPU_PERFORMANCE, "性能模式", "Performance") \
    X(SETTINGS_POWER_CPU_SAVING_HINT, "动态调节 CPU 频率，优先降低功耗，响应变慢。", \
      "Adjusts CPU frequency dynamically to reduce power consumption, with slower responses.") \
    X(SETTINGS_POWER_CPU_NORMAL_HINT, "动态调节 CPU 频率，优先保证操作流畅。", \
      "Adjusts CPU frequency dynamically to prioritize smooth operation.") \
    X(SETTINGS_POWER_CPU_PERFORMANCE_HINT, "CPU 持续以最高频率运行，响应更快，功耗更高。", \
      "Keeps the CPU at maximum frequency for faster responses and higher power consumption.") \
    X(SETTINGS_POWER_NET_GRACE_TITLE, "空闲保网", "Keep network when idle")                                                                                                   \
    X(SETTINGS_POWER_NET_GRACE_HINT, "无联网需求后继续保持联网的时间",                                                                                                               \
      "Time to stay online after network access is no longer needed")                                                                                                                                  \
    X(SETTINGS_POWER_STANDBY_TITLE, "浅睡待机", "Light sleep")                                                                                                  \
    X(SETTINGS_POWER_STANDBY_HINT, "无操作 %s 后进入浅睡待机", "Enters light sleep after %s of inactivity")                                                                      \
    X(SETTINGS_POWER_OFF_TITLE, "待机自动关机", "Power off in standby")                                                                                                 \
    X(SETTINGS_POWER_30_MIN, "30 分钟", "30 min") \
    X(SETTINGS_POWER_1_HOUR, "1 小时", "1 hour") \
    X(SETTINGS_POWER_3_HOURS, "3 小时", "3 hours") \
    X(SETTINGS_POWER_24_HOURS, "24 小时", "24 hours") \
    X(SETTINGS_POWER_OFF_HINT, "待机累计达到时长后自动关机", "Powers off after the total time in standby") \
    X(SETTINGS_CONV_TITLE, "语音播报", "Voice playback")                                                                                                                                   \
    X(SETTINGS_CONV_PARSE_FAIL, "响应解析失败", "Response parse failed")                                                                                                                   \
    X(SETTINGS_CONV_REQUEST_FAIL, "请求失败", "Request failed")                                                                                                                            \
    X(SETTINGS_CONV_MISSING_ENABLED, "缺少 enabled", "Missing enabled")                                                                                                                    \
    X(COMMON_NO_NETWORK, "无网络", "No network")                                                                                                                                    \
    X(SETTINGS_CONV_CONN_FAIL, "创建连接失败", "Connection failed")                                                                                                                        \
    X(SETTINGS_CONV_NET_NOT_READY, "网络未就绪", "Network not ready")                                                                                                                      \
    X(SETTINGS_CONV_ENABLING, "正在开启…", "Enabling…")                                                                                                                                    \
    X(SETTINGS_CONV_DISABLING, "正在关闭…", "Disabling…")                                                                                                                                  \
    X(SETTINGS_CONV_BUSY, "忙，请稍候", "Busy, please wait")                                                                                                                               \
    X(SETTINGS_CONV_CONNECTING, "连接网络…", "Connecting…")                                                                                                                                \
    X(SETTINGS_STORAGE_PC_BUSY, "内存卡：电脑使用中", "SD: in use by PC")                                                                                                                  \
    X(SETTINGS_STORAGE_INSERTED, "内存卡：已插入，正在检测容量...", "SD: inserted, checking capacity...")                                                                                                                         \
    X(SETTINGS_STORAGE_MISSING, "内存卡：未检测到", "SD: not detected")                                                                                                                    \
    X(SETTINGS_STORAGE_CAP_FMT, "内存卡：%.1fGB/%.1fGB", "SD: %.1fGB/%.1fGB")                                                                                                          \
    X(SETTINGS_STORAGE_CAP_FAIL, "容量：读取失败", "Capacity: read failed")                                                                                                                \
    X(SETTINGS_STORAGE_USB_OFF, "停用模拟 U 盘", "Disable USB disk")                                                                                                                       \
    X(SETTINGS_STORAGE_USB_ON, "启用模拟 U 盘", "Enable USB disk")                                                                                                                         \
    X(SETTINGS_STORAGE_USB_DISABLED, "当前固件未启用模拟 U 盘", "USB disk not enabled in this firmware")                                                                                   \
    X(SETTINGS_STORAGE_USB_HINT_IDLE, "启用后电脑可以将本机识别为U盘",                                                                                                                     \
      "After enabling, a PC can see this device as a USB drive")                                                                                                                           \
    X(SETTINGS_STORAGE_USB_HINT_SWITCHING, "正在切换，请稍候…", "Switching, please wait…")                                                                                                 \
    X(SETTINGS_STORAGE_USB_HINT_ENABLING, "正在启用模拟 U 盘…", "Enabling USB disk…")                                                                                                      \
    X(SETTINGS_STORAGE_USB_HINT_DISABLING, "正在停用模拟 U 盘…", "Disabling USB disk…")                                                                                                    \
    X(SETTINGS_STORAGE_USB_HINT_HOST, "已启用虚拟U盘，停用前请先弹出",                                                                                                            \
      "Enabled, open it on the PC\nEject before turning it off")                                                                                                                           \
    X(SETTINGS_STORAGE_USB_HINT_LOCAL, "已启用，主机未占用；点停用恢复 USB 调试",                                                                                                          \
      "Enabled — host idle; disable to restore USB debug")                                                                                                                                 \
    X(SETTINGS_STORAGE_USB_HINT_ENABLE_FAIL, "启用失败，请检查 USB 线并重试",                                                                                                              \
      "Enable failed — check USB cable and retry")                                                                                                                                         \
    X(SETTINGS_STORAGE_USB_HINT_DISABLE_FAIL, "停用失败，请先在电脑上弹出 U 盘",                                                                                                           \
      "Disable failed — eject the disk on PC first")                                                                                                                                       \
    X(SETTINGS_STORAGE_USB_HINT_NO_SD, "未检测到内存卡", "No SD card detected")                                                                                                            \
    X(SETTINGS_STORAGE_USB_HINT_FORMAT, "内存卡需要格式化 (FAT32)", "SD card needs formatting (FAT32)")                                                                                    \
    X(SETTINGS_STORAGE_USB_HINT_HOST_BUSY, "操作失败，请先在电脑上弹出 U 盘", "Failed — eject the disk on PC first")                                                                       \
    X(NETWORK_SWITCH_CONFIRM, "确认", "Confirm") \
    X(NETWORK_SWITCH_CONFIRM_FMT, "是否切换至 %s？\n切换后设备将重启。", "Switch to %s?\nThe device will restart.") \
    X(SIM_QUERYING, "正在查询 SIM 卡，请稍候…", "Checking SIM. Please wait…") \
    X(SIM_QUERY_FAILED, "SIM 卡查询失败，请重试", "SIM query failed. Try again.") \
    X(CELLULAR_NETWORK, "蜂窝网络", "Cellular network") \
    X(CELLULAR_DISABLED, "4G 已关闭，请先在下拉面板开启", "4G is off. Enable it in quick controls.") \
    X(BT_MODE_TITLE, "工作模式", "Operating mode")                                                                                                                                         \
    X(BT_NAME_TITLE, "蓝牙名称", "Bluetooth name")                                                                                                                                         \
    X(BT_RESET_TITLE, "蓝牙复位", "Bluetooth reset")                                                                                                                                       \
    X(BT_RESET_ACTION, "点击复位蓝牙芯片", "Tap to reset Bluetooth chip")                                                                                                                  \
    X(BT_MODE_FEATURES, "模式特有功能", "Mode-specific features") \
    X(BT_HELP, "说明", "Help") \
    X(BT_MODE_HELP_TITLE, "模式与功能说明", "Modes and features") \
    X(BT_MODE1_HELP, "使用本机麦克风和扬声器，无需配对蓝牙设备。\n选择本机音频后，即可使用设备上的语音和音频功能；从其他模式切回时，声音恢复由本机播放。", \
      "Use the built-in microphone and speaker without Bluetooth pairing.\nSelect Local audio to use voice and audio features on the device. Switching back from another mode restores playback through the built-in speaker.") \
    X(BT_MODE2_HELP, "将设备声音播放到蓝牙音箱或耳机。\n先让音箱或耳机进入配对状态，选择蓝牙发送，再进入蓝牙设备管理。进入后会自动扫描附近设备；点附近设备可直接连接。我的设备可进入详情，查看连接状态，并选择连接或忘记设备。", \
      "Play device audio through a Bluetooth speaker or headset.\nPut it in pairing mode, select Bluetooth transmit, then open Bluetooth device manager. Nearby devices are scanned automatically; tap one to connect. Open a saved device to check status, then connect or forget it.") \
    X(BT_MODE3_HELP, "将设备作为蓝牙音箱，接收手机等设备的声音。\n选择蓝牙接收后，在手机等设备的蓝牙设置中查找并连接本页显示的蓝牙名称，再从手机播放音频。音源和播放控制由手机等发送设备管理。", \
      "Use this device as a Bluetooth speaker for a phone or another audio source.\nSelect Bluetooth receive, pair from the source's Bluetooth settings using the name shown on this page, then play audio. Control playback on the source device.") \
    X(BT_MODE5_HELP, "向电脑发送蓝牙按键和麦克风语音。\n选择蓝牙键盘与语音，在电脑上配对并选择蓝牙麦克风。打开 HID 测试页和电脑上的空白文本框，点击测试按键；按住 Alt 可测试组合键。实际功能取决于蓝牙模块固件及电脑支持。", \
      "Send Bluetooth keystrokes and microphone audio to a computer.\nSelect Bluetooth keyboard & voice, pair on the computer and select the Bluetooth microphone. Open the HID test page and a blank text field on the computer to test keys and Alt combinations. Availability depends on module firmware and computer support.") \
    X(BT_MODE1_DESC, "使用本机麦克风和扬声器", "Use the built-in microphone and speaker")                                                                                                  \
    X(BT_MODE2_DESC, "连接蓝牙音箱或耳机播放声音", "Play audio through a Bluetooth speaker or headset")                                                                                    \
    X(BT_MODE3_DESC, "接收手机等设备播放的声音", "Receive audio played by a phone or other device")                                                                                        \
    X(BT_MODE5_DESC, "向连接设备发送按键和语音", "Send keystrokes and voice to the connected device")                                                                                      \
    X(BT_NAME_FAILED, "名称查询失败，请重试", "Name query failed; try again")                                                                                                          \
    X(BT_MODE1, "本机音频", "Local audio")                                                                                                                                                 \
    X(BT_MODE2, "蓝牙发送", "Bluetooth transmit")                                                                                                                                          \
    X(BT_MODE3, "蓝牙接收", "Bluetooth receive")                                                                                                                                           \
    X(BT_MODE5, "蓝牙键盘与语音", "Bluetooth keyboard & voice")                                                                                                                            \
    X(BT_MODE5_SET, "模式5：请在电脑配对并选择蓝牙麦克风", "Mode 5: pair on PC and select Bluetooth mic")                                                                                  \
    X(BT_SWITCH_MODE5, "切换模式5...", "Switching to mode 5...")                                                                                                                           \
    X(BT_HID_TITLE, "HID 快捷键测试", "HID shortcut test")                                                                                                                                 \
    X(BT_AUDIO_DEVICES, "蓝牙设备管理", "Bluetooth device manager")                                                                                                                        \
    X(BT_MY_DEVICES, "我的设备", "My devices")                                                                                                                                             \
    X(BT_NEARBY_DEVICES, "附近设备", "Nearby devices")                                                                                                                                     \
    X(BT_NEARBY_SCAN_HINT, "未发现附近设备\n请将耳机或音箱置于配对模式", "No nearby devices\nPut the headset or speaker in pairing mode")                                                \
    X(BT_NEARBY_SCANNING_HINT, "正在扫描附近设备…\n请将耳机或音箱置于配对模式", "Scanning nearby devices…\nPut the headset or speaker in pairing mode")                                  \
    X(BT_BUSY, "蓝牙忙，请稍后重试", "Bluetooth busy. Try again.") \
    X(BT_LINK_VERSION, "需蓝牙固件 V1.14 或更高版本", "Requires Bluetooth V1.14 or later") \
    X(BT_COMMAND_FAILED, "蓝牙操作失败，请重试", "Bluetooth failed. Try again.") \
    X(BT_FORGET_CONFIRM, "移除记录？已连接时还会断开并清除芯片配对。", "Remove device? If connected, this disconnects and clears chip pairings.")                                                                                                          \
    X(BT_MY_DEVICES_EMPTY, "暂无已保存设备，连接成功后会显示在这里", "No saved devices yet. Connected devices appear here.")                                                              \
    X(BT_DEVICES_SAVE_FAILED, "设备记录读写失败，请检查 SD 卡", "Check SD card for device records")                                                                                                          \
    X(BT_HID_HINT, "先在电脑配对 HID，再打开空白文本框测试。单击按钮发送一次按键，按住 Alt 可测试长按。",                                                                                  \
      "Pair HID on your PC, then test in a blank text field. Click buttons send one keystroke; hold Alt to test a held key.")                                                              \
    X(BT_HID_ENTER, "回车", "Enter")                                                                                                                                                       \
    X(BT_HID_LEFT, "左方向键", "Left")                                                                                                                                                     \
    X(BT_HID_RIGHT, "右方向键", "Right")                                                                                                                                                   \
    X(BT_HID_RELEASE, "释放全部", "Release all")                                                                                                                                           \
    X(BT_HID_HOLD_ALT, "按住 Alt", "Hold Alt")                                                                                                                                             \
    X(BT_HID_SPACE, "空格", "Space")                                                                                                                                                       \
    X(BT_HID_TAB, "制表键", "Tab")                                                                                                                                                         \
    X(BT_HID_ESC, "退出键", "Esc")                                                                                                                                                         \
    X(BT_HID_BACKSPACE, "退格", "Backspace")                                                                                                                                               \
    X(BT_HID_DELETE, "删除", "Delete")                                                                                                                                                     \
    X(BT_HID_UP, "上方向键", "Up")                                                                                                                                                         \
    X(BT_HID_DOWN, "下方向键", "Down")                                                                                                                                                     \
    X(BT_HID_READY, "请在电脑确认按键效果", "Check keystrokes on your PC")                                                                                                                 \
    X(BT_HID_WAITING, "已发送，等待蓝牙模块响应", "Sent; waiting for Bluetooth response")                                                                                                  \
    X(BT_HID_SUBMITTED, "已提交按键请求，请在电脑确认效果", "Key request submitted; check the PC")                                                                                         \
    X(BT_HID_INVALID, "快捷键参数错误", "Invalid shortcut parameters")                                                                                                                     \
    X(BT_HID_DISCONNECTED, "HID 未连接，请先在电脑配对并连接", "HID disconnected; pair and connect on PC")                                                                                 \
    X(BT_HID_SEND_FAILED, "快捷键发送失败，请重试", "Could not send shortcut; try again")                                                                                                  \
    X(BT_HID_NEED_MODE5, "请先切换到模式5", "Switch to mode 5 first")                                                                                                                      \
    X(BT_MODE1_SET, "模式1 已设置", "Mode 1 set")                                                                                                                                          \
    X(BT_MODE2_SET, "模式2 已设置，可扫描设备", "Mode 2 set, ready to scan")                                                                                                               \
    X(BT_MODE3_SET, "模式3 已设置", "Mode 3 set")                                                                                                                                          \
    X(BT_SCANNING, "正在扫描...", "Scanning...")                                                                                                                                           \
    X(BT_SCAN_DONE_FMT, "扫描完成，共 %d 个设备", "Scan done, %d device(s)")                                                                                                               \
    X(BT_CONNECTING, "正在连接...", "Connecting...")                                                                                                                                       \
    X(BT_CONNECT_OK, "连接成功", "Connected")                                                                                                                                              \
    X(BT_CONNECT_TIMEOUT, "连接失败 (超时)", "Connect failed (timeout)")                                                                                                                   \
    X(BT_CALL_MODE_SCO, "通话模式 (SCO 已建立)", "Call mode (SCO up)")                                                                                                                     \
    X(BT_MUSIC_MODE_SCO, "音乐模式 (SCO 已断开)", "Music mode (SCO down)")                                                                                                                 \
    X(BT_SWITCH_MODE1, "切换模式1...", "Switching to mode 1...")                                                                                                                           \
    X(BT_SWITCH_MODE2, "切换模式2...", "Switching to mode 2...")                                                                                                                           \
    X(BT_SWITCH_MODE3, "切换模式3...", "Switching to mode 3...")                                                                                                                           \
    X(BT_UART_NOT_INIT, "UART 未初始化", "UART not initialized")                                                                                                                           \
    X(BT_PWR_RESET_OK, "蓝牙电源已复位", "BT power reset")                                                                                                                                 \
    X(BT_PWR_RESETTING, "正在复位，请稍候...", "Resetting, please wait...")                                                                                                                \
    X(BT_PWR_RESET_RECONNECT, "已复位，正在重新连接...", "Reset complete, reconnecting...")                                                                                                \
    X(BT_PWR_RESET_FAILED, "复位失败，请重试", "Reset failed, please retry")                                                                                                               \
    X(BT_NEED_MODE2, "请先切换到模式2", "Switch to mode 2 first")                                                                                                                          \
    X(BT_SCAN_START, "开始扫描...", "Starting scan...")                                                                                                                                    \
    X(SETTINGS_FRONTLIGHT_TITLE, "前光", "Frontlight")                                                                                                                                     \
    X(SETTINGS_FRONTLIGHT_COOL, "冷光", "Cool")                                                                                                                                            \
    X(SETTINGS_FRONTLIGHT_WARM, "暖光", "Warm")                                                                                                                                            \
    X(SETTINGS_FRONTLIGHT_BOTH, "双色", "Dual")                                                                                                                                   \
    X(SETTINGS_FRONTLIGHT_OFF, "关闭", "Off")                                                                                                                                              \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_FMT, "亮度：%d", "Brightness: %d")                                                                                                                    \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_DEC, "-", "-")                                                                                                                                        \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_INC, "+", "+")                                                                                                                                        \
    X(SETTINGS_HARDWARE_INFO, "硬件信息", "Hardware information")                                                                                                                          \
    X(SETTINGS_ABOUT_CHIP, "芯片型号", "Chip")                                                                                                                                             \
    X(SETTINGS_ABOUT_CORES, "CPU 核心", "CPU cores")                                                                                                                                       \
    X(SETTINGS_ABOUT_CORES_FMT, "%u 核", "%u cores")                                                                                                                                       \
    X(OTA_CHECK_FAILED, "检测失败，请检查网络后重试", "Check failed. Check network and retry.")                                                                                            \
    X(OTA_ALREADY_LATEST, "当前已是最新版本", "Firmware is up to date")                                                                                                                    \
    X(SETTINGS_ABOUT_FW, "固件版本", "Firmware version")                                                                                                                                   \
    X(SETTINGS_ABOUT_FW_VER_FMT, "v%s", "v%s")                                                                                                                                             \
    X(SETTINGS_ABOUT_BUILD, "编译时间", "Build time")                                                                                                                                      \
    X(SETTINGS_ABOUT_MAC, "MAC 地址", "MAC")                                                                                                                                               \
    X(SETTINGS_ABOUT_FLASH, "Flash 容量", "Flash")                                                                                                                                         \
    X(SETTINGS_ABOUT_PSRAM, "PSRAM 总大小", "PSRAM")                                                                                                                                       \
    X(SETTINGS_ABOUT_NONE, "无", "None")                                                                                                                                                   \
    X(SETTINGS_TEST_AUTO, "自动测试", "Auto test")                                                                                                                                         \
    X(SETTINGS_TEST_TOUCH, "触摸测试", "Touch test")                                                                                                                                       \
    X(SETTINGS_TEST_BATTERY, "电池测试", "Battery test")                                                                                                                                   \
    X(SETTINGS_TEST_AGING, "老化测试", "Aging test")                                                                                                                                       \
    X(SETTINGS_TEST_OK, "正常", "OK")                                                                                                                                                      \
    X(SETTINGS_TEST_FAIL, "失败", "Failed")                                                                                                                                                \
    X(SETTINGS_TEST_NOT_DETECTED, "未检测到", "Not found")                                                                                                                                 \
    X(SETTINGS_TEST_READ_FAIL, "读取失败", "Read failed")                                                                                                                                  \
    X(SETTINGS_TEST_SDCARD, "SD卡", "SD card")                                                                                                                                             \
    X(SETTINGS_TEST_SD_MOUNT_FAIL, "未插卡/挂载失败", "No card / mount fail")                                                                                                              \
    X(SETTINGS_TEST_AUDIO_TITLE, "音频", "Audio")                                                                                                                                          \
    X(SETTINGS_TEST_AUDIO_HOLD, "按住说话", "Hold to talk")                                                                                                                                \
    X(SETTINGS_TEST_AUDIO_RECORDING, "录音中…", "Recording…")                                                                                                                              \
    X(SETTINGS_TEST_AUDIO_CONFIRM, "录音、喇叭是否正常？", "Mic and speaker OK?")                                                                                                          \
    X(SETTINGS_TEST_YES, "是", "Yes")                                                                                                                                                      \
    X(SETTINGS_TEST_NO, "否", "No")                                                                                                                                                        \
    X(RECORD_PLAYING, "播放中…", "Playing…")                                                                                                                                               \
    X(SETTINGS_TEST_CAMERA, "摄像头", "Camera")                                                                                                                                            \
    X(SETTINGS_TEST_BACK, "返回", "Back")                                                                                                                                                  \
    X(SETTINGS_TEST_BATTERY_GAUGE, "电量计", "Fuel gauge")                                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_MODE, "计算方式", "Method") \
    X(SETTINGS_TEST_BATTERY_CHIP, "芯片 SOC", "Chip SOC") \
    X(SETTINGS_TEST_BATTERY_CURVE, "电压换算", "Voltage") \
    X(SETTINGS_TEST_BATTERY_DESIGN, "设计容量", "Design") \
    X(SETTINGS_TEST_BATTERY_FCC, "满充容量", "FCC") \
    X(SETTINGS_TEST_BATTERY_RM, "剩余容量", "Remaining") \
    X(SETTINGS_TEST_BATTERY_SOC, "显示电量", "Shown SOC")                                                                                                                      \
    X(SETTINGS_TEST_BATTERY_SOC_RAW, "电量(瞬时)", "SOC (instant)")                                                                                                                        \
    X(SETTINGS_TEST_BATTERY_VOLT, "电压", "Voltage")                                                                                                                                       \
    X(SETTINGS_TEST_BATTERY_VOLT_RANGE, "电压波动", "Voltage swing")                                                                                                                       \
    X(SETTINGS_TEST_BATTERY_CURR, "电流", "Current")                                                                                                                                       \
    X(SETTINGS_TEST_BATTERY_GAUGE_STAT, "表计状态", "Gauge state")                                                                                                                         \
    X(SETTINGS_TEST_BATTERY_CHARGING, "充电中", "Charging")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_FULL, "已充满", "Full")                                                                                                                                        \
    X(SETTINGS_TEST_BATTERY_DISCHARGING, "放电中", "Discharging")                                                                                                                          \
    X(SETTINGS_TEST_BATTERY_IDLE_LOAD, "空载", "Idle")                                                                                                                                     \
    X(SETTINGS_TEST_BATTERY_VBUS, "VBUS", "VBUS")                                                                                                                                          \
    X(SETTINGS_TEST_BATTERY_CHIP_CHG, "芯片充电", "Chip charge")                                                                                                                           \
    X(SETTINGS_TEST_BATTERY_CHG_EN, "充电使能", "Charge enable")                                                                                                                           \
    X(SETTINGS_TEST_BATTERY_ICHG, "设定电流", "Charge current")                                                                                                                            \
    X(SETTINGS_TEST_BATTERY_VREG, "截止电压", "Charge voltage")                                                                                                                            \
    X(SETTINGS_TEST_BATTERY_MATCH, "一致性", "Consistency")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_CHG_NOT, "未充电/已满", "Not charging / full")                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_CHG_CC, "涓流/预充/CC", "Trickle/pre/CC")                                                                                                                      \
    X(SETTINGS_TEST_BATTERY_CHG_CV, "恒压降流", "CV taper")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_CHG_TOPOFF, "Top-off", "Top-off")                                                                                                                              \
    X(SETTINGS_TEST_BATTERY_EN_ON, "开", "On")                                                                                                                                             \
    X(SETTINGS_TEST_BATTERY_EN_OFF, "关", "Off")                                                                                                                                           \
    X(SETTINGS_TEST_BATTERY_VBUS_NONE, "无输入", "No input")                                                                                                                               \
    X(SETTINGS_TEST_BATTERY_VBUS_SDP, "USB SDP", "USB SDP")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_VBUS_CDP, "USB CDP", "USB CDP")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_VBUS_DCP, "USB DCP", "USB DCP")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_VBUS_UNK_ADP, "未知适配器", "Unknown adapter")                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_VBUS_NONSTD, "非标适配器", "Non-std adapter")                                                                                                                  \
    X(SETTINGS_TEST_BATTERY_VBUS_OTG, "OTG", "OTG")                                                                                                                                        \
    X(SETTINGS_TEST_BATTERY_VBUS_ADP, "适配器", "Adapter")                                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_VBUS_UNKNOWN_IN, "有输入(未识别)", "Input (unknown)")                                                                                                          \
    X(SETTINGS_TEST_BATTERY_MATCH_OK, "一致", "Match")                                                                                                                                     \
    X(SETTINGS_TEST_BATTERY_MATCH_DPDM, "一致(DPDM关)", "Match (DPDM off)")                                                                                                                \
    X(SETTINGS_TEST_BATTERY_MISMATCH_CHIP, "芯片在充/表计否", "Chip chg / gauge no")                                                                                                       \
    X(SETTINGS_TEST_BATTERY_MISMATCH_GAUGE, "表计在充/芯片否", "Gauge chg / chip no")                                                                                                      \
    X(SETTINGS_TEST_BATTERY_MISMATCH_NO_CHG, "有输入未在充", "Input, not charging")                                                                                                        \
    X(SETTINGS_TEST_BATTERY_MISMATCH_NO_IN, "无输入却在充?", "No input but charging?")                                                                                                     \
    X(SETTINGS_TEST_AGING_NO_WALLPAPER, "暂无壁纸", "No wallpaper")                                                                                                                         \
    X(SETTINGS_TEST_AGING_SD_FILE_READ, "壁纸文件读取失败，请检查 SD 卡", "Cannot read wallpaper file. Check SD card.")                                                                     \
    X(SETTINGS_TEST_AGING_SD_IMAGE_INVALID, "壁纸损坏或不完整，请更换图片", "Image damaged or incomplete. Replace wallpaper.")                                                             \
    X(SETTINGS_TEST_AGING_SD_IMAGE_UNSUPPORTED, "壁纸格式或尺寸不支持，请更换图片", "Format or size unsupported. Replace wallpaper.")                                                       \
    X(SETTINGS_TEST_AGING_SD_DECODE, "壁纸解码失败，请更换图片后重试", "Cannot decode wallpaper. Replace image, retry.")                                                                   \
    X(SETTINGS_TEST_AGING_SD_MEMORY, "壁纸解码内存不足，稍后重试", "Not enough memory to decode. Retrying.")                                                                               \
    X(SETTINGS_TEST_AGING_SD_TASK, "壁纸读取任务创建失败，稍后重试", "Cannot start wallpaper read task. Retrying.")                                                                       \
    X(SETTINGS_TEST_AGING_RESTART_COUNT_FMT, "重启次数：%d", "Restarts: %d")                                                                                                               \
    X(SETTINGS_TEST_AGING_SAVE_FAILED, "老化状态保存失败，正在重试", "Cannot save aging state. Retrying.")                                                                                 \
    X(SETTINGS_TEST_AGING_RUNNING, "老化测试中（震动循环）", "Aging in progress")                                                                                                          \
    X(STANDBY, "待命", "Standby")                                                                                                                                                          \
    X(CONNECTING, "连接中...", "Connecting...")                                                                                                                                            \
    X(LISTENING, "聆听中...", "Listening...")                                                                                                                                              \
    X(SPEAKING, "回答中...", "Speaking...")                                                                                                                                                \
    X(PLEASE_WAIT, "请稍候...", "Please wait...")                                                                                                                                          \
    X(LOADING_PROTOCOL, "登录服务...", "Logging in...")                                                                                                                                    \
    X(VOICE_STARTING_NET, "正在联网启动，完成后自动开始", "Connecting; will start automatically")                                                                                          \
    X(SERVER_NOT_CONNECTED, "无法连接服务，请稍后再试", "Unable to connect to service")                                                                                                    \
    X(WIFI_CONFIG_MODE, "配网模式", "Wi-Fi Setup")                                                                                                                                         \
    X(NEED_WIFI_CFG, "请先完成配网", "Set up Wi-Fi first")                                                                                                                                 \
    X(VERSION, "版本 ", "Ver ")                                                                                                                                                            \
    X(ERROR, "错误", "Error")                                                                                                                                                              \
    X(CHECKING_NEW_VERSION, "检查新版本...", "Checking for new version...")                                                                                                                \
    X(ACTIVATION, "激活设备", "Activation")                                                                                                                                                \
    X(ACTIVATION_CODE_FMT, "验证码:%s", "Code:%s")                                                                                                                                         \
    X(OTA_UPGRADE, "OTA 升级", "OTA Upgrade")                                                                                                                                              \
    X(UPGRADING, "正在升级系统...", "System is upgrading...")                                                                                                                              \
    X(UPGRADE_FAILED, "升级失败", "Upgrade failed")                                                                                                                                        \
    X(OTA_SUCCESS_REBOOT, "升级成功，即将重启", "Upgrade OK, rebooting")                                                                                                                   \
    X(OTA_MANUAL, "手动升级", "Manual upgrade")                                                                                                                                            \
    X(SERVER_ERROR, "服务错误", "Server error")                                                                                                                                            \
    X(SERVER_TIMEOUT, "服务超时", "Server timeout")                                                                                                                                        \
    X(OTA_TITLE, "系统升级", "System upgrade")                                                                                                                                             \
    X(OTA_CUR_VER_FMT, "当前版本: %s", "Current: %s")                                                                                                                                      \
    X(OTA_NEW_VER_FMT, "新版本: %s", "New: %s")                                                                                                                                            \
    X(OTA_HINT, "升级过程请勿断电", "Do not power off during upgrade")                                                                                                                     \
    X(OTA_CONFIRM_FMT, "发现新版本 %s\n是否升级？", "New version %s\nUpgrade?")                                                                                                            \
    X(OTA_SD_CONFIRM_FMT, "SD 固件升级\n当前 %s\n是否升级？", "SD firmware\nCurrent %s\nUpgrade?")                                                                                         \
    X(BT_OTA_TITLE, "蓝牙固件", "Bluetooth firmware") \
    X(BT_OTA_SD_CONFIRM_FMT, "SD 卡发现蓝牙固件\n当前 %s\n是否升级？", "Bluetooth firmware on SD\nCurrent %s\nUpgrade?")                                                               \
    X(BT_OTA_FILE_MISSING, "未找到蓝牙升级包", "Bluetooth firmware not found") \
    X(BT_OTA_FILE_INVALID, "蓝牙芯片固件文件无效", "Invalid Bluetooth firmware file")                                                                                                      \
    X(OTA_UPGRADE_NOW, "立即升级", "Upgrade now")                                                                                                                                          \
    X(OTA_IGNORE_VERSION, "忽略此版本", "Ignore version")                                                                                                                                  \
    X(OTA_REMIND_LATER, "稍后提醒", "Remind later")                                                                                                                                        \
    X(COMMON_CANCEL, "取消", "Cancel")                                                                                                                                                     \
    X(COMMON_REMOVE, "删除", "Delete")                                                                                                                                                     \
    X(COMMON_SELECT_ALL, "全选", "Select all")                                                                                                                                             \
    X(TASK_API_ERROR, "接口返回错误", "API error")                                                                                                                                         \
    X(TASK_BATCH_COMPLETING, "批量完成中...", "Batch completing...")                                                                                                                       \
    X(TASK_BATCH_FAIL, "批量操作失败", "Batch failed")                                                                                                                                     \
    X(TASK_BATCH_REMOVING, "批量删除中...", "Deleting selected items...")                                                                                                                           \
    X(TASK_BATCH_RESULT_FMT, "成功 %d，失败 %d", "%d ok, %d failed")                                                                                                                       \
    X(TASK_BATCH_START_FAIL, "批量任务启动失败", "Failed to start batch")                                                                                                                  \
    X(TASK_CHOOSE_ACTION, "选择操作", "Choose action")                                                                                                                                     \
    X(TASK_COMPLETE, "完成", "Done")                                                                                                                                                       \
    X(TASK_COMPLETED_N_FMT, "已完成 %d 项", "Completed %d")                                                                                                                                \
    X(TASK_COMPLETE_FAIL, "完成失败", "Complete failed")                                                                                                                                   \
    X(TASK_COMPLETE_START_FAIL, "完成任务启动失败", "Failed to start complete")                                                                                                            \
    X(TASK_COMPLETE_TODO, "完成待办", "Complete")                                                                                                                                          \
    X(TASK_COMPLETING, "完成中...", "Completing...")                                                                                                                                       \
    X(TASK_CONNECTING_NET, "正在联网…", "Connecting…")                                                                                                                                     \
    X(TASK_CONN_FAIL, "创建连接失败", "Connection failed")                                                                                                                                 \
    X(TASK_DATA_FORMAT_ERR, "数据格式错误", "Bad data format")                                                                                                                             \
    X(TASK_DELETED, "已删除", "Deleted")                                                                                                                                                   \
    X(TASK_DELETE_FAIL, "删除失败", "Delete failed")                                                                                                                                       \
    X(TASK_DELETE_START_FAIL, "删除任务启动失败", "Failed to start delete")                                                                                                                \
    X(TASK_DELETE_TODO, "删除待办", "Delete")                                                                                                                                              \
    X(TASK_DELETING, "删除中...", "Deleting...")                                                                                                                                           \
    X(TASK_DONE_OK, "任务已完成", "Task completed")                                                                                                                                        \
    X(TASK_EMPTY_DONE, "暂无已完成任务", "No completed tasks")                                                                                                                             \
    X(TASK_EMPTY_TODO, "暂无待办", "No todos")                                                                                                                                             \
    X(TASK_INVALID, "无效待办", "Invalid todo")                                                                                                                                            \
    X(TASK_LOAD_FAIL, "加载失败", "Load failed")                                                                                                                                           \
    X(TASK_NEED_WIFI_CFG, "请先完成配网", "Set up Wi-Fi first")                                                                                                                            \
    X(TASK_NET_NOT_READY, "网络未就绪", "Network not ready")                                                                                                                               \
    X(TASK_NO_COMPLETABLE, "没有可完成的待办", "Nothing to complete")                                                                                                                      \
    X(TASK_NO_NETWORK, "无网络", "No network")                                                                                                                                             \
    X(TASK_PARSE_FAIL, "响应解析失败", "Response parse failed")                                                                                                                            \
    X(TASK_PLEASE_WAIT, "请稍候...", "Please wait...")                                                                                                                                     \
    X(TASK_REFRESH, "刷新", "Refresh")                                                                                                                                                     \
    X(TASK_REFRESHED, "已刷新", "Refreshed")                                                                                                                                               \
    X(TASK_REFRESHING, "刷新中...", "Refreshing...")                                                                                                                                       \
    X(TASK_REFRESH_START_FAIL, "刷新启动失败", "Failed to start refresh")                                                                                                                  \
    X(TASK_REMOVED_N_FMT, "已删除 %d 项", "Deleted %d")                                                                                                                                    \
    X(TASK_REQUEST_FAIL, "请求失败", "Request failed")                                                                                                                                     \
    X(TASK_SELECTED_FMT, "已选 %d", "Selected %d")                                                                                                                                         \
    X(TASK_SELECT_FIRST, "请先选择", "Select items first")                                                                                                                                 \
    X(TASK_TAB_DONE, "已完成", "Done")                                                                                                                                                     \
    X(TASK_TAB_TODO, "待办", "Todo")                                                                                                                                                       \
    X(TASK_TITLE_DONE, "已完成", "Done")                                                                                                                                                   \
    X(TASK_TITLE_TODO, "待办事项", "Schedule")                                                                                                                                             \
    X(CONNECTED_TO, "已连接 ", "Connected ")                                                                                                                                               \
    X(SETTINGS_NET_WIFI_CFG_HINT, "扫描附近 WiFi，选择后输入密码", "Scan nearby Wi-Fi and enter the password")                                                                             \
    X(NETWORK_TITLE, "配置 WIFI", "Configure Wi-Fi")                                                                                                                                       \
    X(NETWORK_TAB_NEARBY, "附近", "Nearby")                                                                                                                                                \
    X(NETWORK_TAB_SAVED, "已保存", "Saved")                                                                                                                                                \
    X(NETWORK_SCAN, "刷新", "Refresh")                                                                                                                                                     \
    X(NETWORK_SCANNING, "正在扫描附近 WiFi…", "Scanning nearby Wi-Fi…")                                                                                                                    \
    X(NETWORK_WIFI_INIT, "正在初始化 WiFi…", "Initializing Wi-Fi…")                                                                                                                        \
    X(NETWORK_WIFI_INIT_FAIL, "WiFi 初始化失败", "Wi-Fi init failed")                                                                                                                      \
    X(NETWORK_SCAN_FAIL, "启动扫描失败", "Failed to start scan")                                                                                                                           \
    X(NETWORK_SCAN_TIMEOUT, "扫描超时", "Scan timed out")                                                                                                                                  \
    X(NETWORK_SCAN_DONE_FMT, "扫描完成，共 %d 个网络", "Scan done, %d networks")                                                                                                           \
    X(NETWORK_SCAN_TASK_FAIL, "无法启动扫描任务", "Cannot start scan task")                                                                                                                \
    X(NETWORK_NEARBY_EMPTY, "未发现网络，点「刷新」重试", "No networks. Tap Refresh to retry")                                                                                             \
    X(NETWORK_SAVED_EMPTY, "暂无已保存的 WiFi", "No saved Wi-Fi yet")                                                                                                                      \
    X(NETWORK_AUTH_OPEN, "[开放]", "[Open]")                                                                                                                                               \
    X(NETWORK_AUTH_SECURE, "[加密]", "[Secured]")                                                                                                                                          \
    X(NETWORK_CONNECT_TO_FMT, "连接到：%s", "Connect to: %s")                                                                                                                              \
    X(NETWORK_PWD_HINT, "请输入 WiFi 密码（8~63 字符）", "Enter Wi-Fi password (8–63 chars)")                                                                                              \
    X(NETWORK_CANCEL, "取消", "Cancel")                                                                                                                                                    \
    X(NETWORK_CONNECTING_FMT, "正在连接 %s …", "Connecting to %s …")                                                                                                                       \
    X(NETWORK_CONNECTED_FMT, "已连接 %s", "Connected to %s")                                                                                                                               \
    X(NETWORK_CONNECT_FAIL, "连接失败", "Connection failed")                                                                                                                               \
    X(NETWORK_CONNECT_FAIL_REFRESH, "请重新刷新 WiFi 列表", "Please refresh the Wi-Fi list")                                                                                               \
    X(COMMON_CONNECT_TIMEOUT, "连接超时", "Connection timed out")                                                                                                                         \
    X(NETWORK_CONNECT_TIMEOUT_HINT, "未能在 15 秒内完成连接，请重试", "Could not connect within 15s; retry")                                                                               \
    X(NETWORK_CONNECT_TASK_FAIL, "无法启动连接任务", "Cannot start connect task")                                                                                                          \
    X(NETWORK_SSID_INVALID, "SSID 不合法", "Invalid SSID")                                                                                                                                 \
    X(NETWORK_PWD_TOO_LONG, "密码超长", "Password too long")                                                                                                                               \
    X(NETWORK_ERR_BAD_PASSWORD, "密码错误，请重新输入", "Wrong password; try again")                                                                                                       \
    X(NETWORK_ERR_AP_GONE, "未找到该 WiFi（信号丢失）", "Wi-Fi not found (signal lost)")                                                                                                   \
    X(NETWORK_ERR_ASSOC, "关联失败，路由器拒绝连接", "Association failed; AP rejected")                                                                                                    \
    X(NETWORK_ERR_WEAK, "信号太弱，连接超时", "Signal too weak; timed out")                                                                                                                \
    X(NETWORK_ERR_REASON_FMT, "连接被拒绝 (reason=%u)", "Rejected (reason=%u)")                                                                                                            \
    X(NETWORK_DEFAULT_FMT, "%s（默认）", "%s (default)")                                                                                                                                   \
    X(NETWORK_SET_DEFAULT, "置顶", "Default")                                                                                                                                              \
    X(NETWORK_DELETE, "删除", "Delete")                                                                                                                                                    \
    X(NETWORK_CLEAR_ALL, "清空", "Clear")                                                                                                                                                  \
    X(NETWORK_FORGET_CONFIRM, "确认忘记此网络？", "Forget this network?")                                                                                                                   \
    X(NETWORK_CLEAR_ALL_CONFIRM, "确认清空所有已保存的网络？", "Forget all saved networks?")                                                                                                \
    X(NETWORK_BUSY_RETRY, "网络操作进行中，请稍后重试", "Network busy. Try again shortly.")                                                                                                 \
    X(NETWORK_SET_DEFAULT_OK, "已设为默认网络", "Set as default network")                                                                                                                  \
    X(NETWORK_DELETED_OK, "已删除该网络", "Network deleted")                                                                                                                               \
    X(NETWORK_CLEARED_OK, "已清空已保存网络", "Cleared saved networks")                                                                                                                    \
    X(WIFI_STATUS_SCANNING, "WiFi扫描中", "WiFi scanning")                                                                                                                                 \
    X(WIFI_STATUS_CONNECTING, "WiFi连接中", "WiFi connecting")                                                                                                                             \
    X(VOLUME, "音量 ", "Volume ")                                                                                                                                                          \
    X(BOOK_ANTIALIAS, "抗锯齿", "Anti-aliasing")                                                                                                                                           \
    X(BOOK_BAD_ARG, "参数错误", "Invalid argument")                                                                                                                                        \
    X(BOOK_BLANK, "（空白）", "(Blank)")                                                                                                                                                   \
    X(BOOK_BODY, "正文", "Body")                                                                                                                                                           \
    X(BOOK_CANCELLED, "已取消", "Cancelled")                                                                                                                                               \
    X(BOOK_CHAPTER_FMT, "第%d章", "Ch.%d")                                                                                                                                                 \
    X(BOOK_CHAPTER_NO_TEXT, "（本章无文本）", "(No text in chapter)")                                                                                                                      \
    X(BOOK_CHAPTER_PROGRESS, "底栏信息", "Footer info")                                                                                                                                    \
    X(BOOK_CHECKSUM_FAIL, "校验失败", "Checksum failed")                                                                                                                                   \
    X(BOOK_CONN_FAIL, "创建连接失败", "Connection failed")                                                                                                                                 \
    X(BOOK_CONTINUE, "继续阅读", "Continue")                                                                                                                                               \
    X(BOOK_COUNT_FMT, "%d本", "%d")                                                                                                                                                        \
    X(BOOK_DELETE_FAILED, "删除失败", "Delete failed")                                                                                                                                     \
    X(BOOK_DOWNLOAD_FAIL, "下载失败", "Download failed")                                                                                                                                   \
    X(BOOK_EMPTY_FILE, "空文件", "Empty file")                                                                                                                                             \
    X(BOOK_FINISHED, "已看完", "Finished")                                                                                                                                                 \
    X(BOOK_FONT_EMPTY, "无可用字体", "No fonts")                                                                                                                                           \
    X(BOOK_FONT_NAME_INVALID, "文件名无效", "Invalid filename")                                                                                                                            \
    X(BOOK_FONT_TITLE, "字体", "Font")                                                                                                                                                     \
    X(BOOK_AUDIOBOOK, "听书", "Listen")                                                                                                                                                    \
    X(BOOK_AUDIOBOOK_TOGGLE, "听书开关", "Narration")                                                                                                                                      \
    X(BOOK_AUDIOBOOK_SPEED, "语速调节", "Speed")                                                                                                                                           \
    X(BOOK_AUDIOBOOK_VOICE, "音色切换", "Voice")                                                                                                                                           \
    X(BOOK_AUDIOBOOK_TIMER, "定时", "Timer")                                                                                                                                               \
    X(DURATION_PICKER_HOURS, "小时", "hours") \
    X(DURATION_PICKER_MINUTES, "分钟", "minutes") \
    X(BOOK_AUDIOBOOK_SELECT_VOICE, "选择音色", "Choose voice")                                                                                                                             \
    X(BOOK_AUDIOBOOK_VOICE_COUNT_FMT, "共 %u 种", "%u voices")                                                                                                                             \
    X(BOOK_AUDIOBOOK_PREVIEW, "试听", "Preview")                                                                                                                                           \
    X(BOOK_AUDIOBOOK_PREVIEW_FAIL, "试听失败", "Preview failed")                                                                                                                           \
    X(BOOK_FOOTER_BATTERY, "电量", "Battery")                                                                                                                                              \
    X(BOOK_FOOTER_PROGRESS, "进度", "Progress")                                                                                                                                            \
    X(COMMON_TIME, "时间", "Time")                                                                                                                                                    \
    X(BOOK_FOOTER_TITLE, "章节名", "Chapter")                                                                                                                                              \
    X(BOOK_LINE_GAP, "行距", "Line spacing")                                                                                                                                               \
    X(BOOK_MARGIN_TOP, "上", "Top")                                                                                                                                                        \
    X(BOOK_MARGIN_BOTTOM, "下", "Bottom")                                                                                                                                                  \
    X(BOOK_MARGIN_LEFT, "左", "Left")                                                                                                                                                      \
    X(BOOK_MARGIN_RIGHT, "右", "Right")                                                                                                                                                    \
    X(BOOK_MARGIN, "边距", "Margin")                                                                                                                                                       \
    X(BOOK_NET_NOT_READY, "网络未就绪", "Network not ready")                                                                                                                               \
    X(BOOK_NO_CONTINUE, "暂无可续", "Nothing to continue")                                                                                                                                 \
    X(BOOK_NO_DOWNLOAD_URL, "缺少下载地址", "Missing download URL")                                                                                                                        \
    X(BOOK_NO_NETWORK, "无网络", "No network")                                                                                                                                             \
    X(BOOK_NO_RECENT, "暂无最近阅读", "No recent books")                                                                                                                                   \
    X(BOOK_NO_SD, "未检测到 SD 卡\n请插入后重试", "No SD card\nInsert and retry")                                                                                                          \
    X(BOOK_NO_SD_SHORT, "未检测到 SD 卡", "No SD card")                                                                                                                                    \
    X(BOOK_OPEN_FAILED, "打开失败", "Open failed")                                                                                                                                         \
    X(BOOK_OPEN_FAILED_IO, "打开失败\n文件不存在或 SD 读取失败", "Open failed\nFile missing or SD read failed")                                                                            \
    X(BOOK_OPEN_FAILED_DATA, "打开失败\n书籍损坏或正文格式无效", "Open failed\nDamaged book or invalid content")                                                                           \
    X(BOOK_OPEN_FAILED_MEMORY, "打开失败\n可用内存不足", "Open failed\nNot enough memory")                                                                                                 \
    X(BOOK_OPEN_FAILED_CACHE, "打开失败\n无法创建或读取阅读缓存，请检查存储卡和剩余空间",                                                                                                  \
      "Open failed\nCannot create or read the cache. Check the SD card and free space")                                                                                                    \
    X(BOOK_OPEN_FAILED_UNSUPPORTED, "打开失败\n暂不支持此书籍格式或文件参数",                                                                                                              \
      "Open failed\nUnsupported book format or file parameters")                                                                                                                           \
    X(BOOK_OPEN_CANCELLED, "已取消打开", "Opening cancelled")                                                                                                                              \
    X(BOOK_OPEN_FAILED_TASK, "打开失败\n无法启动解析任务", "Open failed\nCannot start parse task")                                                                                         \
    X(BOOK_OPENING, "正在打开", "Opening")                                                                                                                                                 \
    X(STORAGE_MOUNT_FAILED, "SD 卡初始化或挂载失败，请重试", "Cannot initialize or mount SD card. Retry.") \
    X(STORAGE_NOT_READY, "SD 卡未就绪，请检查后重试", "SD card not ready. Check it and retry.") \
    X(STORAGE_BUSY, "存储暂不可用，请稍后重试", "Storage is busy. Try again shortly.") \
    X(STORAGE_USB_OWNED, "SD 卡正由 USB 使用，请先退出传输", "SD card is in use by USB. Stop transfer first.") \
    X(STORAGE_TIMEOUT, "存储响应超时，请检查后重试", "Storage timed out. Check it and retry.") \
    X(STORAGE_NOT_FOUND, "文件或目录不存在，请刷新后重试", "File or folder not found. Refresh and retry.") \
    X(STORAGE_ACCESS_DENIED, "无法访问文件或目录，请检查权限", "Access denied. Check file or folder permissions.") \
    X(STORAGE_FULL, "存储空间不足，请清理后重试", "Storage is full. Free some space and retry.") \
    X(STORAGE_READ_ONLY, "存储为只读，无法保存更改", "Storage is read-only. Changes cannot be saved.") \
    X(STORAGE_MEMORY, "存储操作内存不足，请稍后重试", "Not enough memory. Try again shortly.") \
    X(STORAGE_CONFLICT, "目标文件已存在，请刷新后重试", "Target file already exists. Refresh and retry.") \
    X(BOOK_FOLDER, "文件夹", "Folder")                                                                                                                                                     \
    X(BOOK_LOADING, "加载中...", "Loading...")                                                                                                                                             \
    X(BOOK_ORIENT_LAND_LEFT, "左横", "Left")                                                                                                                                               \
    X(BOOK_ORIENT_LAND_RIGHT, "右横", "Right")                                                                                                                                             \
    X(BOOK_ORIENT_PORTRAIT, "竖屏", "Port.")                                                                                                                                               \
    X(BOOK_OUT_OF_MEMORY, "内存不足", "Out of memory")                                                                                                                                     \
    X(BOOK_PAGE_LOAD_FAILED, "无法加载页面", "Cannot load page")                                                                                                                           \
    X(BOOK_FONT_COMPLETE_HINT, "补全字体请查看官方说明", "Complete the font. See the official instructions.")                                                                             \
    X(BOOK_FONT_HINT_VIEW, "查看", "View")                                                                                                                                                 \
    X(BOOK_FONT_HELP_TITLE, "补全官方字体", "Complete the official font")                                                                                                                   \
    X(BOOK_FONT_HELP_INTRO, "缺字时，将 .ef 阅读字体或 extended-fonts.fontpack 大字库放入 /metalio/e-ink/fonts/。可用 USB 或 AP 传输。扫描下方二维码直接下载字库补丁：", "When characters are missing, put a .ef reading font or extended-fonts.fontpack in /metalio/e-ink/fonts/. Use USB or AP transfer. Scan the QR code below to download the font pack directly:") \
    X(BOOK_FONT_HELP_USB, "USB 传输", "USB transfer")                                                                                                                                      \
    X(BOOK_FONT_HELP_USB_1_TITLE, "1. 连接电脑", "1. Connect the computer")                                                                                                                \
    X(BOOK_FONT_HELP_USB_1, "开机后停在主页。用支持数据传输的 USB 线连接设备和电脑，并保持电脑解锁。", "Stay on Home after power-on. Connect the device to the computer with a data USB cable and keep the computer unlocked.") \
    X(BOOK_FONT_HELP_USB_2_TITLE, "2. 启用模拟 U 盘", "2. Enable the USB disk")                                                                                                            \
    X(BOOK_FONT_HELP_USB_2, "在主页点击「传输」，选择 USB 传输，在「方式一」启用模拟 U 盘。按钮显示「停用模拟 U 盘」后，电脑即可访问设备磁盘。", "On Home, open Transfer, choose USB, and enable the USB disk under method one. When the button says disable, the computer can open the device disk.") \
    X(BOOK_FONT_HELP_USB_3_TITLE, "3. 复制字体", "3. Copy the font")                                                                                                                       \
    X(BOOK_FONT_HELP_USB_3, "在电脑上打开设备磁盘，进入 metalio/e-ink/fonts/，复制 .ef 阅读字体或 extended-fonts.fontpack。", "Open the device disk on the computer, go to metalio/e-ink/fonts/, and copy the .ef reading font or extended-fonts.fontpack.") \
    X(BOOK_FONT_HELP_USB_4_TITLE, "4. 安全退出", "4. Eject safely")                                                                                                                        \
    X(BOOK_FONT_HELP_USB_4, "复制完成后，先在电脑上安全弹出磁盘，再回到设备点击「停用模拟 U 盘」，然后拔线。若显示「电脑占用中」或「导出中」，请等待结束。", "After copying, eject the disk on the computer, disable the USB disk on the device, then unplug. If the device says the computer is busy or exporting, wait until it finishes.") \
    X(BOOK_FONT_HELP_AP, "AP 传输", "AP transfer")                                                                                                                                         \
    X(BOOK_FONT_HELP_AP_1_TITLE, "1. 打开热点", "1. Open the hotspot")                                                                                                                     \
    X(BOOK_FONT_HELP_AP_1, "在主页点击「传输」，然后选择 AP 传输。", "On Home, open Transfer and choose AP transfer.")                                                                    \
    X(BOOK_FONT_HELP_AP_2_TITLE, "2. 连接并打开网页", "2. Connect and open the page")                                                                                                      \
    X(BOOK_FONT_HELP_AP_2, "手机或电脑连接设备屏幕显示的 Wi-Fi 热点，在浏览器打开设备显示的地址，通常为 http://192.168.4.1/。", "Connect a phone or computer to the Wi-Fi hotspot shown on the device, then open the address it displays, usually http://192.168.4.1/.") \
    X(BOOK_FONT_HELP_AP_3_TITLE, "3. 上传字体", "3. Upload the font")                                                                                                                      \
    X(BOOK_FONT_HELP_AP_3, "在网页文件管理器中打开 /metalio/e-ink/fonts/，上传 .ef 阅读字体或 extended-fonts.fontpack。", "In the web file manager, open /metalio/e-ink/fonts/ and upload the .ef reading font or extended-fonts.fontpack.") \
    X(BOOK_FONT_HELP_AP_4_TITLE, "4. 结束传输", "4. Finish the transfer")                                                                                                                  \
    X(BOOK_FONT_HELP_AP_4, "等待网页显示上传完成并核对位置。退出设备的传输页，然后断开设备热点。", "Wait until the page shows the upload is complete and check the location. Leave Transfer on the device, then disconnect from the hotspot.") \
    X(BOOK_PATH_INVALID, "路径无效", "Invalid path")                                                                                                                                       \
    X(BOOK_READ_DURATION, "阅读时长", "Total time")                                                                                                                                        \
    X(BOOK_READ_FAIL, "读取失败", "Read failed")                                                                                                                                           \
    X(BOOK_READ_PCT_FMT, "已阅读%d.%d%%", "Read %d.%d%%")                                                                                                                                  \
    X(BOOK_RECENT, "最近阅读", "Recent")                                                                                                                                                   \
    X(BOOK_SELECTED_FMT, "已选 %d", "Selected %d")                                                                                                                                         \
    X(BOOK_READING_SYNC, "上传进度", "Sync progress") \
    X(BOOK_READING_SYNC_RUNNING, "本地进度上传云端中", "Syncing progress…") \
    X(BOOK_READING_SYNC_DONE, "本地进度上传云端成功", "Progress synced") \
    X(BOOK_READING_SYNC_FAILED_FMT, "本地进度上传云端失败（%d），请重试", "Sync failed (%d). Try again.") \
    X(BOOK_DELETING, "正在删除，请等待操作结束...", "Deleting. Please wait for the operation to finish...")                                                                                \
    X(BOOK_DELETE_STOPPING, "正在停止，请等待当前文件清理完成...",                                                                                                                         \
      "Stopping. Please wait for the current file cleanup to finish...")                                                                                                                   \
    X(BOOK_SHELF_TITLE, "我的书架", "My bookshelf")                                                                                                                                        \
    X(BOOK_SEARCH_HINT, "搜索全部书籍", "Search all books") \
    X(PINYIN_DICT_MISSING, "中文词表不存在，请下载", "Chinese dictionary missing. Download it.")                                                                                                       \
    X(PINYIN_DICT_INVALID, "中文词表无效，请重新下载", "Chinese dictionary invalid. Download it again.")                                                                                                \
    X(DICTIONARY_FETCH_FAILED, "无法获取词表，请稍后重试", "Could not retrieve the dictionary. Try again later.")                                                                                      \
    X(DICTIONARY_PROGRESS_FMT, "下载中\n%d%%", "Downloading\n%d%%")                                                                                        \
    X(PINYIN_DICT_UNAVAILABLE, "中文词表不可用，请检查词表", "Chinese dictionary unavailable. Check dictionary.") \
    X(PINYIN_MODE_KEY, "中", "CN") \
    X(PINYIN_INPUT_FULL, "关键词已达长度上限，请删除部分文字", "Keyword is too long. Delete some text.") \
    X(PINYIN_TOO_LONG, "连续字母过长，请先选择候选词", "Too many letters. Select a candidate first.") \
    X(BOOK_SEARCH_EMPTY, "未找到匹配的书籍", "No matching books.") \
    X(BOOK_FOLDER_EMPTY, "文件夹为空", "Folder is empty") \
    X(BOOK_START, "开始阅读", "Start reading")                                                                                                                                             \
    X(BOOK_STORAGE_UNAVAIL, "存储目录不可用", "Storage unavailable")                                                                                                                       \
    X(BOOK_TAP_ZONE_BACK, "返回", "Back")                                                                                                                                                  \
    X(BOOK_TAP_ZONE_FULL_REFRESH, "全刷一次", "Full refresh")                                                                                                                              \
    X(BOOK_TAP_ZONE_MENU, "菜单", "Menu")                                                                                                                                                  \
    X(BOOK_TAP_ZONE_NEXT, "下一页", "Next")                                                                                                                                                \
    X(BOOK_TAP_ZONE_NONE, "无", "None")                                                                                                                                                    \
    X(BOOK_TAP_ZONE_PREV, "上一页", "Prev")                                                                                                                                                \
    X(BOOK_TAP_ZONES_PICK, "选择动作", "Choose action")                                                                                                                                    \
    X(BOOK_TAP_ZONES_RESET, "恢复默认", "Reset")                                                                                                                                           \
    X(BOOK_TAP_ZONES_TITLE, "触摸分区", "Tap zones")                                                                                                                                       \
    X(BOOK_TOC, "目录", "Contents")                                                                                                                                                        \
    X(BOOK_TOC_BUILDING, "目录识别中…", "Finding contents...")                                                                                                                             \
    X(BOOK_TOC_HOME, "首页", "Home")                                                                                                                                                       \
    X(BOOK_TOC_EMPTY, "暂无目录", "No contents")                                                                                                                                           \
    X(BOOK_TOC_PAGE_FMT, "目录 %d/%d", "Contents %d/%d")                                                                                                                                   \
    X(BOOK_UNDERLINE, "下划线", "Underline")                                                                                                                                               \
    X(BOOK_UNDERLINE_DASHED, "虚线", "Dashed")                                                                                                                                             \
    X(BOOK_UNDERLINE_SOLID, "实线", "Solid")                                                                                                                                               \
    X(BOOK_WRITE_FAIL, "写文件失败", "Write failed")                                                                                                                                       \
    X(CLOUD_API_ERROR, "接口返回错误", "API error")                                                                                                                                        \
    X(CLOUD_CANCELLED, "已取消", "Cancelled")                                                                                                                                              \
    X(CLOUD_CONN_FAIL, "创建连接失败", "Connection failed")                                                                                                                                \
    X(CLOUD_CONNECTING_NET, "正在联网…", "Connecting…")                                                                                                                                    \
    X(CLOUD_DATA_FORMAT_ERR, "数据格式错误", "Bad data format")                                                                                                                            \
    X(TRANSFER_WAITING, "等待中", "Waiting") \
    X(TRANSFER_CANCELLING, "取消中", "Cancelling") \
    X(CLOUD_DOWNLOAD, "下载", "Download") \
    X(CLOUD_DOWNLOADED, "已下载", "Downloaded") \
    X(CLOUD_PROCESSING, "处理中", "Processing") \
    X(CLOUD_SYNCING, "同步中", "Syncing") \
    X(CLOUD_SYNC_PENDING, "待同步", "Sync pending") \
    X(CLOUD_DOWNLOAD_COUNTS_FMT, "已下载 %u / 等待下载 %u", "Downloaded %u / Waiting %u") \
    X(CLOUD_DOWNLOAD_FAIL, "下载失败", "Download failed")                                                                                                                                  \
    X(CLOUD_EMPTY_ALL, "暂无待传输资源", "Nothing to transfer")                                                                                                                            \
    X(CLOUD_EMPTY_BOOK, "暂无书籍", "No books")                                                                                                                                            \
    X(CLOUD_EMPTY_FONT, "暂无字体", "No fonts")                                                                                                                                            \
    X(CLOUD_EMPTY_WALLPAPER, "暂无壁纸", "No Walls")                                                                                                                                       \
    X(CLOUD_JSON_CREATE_FAIL, "JSON 创建失败", "JSON create failed")                                                                                                                       \
    X(CLOUD_JSON_PARSE_FAIL, "JSON 解析失败", "JSON parse failed")                                                                                                                         \
    X(CLOUD_JSON_SERIALIZE_FAIL, "JSON 序列化失败", "JSON serialize failed")                                                                                                               \
    X(CLOUD_MISSING_TASK_ID, "缺少 taskId", "Missing taskId")                                                                                                                              \
    X(CLOUD_NEED_WIFI_CFG, "请先完成配网", "Set up Wi-Fi first")                                                                                                                           \
    X(CLOUD_NET_NOT_READY, "网络未就绪", "Network not ready")                                                                                                                              \
    X(CLOUD_NO_DOWNLOAD_URL, "缺少下载地址", "Missing download URL")                                                                                                                       \
    X(CLOUD_NO_NETWORK, "无网络", "No network")                                                                                                                                            \
    X(CLOUD_NO_SD, "未检测到 SD 卡", "No SD card")                                                                                                                                         \
    X(CLOUD_PATH_INVALID, "路径无效", "Invalid path")                                                                                                                                      \
    X(CLOUD_PENDING, "待下载", "Downloads")                                                                                                                                                 \
    X(CLOUD_PLEASE_WAIT, "请稍候", "Please wait")                                                                                                                                          \
    X(CLOUD_REFRESH, "刷新", "Refresh")                                                                                                                                                    \
    X(CLOUD_REFRESHING, "刷新中…", "Refreshing…")                                                                                                                                          \
    X(CLOUD_REQUEST_FAIL, "请求失败", "Request failed")                                                                                                                                    \
    X(CLOUD_FETCH_FAIL, "获取推送内容失败，请检查网络后重试",                                                                                                                              \
      "Failed to fetch incoming content. Check your network and try again.")                                                                                                               \
    X(CLOUD_FILE_EXISTS, "此位置已有同名文件", "A file with this name already exists")                                                                                                     \
    X(CLOUD_CONFLICT_FMT, "此位置已有同名文件\n%s\n请选择处理方式", "File already exists\n%s\nChoose an action")                                                                         \
    X(CLOUD_KEEP_BOTH, "保留两份", "Keep both")                                                                                                                                            \
    X(CLOUD_SKIP_FILE, "跳过此文件", "Skip file")                                                                                                                                          \
    X(CLOUD_REPLACE_FILE, "覆盖原文件", "Replace file")                                                                                                                                    \
    X(CLOUD_SAVE_FAIL, "保存失败", "Save failed")                                                                                                                                          \
    X(CLOUD_STORAGE_UNAVAIL, "存储目录不可用", "Storage unavailable")                                                                                                                      \
    X(CLOUD_SYNC_FAIL, "同步失败", "Sync failed")                                                                                                                                          \
    X(CLOUD_TAB_ALL, "全部", "All")                                                                                                                                                        \
    X(CLOUD_TAB_APP, "APP推送", "APP Push")                                                                                                                                                \
    X(CLOUD_TAB_AP, "AP传输", "Hotspot")                                                                                                                                                   \
    X(CLOUD_TAB_USB, "USB传输", "USB")                                                                                                                                                     \
    X(CLOUD_AP_STEP1, "第一步", "Step 1")                                                                                                                                                  \
    X(CLOUD_AP_JOIN, "连接设备热点，或扫码连接", "Join the hotspot, or scan to join")                                                                                                      \
    X(CLOUD_AP_SSID_FMT, "WiFi名称：%s", "Wi-Fi: %s")                                                                                                                                      \
    X(CLOUD_AP_STEP2, "第二步", "Step 2")                                                                                                                                                  \
    X(CLOUD_AP_OPEN, "用浏览器打开以下地址：", "Open this address in a browser:")                                                                                                          \
    X(CLOUD_AP_HINT, "或扫码打开地址", "Or scan to open it")                                                                                                                               \
    X(CLOUD_AP_OPENING, "AP打开中...", "Starting hotspot...")                                                                                                                              \
    X(CLOUD_AP_FAIL, "热点启动失败", "Hotspot failed to start")                                                                                                                            \
    X(CLOUD_AP_FAIL_INIT, "WiFi初始化失败", "Wi-Fi init failed")                                                                                                                           \
    X(CLOUD_AP_FAIL_START, "热点打开失败", "Hotspot failed to start")                                                                                                                      \
    X(CLOUD_AP_FAIL_HTTP, "网页服务启动失败", "Web page failed to start")                                                                                                                  \
    X(CLOUD_WIFI_FAIL, "WiFi连接失败", "Wi-Fi connection failed")                                                                                                                          \
    X(CLOUD_CELLULAR_NEED_WIFI, "当前为4G联网，请切换到Wi-Fi后重试", "Using 4G. Switch to Wi-Fi and try again.")                                                                           \
    X(CLOUD_USB_WAY, "方式一", "Method")                                                                                                                                                   \
    X(CLOUD_TAB_BOOK, "书籍", "Books")                                                                                                                                                     \
    X(CLOUD_TAB_FONT, "字体", "Fonts")                                                                                                                                                     \
    X(CLOUD_TAB_WALLPAPER, "壁纸", "Walls")                                                                                                                                                \
    X(CLOUD_TASK_FAIL, "任务失败", "Task failed")                                                                                                                                          \
    X(CLOUD_TYPE_BOOK, "书籍", "Book")                                                                                                                                                     \
    X(CLOUD_TYPE_FONT, "字体", "Font")                                                                                                                                                     \
    X(CLOUD_TYPE_WALLPAPER, "壁纸", "Walls")                                                                                                                                               \
    X(CLOUD_UNKNOWN_TYPE, "未知类型", "Unknown type")                                                                                                                                      \
    X(COMMON_DELETE, "删除", "Delete")                                                                                                                                                     \
    X(COMMON_DELETE_CONFIRM, "确认删除所选内容？", "Delete the selected content?") \
    X(COMMON_OFF, "关闭", "Off")                                                                                                                                                           \
    X(COMMON_ON, "开启", "On")                                                                                                                                                             \
    X(STANDBY_CONN_FAIL, "创建连接失败", "Connection failed")                                                                                                                              \
    X(STANDBY_DATE_FMT, "%02d月%02d日", "%02d/%02d")                                                                                                                                       \
    X(STANDBY_DATE_PLACEHOLDER, "--月--日", "--/--")                                                                                                                                       \
    X(STANDBY_DECODE_FAIL, "解码失败", "Decode failed")                                                                                                                                    \
    X(STANDBY_EMPTY_TODO, "暂无待办", "No todos")                                                                                                                                          \
    X(STANDBY_NO_DATA, "无数据", "No data")                                                                                                                                                \
    X(STANDBY_NO_NETWORK, "无网络", "No network")                                                                                                                                          \
    X(STANDBY_NO_TODO_CACHE, "暂无清单缓存", "No task cache")                                                                                                                              \
    X(STANDBY_NO_WEATHER, "无天气", "No weather")                                                                                                                                          \
    X(STANDBY_PARSE_FAIL, "解析失败", "Parse failed")                                                                                                                                      \
    X(STANDBY_REQUEST_FAIL, "请求失败", "Request failed")                                                                                                                                  \
    X(STANDBY_WEATHER_FAIL, "天气失败", "Weather failed")                                                                                                                                  \
    X(STANDBY_WP_NOT_FOUND, "未找到待机壁纸", "Standby wallpaper not found")                                                                                                               \
    X(WALLPAPER_ADJUST, "调整", "Adjust")                                                                                                                                                  \
    X(WALLPAPER_CHIP_SHUTDOWN, "关机", "Power-off")                                                                                                                                        \
    X(WALLPAPER_CHIP_STANDBY, "待机", "Standby")                                                                                                                                           \
    X(WALLPAPER_DELETE_BTN, "删除壁纸", "Delete wallpaper")                                                                                                                                \
    X(WALLPAPER_DELETE_FAIL, "删除失败", "Delete failed")                                                                                                                                  \
    X(WALLPAPER_DELETE_START_FAIL, "删除启动失败", "Failed to start delete")                                                                                                               \
    X(WALLPAPER_DELETING, "正在删除…", "Deleting…")                                                                                                                                        \
    X(WALLPAPER_EMPTY_FMT, "暂无壁纸\n请放到 %s", "No wallpapers\nPlace in %s")                                                                                                            \
    X(WALLPAPER_ENABLE_FAIL, "启用失败", "Enable failed")                                                                                                                                  \
    X(WALLPAPER_FILE_MISSING, "文件不存在", "File not found")                                                                                                                              \
    X(WALLPAPER_LOADING, "加载中…", "Loading…")                                                                                                                                            \
    X(WALLPAPER_ENTER_LOADING, "壁纸正在加载中...", "Loading wallpaper...")                                                                                                                \
    X(WALLPAPER_MIRROR_H, "镜像", "Mirror")                                                                                                                                                \
    X(WALLPAPER_NAME_INVALID, "文件名无效", "Invalid filename")                                                                                                                            \
    X(WALLPAPER_OVERWRITE, "覆盖", "Overwrite")                                                                                                                                            \
    X(WALLPAPER_PATH_INVALID, "路径无效", "Invalid path")                                                                                                                                  \
    X(WALLPAPER_ROTATE_LEFT, "左转", "Left")                                                                                                                                               \
    X(WALLPAPER_ROTATE_RIGHT, "右转", "Right")                                                                                                                                             \
    X(WALLPAPER_SAVE, "保存", "Save")                                                                                                                                                      \
    X(WALLPAPER_SAVE_AS, "另存为", "Save as")                                                                                                                                              \
    X(WALLPAPER_SAVE_FAIL, "保存失败", "Save failed")                                                                                                                                      \
    X(WALLPAPER_SAVING, "正在保存…", "Saving…")                                                                                                                                            \
    X(WALLPAPER_SELECTED_FMT, "已选 %d", "Selected %d")                                                                                                                                    \
    X(WALLPAPER_SET_SHUTDOWN, "设为关机", "Set as power-off")                                                                                                                              \
    X(WALLPAPER_SET_STANDBY, "设为待机", "Set as standby")                                                                                                                                 \
    X(WALLPAPER_SET_READING, "设为阅读背景", "Set as reading background")                                                                                                                  \
    X(WALLPAPER_READING_ON, "已设为阅读背景", "Reading background selected")                                                                                                               \
    X(WALLPAPER_DISPLAY_MODE, "显示方式", "Display mode")                                                                                                                                  \
    X(WALLPAPER_DECODE_FAIL_CODE, "解码失败（%u）", "Decode failed (%u)")                                                                                                                  \
    X(WALLPAPER_MODE_FULLSCREEN, "全屏壁纸", "Fullscreen wallpaper")                                                                                                                       \
    X(WALLPAPER_MODE_OVERLAY, "透明壁纸", "Transparent wallpaper")                                                                                                                         \
    X(WALLPAPER_CLEAR_SELECTION, "取消设置", "Clear selection")                                                                                                                            \
    X(WALLPAPER_SHUTDOWN_ON, "已设为关机", "Power-off selected")                                                                                                                           \
    X(WALLPAPER_STANDBY_ON, "已设为待机", "Standby selected") \
    X(SETTINGS_DEVICE_INFORMATION, "用户信息", "User information") \
    X(SETTINGS_CONVERSATION_SPEECH_SETTINGS, "语音设置", "Speech settings") \
    X(SETTINGS_CONVERSATION_CLOUD_SERVICE, "云服务", "Cloud service") \
    X(SETTINGS_CONVERSATION_BAIWEN_AI, "百问AI", "Baiwen AI") \
    X(SETTINGS_CONVERSATION_NETEASE_AI, "网易AI", "NetEase AI") \
    X(SETTINGS_FONT_DEFAULT_FONT, "默认字体", "Default font") \
    X(SETTINGS_FONT_LOAD_FORMAT, "字体格式无效或不支持，请选择其他字体", "Invalid or unsupported font. Choose another font.") \
    X(SETTINGS_FONT_THE_WORLD_IS_FULL_OF_STORIES_MAKE_TIME_FOR_A_LITTLE_READING_01234, "山川湖海，万物有声。\n阅读，让每一刻更从容。\n0123456789  ABCDEFG\n设置 · 首页 · 返回", "The world is full of stories.\nMake time for a little reading.\n0123456789  ABCDEFG\nSettings · Home · Back") \
    X(SETTINGS_FONT_APPLY, "应用", "Apply") \
    X(SETTINGS_FONT_UNABLE_TO_APPLY_TRY_AGAIN, "暂时无法应用，请重试", "Unable to apply. Try again.") \
    X(SETTINGS_FONT_UNABLE_TO_PREVIEW_TRY_AGAIN, "暂时无法预览，请重试", "Unable to preview. Try again.") \
    X(SETTINGS_FONT_NOT_ENOUGH_MEMORY_TRY_AGAIN_LATER, "内存暂不足，请稍后重试", "Not enough memory. Try again later.") \
    X(SETTINGS_FONT_SYSTEM_FONT, "系统字体", "System font") \
    X(SETTINGS_FONT_UNABLE_TO_READ_THE_FONT_LIST_TRY_AGAIN_LATER, "暂时无法读取字体列表，请稍后重试", "Unable to read the font list. Try again later.") \
    X(SETTINGS_FONT_AVAILABLE_FONTS, "可用字体", "Available fonts") \
    X(SETTINGS_FONT_OFFICIAL_GUIDE, "补全官方字体说明", "Official font guide") \
    X(SETTINGS_FONT_OPERATION_HELP, "操作说明", "Instructions") \
    X(SETTINGS_SCREEN_CALIBRATION, "屏幕校准", "Screen calibration") \
    X(SETTINGS_VCOM_CALIBRATION, "VCOM 校准值", "VCOM calibration") \
    X(SETTINGS_HAPTIC_SWITCH, "震动开关", "Haptic switch") \
    X(SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD, "保存失败，请检查 SD 卡", "Could not save. Check the SD card.") \
    X(SETTINGS_KEYS_SD_UNAVAILABLE_CHANGES_APPLY_TO_THIS_SESSION_ONLY, "SD 卡不可用，设置仅本次生效", "SD unavailable. Changes apply to this session only.") \
    X(SETTINGS_KEYS_ASSIGNMENTS_CHANGED_PLEASE_CHOOSE_AGAIN, "绑定已变化，请重新选择", "Assignments changed. Please choose again.") \
    X(SETTINGS_KEYS_ASSIGN_EXIT_STANDBY_TO_ANOTHER_PHYSICAL_KEY_FIRST, "请先将退出待机绑定到其它实体按键", "Assign exit standby to another physical key first.") \
    X(SETTINGS_KEYS_ASSIGN_POWER_OFF_TO_ANOTHER_KEY_FIRST, "请先将关机绑定到其它按键", "Assign power off to another key first.") \
    X(SETTINGS_KEYS_ASSIGN_ANYWAY, "仍然设置", "Assign anyway") \
    X(SETTINGS_KEYS_THIS_FUNCTION_IS_ALREADY_ASSIGNED_SHARE_IT, "功能已被其他按键使用，是否共用？", "This function is already assigned. Share it?") \
    X(SETTINGS_KEYS_LONG_PRESS, "长按", "Long press") \
    X(SETTINGS_KEYS_SHORT_PRESS, "短按", "Short press") \
    X(SETTINGS_KEYS_PAGE_FUNCTIONS, "局部功能", "Page functions") \
    X(SETTINGS_KEYS_GLOBAL_FUNCTIONS, "全局功能", "Global functions") \
    X(SETTINGS_KEYS_EXIT_STANDBY_REQUIRES_A_PHYSICAL_KEY_S_SHORT_PRESS_BOTTOM_KEYS_AN, "退出待机仅支持实体键短按，底部按键和长按不可设置。\n退出待机和关机须保留按键绑定。\n按住录音仅支持非电源键长按。\n更换必留功能前，先绑定其他按键。\n全局与局部功能可同时设置，适用页面优先执行局部功能，其他页面执行全局功能。\n再次选择可取消该功能，“不执行操作”清空当前短按或长按绑定。", "Exit standby requires a physical key's short press; bottom keys and long presses are unavailable.\nKeep bindings for exit standby and power off.\nHold to record requires a non-power key's long press.\nAssign a replacement before removing a required binding.\nGlobal and page functions can coexist. Page functions take priority on supported pages; other pages use the global function.\nSelect again to remove a function; No action clears this press assignment.") \
    X(SETTINGS_KEYS_FUNCTION_HELP, "功能说明", "Function help") \
    X(SETTINGS_KEYS_NOTE, "注意", "Note") \
    X(SETTINGS_KEYS_RESTORE_DEFAULT_SETTINGS, "恢复默认设置", "Restore default settings") \
    X(SETTINGS_KEYS_GESTURE_SWITCH, "手势开关", "Gesture switch") \
    X(SETTINGS_KEYS_GESTURE_RECOGNITION, "手势识别", "Gesture recognition") \
    X(SETTINGS_KEYS_CUSTOMIZATION_GUIDE, "功能自定义说明", "Customization guide") \
    X(SETTINGS_KEYS_NOTES_ON_CUSTOMIZING_KEY_FUNCTIONS, "一些按键自定义功能时需要注意的事项", "Notes on customizing key functions.") \
    X(SETTINGS_KEYS_CUSTOM_FUNCTIONS, "自定义功能", "Custom functions") \
    X(SETTINGS_KEYS_RESTORE_DEFAULTS, "恢复默认设置", "Restore defaults") \
    X(SETTINGS_KEYS_RESET_KEY_FUNCTIONS, "重置按键功能", "Reset key functions") \
    X(SETTINGS_LOG_LOG_SETTINGS, "日志设置", "Log settings") \
    X(SETTINGS_LOG_COLLECT_LOGS, "采集运行日志", "Collect logs") \
    X(SETTINGS_LOG_LOCAL_LOGS, "本地日志", "Local logs") \
    X(SETTINGS_LOG_LAST_UPDATED, "最近更新时间", "Last updated") \
    X(SETTINGS_LOG_LOG_ACTIONS, "日志操作", "Log actions") \
    X(SETTINGS_NOT_CONNECTED, "未连接", "Not connected") \
    X(SETTINGS_4G_SIGNAL, "信号", "Signal") \
    X(SETTINGS_WI_FI_SIGNAL, "Wi-Fi 信号", "Wi-Fi signal") \
    X(SETTINGS_NETWORK_INFORMATION, "网络信息", "Network information") \
    X(SETTINGS_PAGE_TURNER_SETTINGS, "翻页器设置", "Page turner settings") \
    X(SETTINGS_D_MIN, "%d 分钟", "%d min") \
    X(SETTINGS_ENGLISH, "简体中文", "English") \
    X(SETTINGS_CONNECTIONS, "连接", "Connections") \
    X(SETTINGS_DISPLAY, "显示", "Display") \
    X(SETTINGS_PREFERENCES, "使用偏好", "Preferences") \
    X(SETTINGS_SYSTEM, "系统", "System") \
    X(SETTINGS_KEYS_GESTURES, "按键与手势", "Keys & gestures") \
    X(SETTINGS_SCREEN, "屏幕", "Screen") \
    X(SETTINGS_PREPARING_NETWORK, "正在准备网络…", "Preparing network...") \
    X(SETTINGS_WI_FI_IS_OFF, "Wi-Fi 已关闭", "Wi-Fi is off.") \
    X(SETTINGS_WIFI_NETWORK_NAME, "网络名称", "Network name") \
    X(SETTINGS_WIFI_STATUS, "状态", "Status") \
    X(SETTINGS_WIFI_NOT_NEARBY, "未在附近", "Not nearby") \
    X(SETTINGS_WIFI_SIGNAL_STRENGTH, "信号强度", "Signal strength") \
    X(SETTINGS_WIFI_SECURITY, "安全性", "Security") \
    X(SETTINGS_WIFI_FORGET_NETWORK, "忘记网络", "Forget network") \
    X(SETTINGS_WIFI_SAVED_NETWORKS, "已保存的网络", "Saved networks") \
    X(SETTINGS_WIFI_OTHER_NETWORKS, "其它网络", "Other networks") \
    X(SETTINGS_WIFI_SCANNING_NEARBY_NETWORKS, "正在扫描附近网络…", "Scanning nearby networks...") \
    X(SETTINGS_WIFI_NO_NEARBY_NETWORKS, "未发现附近网络", "No nearby networks") \
    X(SETTINGS_TEST_MODES, "测试模式", "Test modes") \
    X(SETTINGS_SYSTEM_ACTIONS, "系统操作", "System actions") \
    X(COMMON_CONFIRM, "确认", "Confirm") \
    X(SETTINGS_FACTORY_RESET, "恢复出厂设置", "Factory reset") \
    X(SETTINGS_FACTORY_RESET_QUESTION, "恢复出厂设置并重启？", "Restore factory settings and restart?") \
    X(SETTINGS_FACTORY_RESET_NO_CARD, "SD 卡不可用，卡上文件无法清除。仍要恢复出厂设置并重启？", "SD card unavailable. Files on it will remain. Restore factory settings and restart?") \
    X(SETTINGS_FACTORY_RESETTING, "正在恢复设置…", "Restoring settings...") \
    X(SETTINGS_FACTORY_RESET_FAILED, "恢复未完成，请检查 SD 卡后重试", "Reset incomplete. Check the SD card and retry.") \
    X(BOOK_BOOKMARK_CANNOT_READ_BOOKMARKS, "无法读取书签文件", "Cannot read bookmarks") \
    X(BOOK_BOOKMARK_BOOKMARK_FILE_IS_DAMAGED, "书签文件损坏", "Bookmark file is damaged") \
    X(BOOK_BOOKMARK_BOOKMARK_VERIFICATION_FAILED, "书签文件校验失败", "Bookmark verification failed") \
    X(BOOK_BOOKMARK_UNSUPPORTED_BOOKMARK_FILE, "不支持的书签文件", "Unsupported bookmark file") \
    X(BOOK_BOOKMARK_THE_BOOK_HAS_CHANGED_ORIGINAL_BOOKMARKS_CANNOT_BE_LOCATED, "书籍已变更，原书签无法定位", "The book has changed. Original bookmarks cannot be located.") \
    X(BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_READ_BOOKMARKS, "内存不足，无法读取书签", "Not enough memory to read bookmarks") \
    X(BOOK_BOOKMARK_CANNOT_SAVE_BOOKMARKS_CHECK_THE_SD_CARD, "书签保存失败，请检查 SD 卡", "Cannot save bookmarks. Check the SD card.") \
    X(BOOK_BOOKMARK_NO_VALID_TEXT_POSITION, "无有效正文位置", "No valid text position") \
    X(BOOK_BOOKMARK_BOOKMARK_LIMIT_REACHED_256, "书签已满（最多256条）", "Bookmark limit reached (256)") \
    X(BOOK_BOOKMARK_NO_MORE_BOOKMARK_IDS_AVAILABLE, "书签编号已满", "No more bookmark IDs available") \
    X(BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_SAVE_BOOKMARKS, "内存不足，无法保存书签", "Not enough memory to save bookmarks") \
    X(BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_REMOVE_BOOKMARKS, "内存不足，无法移除书签", "Not enough memory to remove bookmarks") \
    X(SETTINGS_SYSTEM_FONT_APPLIED_SUCCESSFULLY, "系统字体应用成功", "System font applied successfully") \
    X(SETTINGS_OK, "确定", "OK") \
    X(SETTINGS_FONT_RESTORE_FAILED, "系统字体恢复失败，已使用默认字体。请检查 SD 卡和字体文件。", "Could not restore the system font. Using the default font. Check the SD card and font file.") \
    X(SETTINGS_KEYS_NO_ACTION, "不执行操作", "No action") \
    X(SETTINGS_KEYS_HELP_DO_NOTHING, "不执行操作。", "Do nothing.") \
    X(SETTINGS_KEYS_FULL_REFRESH, "全刷", "Full refresh") \
    X(SETTINGS_KEYS_HELP_REFRESH_THE_SCREEN_TO_CLEAR_GHOSTING, "全屏刷新一次，清除残影。", "Refresh the screen to clear ghosting.") \
    X(SETTINGS_KEYS_HELP_GO_BACK_ONE_LEVEL_OR_CLOSE_THE_DIALOG, "返回上一层或关闭当前弹窗。", "Go back one level or close the dialog.") \
    X(SETTINGS_KEYS_GO_TO_HOME, "回到首页", "Go to Home") \
    X(SETTINGS_KEYS_HELP_RETURN_TO_HOME, "回到系统首页。", "Return to Home.") \
    X(SETTINGS_KEYS_VOLUME_UP, "音量＋", "Volume up") \
    X(SETTINGS_KEYS_HELP_INCREASE_MEDIA_VOLUME, "增加媒体音量。", "Increase media volume.") \
    X(SETTINGS_KEYS_VOLUME_DOWN, "音量－", "Volume down") \
    X(SETTINGS_KEYS_HELP_DECREASE_MEDIA_VOLUME, "降低媒体音量。", "Decrease media volume.") \
    X(SETTINGS_KEYS_MAXIMUM_VOLUME, "最大音量", "Maximum volume") \
    X(SETTINGS_KEYS_HELP_SET_MEDIA_VOLUME_TO_MAXIMUM, "设为最大音量。", "Set media volume to maximum.") \
    X(SETTINGS_KEYS_MINIMUM_VOLUME, "最小音量", "Minimum volume") \
    X(SETTINGS_KEYS_HELP_SET_MEDIA_VOLUME_TO_MINIMUM, "设为最小音量。", "Set media volume to minimum.") \
    X(SETTINGS_KEYS_BRIGHTER, "前光调亮", "Brighter") \
    X(SETTINGS_KEYS_HELP_INCREASE_FRONTLIGHT_BRIGHTNESS, "提高前光亮度。", "Increase frontlight brightness.") \
    X(SETTINGS_KEYS_DIMMER, "前光调暗", "Dimmer") \
    X(SETTINGS_KEYS_HELP_DECREASE_FRONTLIGHT_BRIGHTNESS, "降低前光亮度。", "Decrease frontlight brightness.") \
    X(SETTINGS_KEYS_ENTER_STANDBY, "进入待机", "Enter standby") \
    X(SETTINGS_KEYS_HELP_PUT_THE_DEVICE_INTO_STANDBY, "让设备进入待机。", "Put the device into standby.") \
    X(SETTINGS_KEYS_EXIT_STANDBY, "退出待机", "Exit standby") \
    X(SETTINGS_KEYS_HELP_WAKE_THE_DEVICE_FROM_STANDBY, "退出待机，恢复使用。", "Wake the device from standby.") \
    X(SETTINGS_KEYS_TOGGLE_MUTE, "静音开关", "Toggle mute") \
    X(SETTINGS_KEYS_HELP_MUTE_OR_RESTORE_THE_PREVIOUS_VOLUME, "切换静音，关闭静音时恢复原音量。", "Mute or restore the previous volume.") \
    X(SETTINGS_KEYS_TOGGLE_FRONTLIGHT, "前光开关", "Toggle frontlight") \
    X(SETTINGS_KEYS_HELP_TURN_THE_FRONTLIGHT_OFF_OR_RESTORE_ITS_BRIGHTNESS, "切换前光，开启时恢复原亮度。", "Turn the frontlight off or restore its brightness.") \
    X(SETTINGS_KEYS_HELP_POWER_OFF_TURN_ON_WITH_THE_POWER_KEY, "关闭设备；再次开机使用电源键。", "Power off; turn on with the power key.") \
    X(SETTINGS_KEYS_HELP_GO_TO_THE_PREVIOUS_PAGE_HOLD_TO_REPEAT, "查看上一页，按住可连续翻页。", "Go to the previous page; hold to repeat.") \
    X(SETTINGS_KEYS_HELP_GO_TO_THE_NEXT_PAGE_HOLD_TO_REPEAT, "查看下一页，按住可连续翻页。", "Go to the next page; hold to repeat.") \
    X(SETTINGS_KEYS_OPEN_AI_APP, "快捷进入AI应用", "Open AI app") \
    X(SETTINGS_KEYS_HELP_OPEN_AI_FROM_HOME_OR_READING, "从首页或阅读页打开 AI 应用。", "Open AI from Home or reading.") \
    X(SETTINGS_KEYS_HOLD_TO_RECORD, "按住录音", "Hold to record") \
    X(SETTINGS_KEYS_HELP_HOLD_TO_SPEAK_ON_AN_AI_PAGE_RELEASE_TO_FINISH, "在 AI 页面按住说话，松开结束。", "Hold to speak on an AI page; release to finish.") \
    X(SETTINGS_KEYS_HELP_SHOW_OR_HIDE_SETTINGS_WHILE_READING_A_BOOK, "在正文中展开或收起阅读设置。", "Show or hide settings while reading a book.") \
    X(SETTINGS_KEYS_STOP_SPEAKING, "打断播报", "Stop speaking") \
    X(SETTINGS_KEYS_HELP_STOP_ASSISTANT_SPEECH_AND_RETURN_TO_IDLE, "停止助手当前播报，回到待命。", "Stop assistant speech and return to idle.") \
    X(SETTINGS_KEY_BOOT_KEY, "BOOT键", "BOOT key") \
    X(SETTINGS_KEY_POWER_KEY, "电源键", "Power key") \
    X(SETTINGS_KEY_VOLUME_UP_KEY, "音量加键", "Volume up key") \
    X(SETTINGS_KEY_VOLUME_DOWN_KEY, "音量减键", "Volume down key") \
    X(SETTINGS_KEY_BOTTOM_PREVIOUS_KEY, "底部上页键", "Bottom previous key") \
    X(SETTINGS_KEY_BOTTOM_NEXT_KEY, "底部下页键", "Bottom next key") \
    X(SETTINGS_KEY_HOME_KEY, "Home键", "Home key") \
    X(ASSISTANT_TO_DO_LIST, "记录待办", "To-do list") \
    X(ASSISTANT_ORGANIZE_IMPORTANT_THINGS_INTO_TASKS, "帮我把重要的事项整理成待办", "Organize important things into tasks") \
    X(ASSISTANT_TRAVEL_ASSISTANT, "旅游助手", "Travel assistant") \
    X(ASSISTANT_PLAN_FOOD_WEATHER_AND_TRANSPORT, "攻略、美食、天气、交通，一键规划", "Plan food, weather and transport") \
    X(ASSISTANT_EXPLORE_THE_WORLD, "探索世界", "Explore the world") \
    X(ASSISTANT_ASK_QUESTIONS_AND_DISCOVER_MORE, "解答各种疑问，探索未知", "Ask questions and discover more") \
    X(ASSISTANT_LET_S_CHAT, "陪伴聊天", "Let's chat") \
    X(ASSISTANT_RELAX_SHARE_FEELINGS_AND_PASS_THE_TIME, "放松交流、分享心情、打发时间", "Relax, share feelings and pass the time") \
    X(ASSISTANT_NE_AI, "网易AI", "NE AI") \
    X(ASSISTANT_BW_AI, "百问AI", "BW AI") \
    X(ASSISTANT_HOLD_TO_TALK, "长\n按\n对\n话", "Hold\nto talk") \
    X(ASSISTANT_HELLO_I_M_YOUR_AI_ASSISTANT, "你好，\n我是你的智能助手", "Hello,\nI'm your AI assistant") \
    X(ASSISTANT_HOW_CAN_I_HELP_YOU, "有什么可以帮你？", "How can I help you?") \
    X(COMMON_WIFI, "Wi-Fi", "Wi-Fi") \
    X(COMMON_CELLULAR_4G, "4G", "4G") \
    X(COMMON_VCOM, "VCOM", "VCOM") \
    X(FILES_PARENT, "上级目录", "Parent folder") \
    X(FILES_NEW_FOLDER, "新建文件夹", "New folder") \
    X(FILES_NAME_HINT, "名称", "Name") \
    X(FILES_RENAME, "重命名", "Rename") \
    X(FILES_MOVE, "移动", "Move") \
    X(FILES_MOVE_HERE, "移动到此处", "Move here") \
    X(FILES_LOADING, "载入中", "Loading") \
    X(FILES_SEARCH_HINT, "搜索文件和文件夹", "Search files and folders") \
    X(FILES_SEARCH_EMPTY, "未找到匹配的文件或文件夹", "No matching files or folders") \
    X(FILES_DELETE_SELECTED_CONFIRM_FMT, "确认删除所选的 %d 项？", "Delete the %d selected items?") \
    X(FILES_MOVE_RESULT_FMT, "已移动 %d 项\n同名跳过 %d 项\n失败 %d 项", \
      "Moved: %d\nSkipped (same name): %d\nFailed: %d") \
    X(FILES_SORTING, "正在排序，请等待操作结束...", "Sorting. Please wait for the operation to finish...") \
    X(FILES_SORT_TITLE, "排序方式", "Sort by") \
    X(FILES_SORT_NAME, "按名称", "Name") \
    X(FILES_SORT_MODIFIED, "按修改时间（新到旧）", "Modified time (newest first)") \
    X(FILES_SORT_TYPE, "按类型（扩展名）", "Type (extension)") \
    X(FILES_SORT_SIZE_DESC, "按文件大小（从大到小）", "File size (largest first)") \
    X(FILES_SORT_SIZE_ASC, "按文件大小（从小到大）", "File size (smallest first)") \
    X(FILES_NAME_INVALID, "文件名含无效字符", "File name contains invalid characters") \
    X(FILES_NAME_TOO_LONG, "文件名超过 246 字节，请缩短名称（中文通常占 3 字节）", "File name exceeds 246 bytes. Shorten it (a Chinese character usually uses 3 bytes).") \
    X(WORKBUDDY_TITLE, "WorkBuddy", "WorkBuddy")

// 构建时导出，网页及协议文案不进入固件运行时语言指针表。
#define LANG_EXTERNAL_LITERAL_LIST(X) \
    X(SD_UPLOAD_CONVERSION_HINT_EN, "\xEF\xBB\xBF" "Before uploading books and fonts, convert them with the tools at %s, then copy them into the corresponding SD folders. This can greatly improve book open efficiency and reading experience.\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_NO_LINK_EN, "\xEF\xBB\xBF" "Before uploading books and fonts, convert them with the appropriate tools, then copy them into the corresponding SD folders. This can greatly improve book open efficiency and reading experience.\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_ZH, "\xEF\xBB\xBF" "书籍和字体在上传前建议经过此网站 %s 的工具转换后再上传到SD对应目录中，可大幅提升书籍打开效率和阅读体验。\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_NO_LINK_ZH, "\xEF\xBB\xBF" "书籍和字体在上传前建议经过转换工具处理后再上传到SD对应目录中，可大幅提升书籍打开效率和阅读体验。\r\n") \
    X(VISION_PHOTO_UPLOAD_FAILED, "Photo upload failed / 照片上传失败，请重试") \
    X(VISION_SERVICE_NOT_CONFIGURED, "Vision service is not configured / 未配置视觉服务") \
    X(VISION_CAMERA_CAPTURE_UNAVAILABLE_RETRY, "Camera capture unavailable: retry / 无法拍摄，请重试") \
    X(VISION_NETWORK_IS_UNAVAILABLE, "Network is unavailable / 网络不可用，请重试") \
    X(VISION_CANNOT_CONNECT_TO_VISION_SERVICE, "Cannot connect to vision service / 无法连接视觉服务") \
    X(VISION_HTTP_ERROR, "Vision service HTTP error / 视觉服务 HTTP 错误: ") \
    X(VISION_RESPONSE_TOO_LARGE, "Vision response is too large / 视觉识别结果过长") \
    X(VISION_RESPONSE_FAILED, "Vision response failed / 未能获取视觉识别结果，请重试") \
    X(VISION_REQUEST_FAILED, "Vision request failed / 视觉请求失败，请重试") \
    X(MCP_TOOL_GET_DEVICE_STATUS, "Get the current device status, including audio, screen, battery and network.\n查询当前设备状态，包括音频、屏幕、电池和网络。") \
    X(MCP_TOOL_SET_SPEAKER_VOLUME, "Set speaker volume. Query device status first if the current volume is unknown.\n设置扬声器音量；当前音量未知时先查询设备状态。") \
    X(MCP_TOOL_SET_SCREEN_BRIGHTNESS, "Set screen brightness.\n设置屏幕亮度。") \
    X(MCP_TOOL_TAKE_PHOTO, "Take a photo and explain it when asked to see or identify something.\n拍照并识别画面，适用于查看或辨认眼前事物。") \
    X(MCP_TOOL_GET_SYSTEM_INFORMATION, "Get system information.\n获取系统信息。") \
    X(MCP_TOOL_REBOOT_THE_SYSTEM, "Reboot the system.\n重启设备。") \
    X(MCP_TOOL_DOWNLOAD_AND_INSTALL_FIRMWARE_THEN_REBOOT, "Download and install firmware, then reboot.\n下载并安装固件，完成后重启。") \
    X(MCP_ERROR_INVALID_TOOL_ARGUMENTS, "工具参数无效，请检查请求。Invalid tool arguments.") \
    X(MCP_ERROR_TOOL_EXECUTION_FAILED_PLEASE_RETRY, "工具执行失败，请重试。Tool execution failed. Please retry.")

// X(name, zh, en)
#define LANG_WEB_STRING_LIST(X) \
    X(WEB_FILEMAN_CLOUDZAO_FILE_MANAGER, "CloudZao文件管理", "CloudZao File Manager") \
    X(WEB_FILEMAN_SWITCH_THEME, "切换外观", "Switch theme") \
    X(WEB_FILEMAN_READING_SD_CARD_STATUS, "正在读取 SD 卡状态…", "Reading SD card status...") \
    X(WEB_FILEMAN_UPLOAD_FILES_TO_THEIR_DESIGNATED_FOLDERS, "需注意上传的文件需放在指定目录下", "Upload files to their designated folders") \
    X(WEB_FILEMAN_FONTS_TO_CONVERT, "待转换字体", "Fonts to convert") \
    X(WEB_FILEMAN_BOOKS, "书籍", "Books") \
    X(WEB_FILEMAN_WALLPAPERS, "壁纸", "Wallpapers") \
    X(WEB_FILEMAN_FONTS, "字体", "Fonts") \
    X(WEB_FILEMAN_AUTO_SORT, "自动分类", "Auto-sort") \
    X(WEB_FILEMAN_DETECT_FILE_TYPES_AND_UPLOAD_THEM_TO_THEIR_DESIGNATED_FOLDERS, "开启后自动识别文件后缀，上传时自动保存到对应目录", "Detect file types and upload them to their designated folders.") \
    X(WEB_FILEMAN_SELECTED_0, "已选 0 项", "Selected 0") \
    X(WEB_FILEMAN_FILE_NAME_CONTAINS_INVALID_CHARACTERS, "文件名含无效字符", "File name contains invalid characters") \
    X(WEB_FILEMAN_FILE_NAME_EXCEEDS_246_BYTES_SHORTEN_IT_A_CHINESE_CHARACTER_USUALL, "文件名超过 246 字节，请缩短名称（中文通常占 3 字节）", "File name exceeds 246 bytes. Shorten it (a Chinese character usually uses 3 bytes).") \
    X(WEB_FILEMAN_SAVE_PATH_IS_TOO_LONG_CHOOSE_A_FOLDER_CLOSER_TO_THE_ROOT, "保存路径过长，请选择更浅的目录", "Save path is too long. Choose a folder closer to the root.") \
    X(WEB_FILEMAN_OPERATION_INCOMPLETE, "操作未完成", "Operation incomplete") \
    X(WEB_FILEMAN_RELOAD, "重新加载", "Reload") \
    X(WEB_FILEMAN_ROOT_FOLDER, "根目录", "Root folder") \
    X(WEB_FILEMAN_UPLOAD_FILES, "上传文件", "Upload files") \
    X(WEB_FILEMAN_NEW_FOLDER, "新建文件夹", "New folder") \
    X(WEB_FILEMAN_FOLDER_NAME, "文件夹名称", "Folder name") \
    X(WEB_FILEMAN_FOLDER, "文件夹", "Folder") \
    X(WEB_FILEMAN_CREATE, "创建", "Create") \
    X(WEB_FILEMAN_DOWNLOAD, "下载", "Download") \
    X(WEB_FILEMAN_RENAME, "重命名", "Rename") \
    X(WEB_FILEMAN_MOVE_HERE, "移动到此处", "Move here") \
    X(WEB_FILEMAN_MOVE_TO, "移动到", "Move to") \
    X(WEB_FILEMAN_MOVE, "移动", "Move") \
    X(WEB_FILEMAN_LOADING, "载入中", "Loading") \
    X(WEB_FILEMAN_CANNOT_READ_FOLDER, "无法读取目录", "Cannot read folder") \
    X(WEB_FILEMAN_PARENT_FOLDER, "上级目录", "Parent folder") \
    X(WEB_FILEMAN_SAVE_TO, "保存到：", "Save to: ") \
    X(WEB_FILEMAN_SAVE_TO_2, "保存到", "Save to") \
    X(WEB_FILEMAN_CHOOSE_FILES, "选择文件", "Choose files") \
    X(WEB_FILEMAN_NO_MORE_FOLDERS, "已到底~", "No more folders") \
    X(WEB_FILEMAN_OPERATION_FAILED_REFRESH_TO_CHECK_THEN_RETRY, "操作失败，请刷新确认后重试", "Operation failed. Refresh to check, then retry.") \
    X(WEB_FILEMAN_WAIT_FOR_THE_UPLOAD_TO_FINISH_BEFORE_DOWNLOADING, "上传期间暂不支持下载，请完成后重试", "Wait for the upload to finish before downloading.") \
    X(WEB_FILEMAN_SELECTED, "已选 ", "Selected ") \
    X(WEB_FILEMAN_ITEMS, " 项", " items") \
    X(WEB_FILEMAN_THIS_FOLDER_IS_EMPTY, "当前为空目录", "This folder is empty") \
    X(WEB_FILEMAN_SD_CARD_FREE, "SD 卡剩余 ", "SD card free: ") \
    X(WEB_FILEMAN_NO_SD_CARD_INSERT_ONE_AND_REFRESH, "未检测到 SD 卡，请插卡后刷新", "No SD card. Insert one and refresh.") \
    X(WEB_FILEMAN_CANNOT_READ_SD_CARD_STATUS, "SD 卡状态读取失败：", "Cannot read SD card status: ") \
    X(WEB_FILEMAN_TRY_AGAIN, "请重试", "Try again") \
    X(WEB_FILEMAN_CANNOT_LOAD_FOLDER_REFRESH_TO_RETRY, "目录未能加载，请刷新重试", "Cannot load folder. Refresh to retry.") \
    X(WEB_FILEMAN_FOLDERS, " 个文件夹，", " folders, ") \
    X(WEB_FILEMAN_FILES, " 个文件", " files") \
    X(WEB_FILEMAN_SHOWING_THE_FIRST, "只列出前 ", "Showing the first ") \
    X(WEB_FILEMAN_SAVING_ON_DEVICE, "设备保存中", "Saving on device") \
    X(WEB_FILEMAN_COMPLETED, "已完成", "Completed") \
    X(WEB_FILEMAN_CANCELLED, "已取消", "Cancelled") \
    X(WEB_FILEMAN_FAILED, "失败", "Failed") \
    X(WEB_FILEMAN_NAME_CONFLICTS, "同名文件 · ", "Name conflicts · ") \
    X(WEB_FILEMAN_UPLOAD_HISTORY, "上传记录 ", "Upload history ") \
    X(WEB_FILEMAN_COMPLETED_2, "完成 ", "Completed ") \
    X(WEB_FILEMAN_FAILED_2, " · 失败 ", " · Failed ") \
    X(WEB_FILEMAN_CANCELLED_2, " · 取消 ", " · Cancelled ") \
    X(WEB_FILEMAN_CANCEL_REMAINING_UPLOADS, "取消剩余上传", "Cancel remaining uploads") \
    X(WEB_FILEMAN_CLEAR_HISTORY, "清除记录", "Clear history") \
    X(WEB_FILEMAN_THE_CURRENT_FILE_IS_BEING_SAVED_AND_CANNOT_BE_CANCELLED_QUEUED_UP, "当前文件正在设备保存，无法取消；可取消后续等待任务。", "The current file is being saved and cannot be cancelled. Queued uploads can be cancelled.") \
    X(WEB_FILEMAN_FILES_UPLOAD_AND_SAVE_IN_ORDER_KEEP_THIS_PAGE_IN_THE_FOREGROUND, "依次上传并保存，传输期间请保持页面在前台。", "Files upload and save in order. Keep this page in the foreground.") \
    X(WEB_FILEMAN_DEVICE_PROGRESS_UNAVAILABLE_RETRYING, "设备进度暂不可用，正在重试…", "Device progress unavailable. Retrying...") \
    X(WEB_FILEMAN_CAPACITY_CHECK_FAILED_TRY_AGAIN, "容量校验失败，请重试", "Capacity check failed. Try again.") \
    X(WEB_FILEMAN_UPLOADING, "上传中", "Uploading") \
    X(WEB_FILEMAN_UPLOAD_FAILED, "上传失败", "Upload failed") \
    X(WEB_FILEMAN_CAPACITY_CHECK_TIMED_OUT_CONNECT_TO_THE_DEVICE_HOTSPOT_OR_THE_WI, "容量检查超时，请确认已连接设备热点或传输页所示 WIFI 后重试", "Capacity check timed out. Connect to the device hotspot or the Wi-Fi shown on the transfer page and retry.") \
    X(WEB_FILEMAN_CANNOT_CONNECT_TO_THE_DEVICE_CONNECT_TO_ITS_HOTSPOT_OR_THE_WI_FI, "无法连接设备，请确认已连接设备热点或传输页所示 WIFI 后重试", "Cannot connect to the device. Connect to its hotspot or the Wi-Fi shown on the transfer page and retry.") \
    X(WEB_FILEMAN_NO_SD_CARD_INSERT_ONE_AND_RETRY, "未检测到 SD 卡，请插卡后重试", "No SD card. Insert one and retry.") \
    X(WEB_FILEMAN_CANNOT_READ_FREE_SPACE_TRY_AGAIN, "剩余容量读取失败，请重试", "Cannot read free space. Try again.") \
    X(WEB_FILEMAN_NOT_ENOUGH_SD_CARD_SPACE_NSELECTED_FILES, "SD 卡空间不足\\n所选文件：", "Not enough SD card space\\nSelected files: ") \
    X(WEB_FILEMAN_RESERVED_FOR_QUEUE, "，队列预留：", ", reserved for queue: ") \
    X(WEB_FILEMAN_FREE, "，剩余：", ", free: ") \
    X(WEB_FILEMAN_UPLOAD_HAS_NOT_STARTED_SELECT_FEWER_FILES_OR_FREE_UP_SPACE, "。本次未开始上传，请减少文件或清理空间。", ". Upload has not started. Select fewer files or free up space.") \
    X(WEB_FILEMAN_UPLOAD_TIMED_OUT_SAVE_RESULT_IS_UNKNOWN_RECONNECT_AND_REFRESH_THE, "上传超时，保存结果未知，请重新连接后刷新目录确认", "Upload timed out. Save result is unknown. Reconnect and refresh the folder to check.") \
    X(WEB_FILEMAN_UPLOAD_DISCONNECTED_SAVE_RESULT_IS_UNKNOWN_RECONNECT_AND_REFRESH, "上传连接中断，保存结果未知，请重新连接后刷新目录确认", "Upload disconnected. Save result is unknown. Reconnect and refresh the folder to check.") \
    X(WEB_FILEMAN_CANNOT_START_UPLOAD, "无法开始上传", "Cannot start upload") \
    X(WEB_FILEMAN_INVALID_DEVICE_UPLOAD_PROGRESS, "设备上传进度数据无效", "Invalid device upload progress") \
    X(WEB_FILEMAN_INVALID_DEVICE_UPLOAD_CHUNK, "设备上传分块无效", "Invalid device upload chunk") \
    X(WEB_FILEMAN_HEARTBEAT_TIMED_OUT_SAVE_RESULT_IS_UNKNOWN_RECONNECT_AND_REFRESH, "心跳超时，保存结果未知，请重新连接后刷新目录确认", "Heartbeat timed out. Save result is unknown. Reconnect and refresh the folder to check.") \
    X(WEB_FILEMAN_INVALID_DEVICE_RESPONSE_REFRESH_THE_FOLDER_TO_CHECK_THE_RESULT, "设备响应无效，请刷新目录确认结果", "Invalid device response. Refresh the folder to check the result.") \
    X(WEB_FILEMAN_UPLOAD_CONNECTION_FAILED_CHECK_THE_HOTSPOT_CONNECTION_AND_RETRY, "上传连接失败，请检查热点连接后重试", "Upload connection failed. Check the hotspot connection and retry.") \
    X(WEB_FILEMAN_SKIP_THIS_FILE_OR_CANCEL_AND_SHORTEN_ITS_NAME, "，请跳过或取消后缩短文件名。", ". Skip this file, or cancel and shorten its name.") \
    X(WEB_FILEMAN_KEEP_BOTH, "保留两份", "Keep both") \
    X(WEB_FILEMAN_NEW_FILE_WILL_BE_SAVED_AS, "新文件将保存为 ", "New file will be saved as ") \
    X(WEB_FILEMAN_REPLACE_ORIGINAL, "替换原文件", "Replace original") \
    X(WEB_FILEMAN_REPLACE_THE_ORIGINAL_AFTER_THE_NEW_FILE_IS_SAVED_SUCCESSFULLY, "新文件保存成功后替换原文件", "Replace the original after the new file is saved successfully") \
    X(WEB_FILEMAN_SKIP_FILE, "跳过此文件", "Skip file") \
    X(WEB_FILEMAN_KEEP_THE_ORIGINAL_ON_THE_DEVICE_AND_SKIP_THIS_UPLOAD, "保留设备上的原文件，不上传此文件", "Keep the original on the device and skip this upload") \
    X(WEB_FILEMAN_HOW_TO_HANDLE_NAME_CONFLICTS, "同名文件处理方式", "How to handle name conflicts") \
    X(WEB_FILEMAN_COLLAPSE_NAME_CONFLICTS, "收起同名文件处理", "Collapse name conflicts") \
    X(WEB_FILEMAN_NAME_CONFLICTS_2, "同名文件 ", "Name conflicts ") \
    X(WEB_FILEMAN_PENDING, "待处理 ", "Pending ") \
    X(WEB_FILEMAN_AN_ITEM_WITH_THIS_NAME_ALREADY_EXISTS_HERE, "此位置已有同名项目 · ", "An item with this name already exists here · ") \
    X(WEB_FILEMAN_ALSO_APPLY_TO_THE_REMAINING, "也应用于其余 ", "Also apply to the remaining ") \
    X(WEB_FILEMAN_CONFLICTING_FILES, " 个同名文件", " conflicting files") \
    X(WEB_FILEMAN_CANCEL_THIS_BATCH, "取消本次添加", "Cancel this batch") \
    X(WEB_FILEMAN_CONTINUE, "继续", "Continue") \
    X(WEB_FILEMAN_FINISH_THE_CURRENT_OPERATION_FIRST, "请先完成当前操作", "Finish the current operation first.") \
    X(WEB_FILEMAN_UNSUPPORTED_FILE_TYPE_CANNOT_AUTO_SORT_THIS_FILE, "文件类型不支持，此文件无法进行分类", "Unsupported file type. Cannot auto-sort this file.") \
    X(WEB_FILEMAN_CAPACITY_CHECK_FAILED, "容量校验失败", "Capacity check failed") \
    X(WEB_FILEMAN_FOLDER_LISTING_IS_INCOMPLETE_CHOOSE_ANOTHER_FOLDER_AND_RETRY, "目录列表不完整，请更换目录后重试", "Folder listing is incomplete. Choose another folder and retry.") \
    X(WEB_FILEMAN_FINISH_CHOOSING_FILES_OR_RESOLVING_NAME_CONFLICTS_FIRST, "请先完成文件选择或冲突处理", "Finish choosing files or resolving name conflicts first.") \
    X(WEB_FILEMAN_DELETE, "删除 ", "Delete ") \
    X(WEB_FILEMAN_ITEMS_2, " 项？", " items?") \
    X(WEB_FILEMAN_DESELECT, "取消选中 ", "Deselect ") \
    X(WEB_FILEMAN_FOLDERS_AND_ALL_THEIR_CONTENTS_WILL_BE_PERMANENTLY_DELETED_IF_DEL, "文件夹及全部子项将一并删除，无法恢复。中途失败时，已删除内容无法撤销。", "Folders and all their contents will be permanently deleted. If deletion fails partway through, deleted items cannot be restored.") \
    X(WEB_FILEMAN_DELETING, "正在删除", "Deleting") \
    X(WEB_FILEMAN_PROCESSING_SELECTED_ITEM, "处理所选项目 ", "Processing selected item ") \
    X(WEB_FILEMAN_KEEP_THIS_PAGE_IN_THE_FOREGROUND_AND_STAY_CONNECTED_DURING_DELETI, "请保持页面在前台，删除期间请勿断开设备。", "Keep this page in the foreground and stay connected during deletion.") \
    X(WEB_FILEMAN_SOME_ITEMS_WERE_NOT_DELETED, "部分项目未删除", "Some items were not deleted") \
    X(WEB_FILEMAN_OPERATION_FAILED, "操作失败", "Operation failed") \
    X(WEB_FILEMAN_THE_RESULT_IS_UNKNOWN_REFRESH_TO_CHECK, "。当前操作结果未知，请刷新确认。", ". The result is unknown. Refresh to check.") \
    X(WEB_FILEMAN_DELETION_INCOMPLETE, "删除未全部完成", "Deletion incomplete") \
    X(WEB_FILEMAN_DELETION_COMPLETE, "删除完成", "Deletion complete") \
    X(WEB_FILEMAN_DELETED, "已删除 ", "Deleted ") \
    X(WEB_FILEMAN_FILES_OR_FOLDERS_PROCESSED, " 个文件或文件夹，已处理 ", " files or folders; processed ") \
    X(WEB_FILEMAN_OK, "确定", "OK") \
    X(WEB_FILEMAN_REFRESH, "刷新", "Refresh") \
    X(WEB_FILEMAN_NEW, "新建", "New") \
    X(WEB_FILEMAN_RETRY, "重试", "Retry") \
    X(WEB_FILEMAN_UPLOAD, "上传", "Upload") \
    X(WEB_FILEMAN_DELETE_2, "删除", "Delete") \
    X(WEB_FILEMAN_CANCEL, "取消", "Cancel") \
    X(WEB_FILEMAN_TEXT, "。", ".")

static const WeatherPhenom kPhenoms[] = {
    {"00", "晴", "Sunny", "Clear"},
    {"01", "多云", "Cloudy", "Cloudy"},
    {"02", "阴", "Overcast", "Overcast"},
    {"03", "阵雨", "Shower", "Shower"},
    {"04", "雷阵雨", "Thundershower", "Thundershower"},
    {"05", "雷阵雨伴有冰雹", "Thundershower with hail", "Thundershower with hail"},
    {"06", "雨夹雪", "Sleet", "Sleet"},
    {"07", "小雨", "Light rain", "Light rain"},
    {"08", "中雨", "Moderate rain", "Moderate rain"},
    {"09", "大雨", "Heavy rain", "Heavy rain"},
    {"10", "暴雨", "Storm", "Storm"},
    {"11", "大暴雨", "Heavy storm", "Heavy storm"},
    {"12", "特大暴雨", "Severe storm", "Severe storm"},
    {"13", "阵雪", "Snow flurry", "Snow flurry"},
    {"14", "小雪", "Light snow", "Light snow"},
    {"15", "中雪", "Moderate snow", "Moderate snow"},
    {"16", "大雪", "Heavy snow", "Heavy snow"},
    {"17", "暴雪", "Snowstorm", "Snowstorm"},
    {"18", "雾", "Fog", "Fog"},
    {"19", "冻雨", "Ice rain", "Ice rain"},
    {"20", "沙尘暴", "Duststorm", "Duststorm"},
    {"21", "小到中雨", "Light to moderate rain", "Light to moderate rain"},
    {"22", "中到大雨", "Moderate to heavy rain", "Moderate to heavy rain"},
    {"23", "大到暴雨", "Heavy rain to storm", "Heavy rain to storm"},
    {"24", "暴雨到大暴雨", "Storm to heavy storm", "Storm to heavy storm"},
    {"25", "大暴雨到特大暴雨", "Heavy to severe storm", "Heavy to severe storm"},
    {"26", "小到中雪", "Light to moderate snow", "Light to moderate snow"},
    {"27", "中到大雪", "Moderate to heavy snow", "Moderate to heavy snow"},
    {"28", "大到暴雪", "Heavy snow to snowstorm", "Heavy snow to snowstorm"},
    {"29", "浮尘", "Dust", "Dust"},
    {"30", "扬沙", "Sand", "Sand"},
    {"31", "强沙尘暴", "Sandstorm", "Sandstorm"},
    {"32", "浓雾", "Dense fog", "Dense fog"},
    {"33", "龙卷风", "Tornado", "Tornado"},
    {"34", "弱高吹雪", "Weak high blow snow", "Weak high blow snow"},
    {"35", "轻雾", "Mist", "Mist"},
    {"49", "强浓雾", "Heavy dense fog", "Heavy dense fog"},
    {"53", "霾", "Haze", "Haze"},
    {"54", "中度霾", "Moderate haze", "Moderate haze"},
    {"55", "重度霾", "Severe haze", "Severe haze"},
    {"56", "严重霾", "Hazardous haze", "Hazardous haze"},
    {"57", "大雾", "Heavy fog", "Heavy fog"},
    {"58", "特强浓雾", "Extra-heavy dense fog", "Extra-heavy dense fog"},
    {"301", "雨", "Rain", "Rain"},
    {"302", "雪", "Snow", "Snow"},
};

enum class LangStringId : size_t {
#define LANG_ENUM(name, zh, en) name,
    LANG_STRING_LIST(LANG_ENUM)
#undef LANG_ENUM
        kCount,
};

static constexpr size_t kLangStringCount = static_cast<size_t>(LangStringId::kCount);

static const char* const kLangZh[kLangStringCount] = {
#define LANG_ZH(name, zh, en) zh,
    LANG_STRING_LIST(LANG_ZH)
#undef LANG_ZH
};

static const char* const kLangEn[kLangStringCount] = {
#define LANG_EN(name, zh, en) en,
    LANG_STRING_LIST(LANG_EN)
#undef LANG_EN
};

const char* LangCode = LANG_DEFAULT_CODE;

const char* LangBookHomeLabel(bool chinese) {
    const size_t index = static_cast<size_t>(LangStringId::BOOK_TOC_HOME);
    return chinese ? kLangZh[index] : kLangEn[index];
}

#define LANG_DECL(name, zh, en) const char* LangString_##name = "";
LANG_STRING_LIST(LANG_DECL)
#undef LANG_DECL

static const char* LangNormalizeCode(const char* code) {
    if (code != nullptr && std::strcmp(code, "zh-CN") == 0) {
        return "zh-CN";
    }
    return "en-US";
}

static const char* const* LangLiteralsFor(const char* code) {
    if (code != nullptr && std::strcmp(code, "zh-CN") == 0) {
        return kLangZh;
    }
    return kLangEn;
}

static const char** const kLangTargets[] = {
#define LANG_TARGET(name, zh, en) &LangString_##name,
    LANG_STRING_LIST(LANG_TARGET)
#undef LANG_TARGET
};

static_assert(sizeof(kLangTargets) / sizeof(kLangTargets[0]) == sizeof(kLangZh) / sizeof(kLangZh[0]));
static_assert(sizeof(kLangTargets) / sizeof(kLangTargets[0]) == sizeof(kLangEn) / sizeof(kLangEn[0]));

static void LangApplyLiterals(const char* const* literals) {
    for (size_t i = 0; i < sizeof(kLangTargets) / sizeof(kLangTargets[0]); ++i) {
        *kLangTargets[i] = literals[i];
    }
}

static void LangPersistTask(void*) {
    unsigned failures = 0;
    for (;;) {
        const char* code;
        {
            std::lock_guard<std::mutex> lock(s_language_persist_mutex);
            code = s_pending_language;
        }
        bool saved = false;
        try {
            Settings settings(kBoardUiNvsNamespace, true);
            const bool written = settings.SetString("language", code);
            saved = settings.Commit() && written;
        } catch (const std::bad_alloc&) {
            ESP_LOGE(TAG, "operation=save_language stage=allocate result=no_memory");
        }
        {
            std::lock_guard<std::mutex> lock(s_language_persist_mutex);
            if (code != s_pending_language) {
                failures = 0;
                continue;
            }
            if (saved) {
                s_pending_language = nullptr;
            }
            if (saved || ++failures >= 3) {
                s_language_writer = false;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(250 * failures));
    }
}

const char* LangCurrent() {
    return LangCode;
}

bool LangSetLanguage(const char* code, bool persist) {
    const char* normalized = LangNormalizeCode(code);
    const bool changed = (LangCode == nullptr) || (std::strcmp(LangCode, normalized) != 0);
    LangApplyLiterals(LangLiteralsFor(normalized));
    LangCode = normalized;
    if (persist) {
        std::lock_guard<std::mutex> lock(s_language_persist_mutex);
        s_pending_language = normalized;
        if (!s_language_writer) {
            s_language_writer = true;
            if (!TaskExecutor::Schedule([] { LangPersistTask(nullptr); }, TaskDomain::Storage)) {
                s_language_writer = false;
                ESP_LOGE(TAG, "operation=save_language stage=create_task result=no_memory; RAM retained");
            }
        }
    }
    return changed;
}

void LangInitFromNvs() {
    Settings settings(kBoardUiNvsNamespace, false);
    const std::string saved = settings.GetString("language", "");
    if (saved.empty()) {
        LangSetLanguage(LANG_DEFAULT_CODE, false);
    } else {
        LangSetLanguage(saved.c_str(), false);
    }
}

struct LangStaticInit {
    LangStaticInit() {
        LangSetLanguage(LANG_DEFAULT_CODE, false);
    }
};
static LangStaticInit g_lang_static_init;


bool WeatherCodeKnown(const char* code) {
    if (code == nullptr || code[0] == '\0') {
        return false;
    }
    for (const auto& p : kPhenoms) {
        if (std::strcmp(p.code, code) == 0) {
            return true;
        }
    }
    return false;
}

const char* WeatherMapTextToCode(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return nullptr;
    }
    for (const auto& p : kPhenoms) {
        if (std::strcmp(text, p.zh) == 0 || std::strcmp(text, p.en_day) == 0 || std::strcmp(text, p.en_night) == 0) {
            return p.code;
        }
    }
    return nullptr;
}

const WeatherPhenom* WeatherFindPhenom(const char* code) {
    if (code == nullptr || code[0] == '\0') {
        return nullptr;
    }
    for (const auto& p : kPhenoms) {
        if (std::strcmp(p.code, code) == 0) {
            return &p;
        }
    }
    return nullptr;
}
