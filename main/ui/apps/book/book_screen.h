#pragma once

#include "lvgl.h"

// 阅读应用：首页（继续阅读 / 时长 / 已看完 / 我的书架 / 最近阅读两本）→ 书架网格 → 详情 → 正文。
// 封面：同步读取 .a2l8/旧 .a2i1；无旁路则占位，后台抽内嵌并回写 .a2l8 后刷槽（列表串行，避免卡顿）。
// 正文「正在打开」统一承担 BookSession::Open；成功后回写书名/作者，并可补写 EPUB/.ebook 旁路。
// 正文：默认无顶栏；点九宫格「菜单」分区唤出底部悬浮排版卡片（盖正文，不挤开内容）；
// 卡片：字体列表点选 / 长按多选批量移除（多选时标题下多出操作行，▲▼ 仍翻页）、边距行距 ±、底栏信息多选（章节名/百分比进度/页码/时间/电量）、下划线关/实/虚、底栏「目录」「触摸分区」；点正文空白或 vk 收起；
// 单击正文菜单区：显示顶部状态栏及前光面板；横竖屏同时显示底部阅读时长、进度和四项操作，再点正文收起。
// 横屏点击底部任一项自动收起前光；竖屏目录/书签、方向切换、TTF 导入和触摸分区配置也自动收起。
// 目录：卡片「目录」进整页（封面+书名顶下移 12px 最多三行省略+作者贴底上移 12px 单行省略，未知显示「未知」+章节列表）；
// 改排版：先准备当前正文锚点的预览，再后台重排当前阅读章节；无目录 TXT 仅逐页读取。
// 正文打开成功后累计阅读秒（墙钟），退出与约 45s checkpoint 写入 settings/books 中的 .pos（POS4：正文锚点、终身及当日时长）；
// 进待机停钟，退出待机若仍在正文则恢复。
// 书籍推送同步在「传输」应用；本应用仅本地书库阅读。
// 导航约定：阅读首页为应用根；短按 vk_home：正文→详情→（书架或首页）→系统首页；
// 长按 vk_home：交默认策略一键回系统首页（不进百问）；vk_prev 子系统内退一级；
// 首页 fallthrough 回系统首页；书架长按 prev/next 翻网格页；
// 目录/正文长按 prev/next 自按下起每 1s ±10 页；正文音量+=上一页、音量-=下一页（含长按连翻）。
// 字体 / 行距 / 边距 / 底栏字段 / 下划线偏好由正文悬浮排版卡片写入 NVS；设置卡 vk_prev 在字体多选时先取消批量。
class BookScreen {
public:
    /** @brief 创建阅读应用根页 */
    static lv_obj_t* Create();

    /** @brief 直接续读最近书籍，无有效记录时返回阅读首页 */
    static lv_obj_t* CreateLatest();

    /** @brief 在内部 RAM 栈的启动线程读取并消费关机续读记录 */
    static bool LoadBootResume();

    /** @brief SD 就绪后恢复关机前的阅读页，无有效书籍时返回主页 */
    static lv_obj_t* CreateBootResume();

    /** @brief 持有 UI 锁时暂停阅读并保存关机状态，完成后返回 true */
    static bool PreparePowerOff();

    /** @brief 正文沉浸阅读中（目录/设置浮层除外）；音量键作翻页 */
    static bool IsReadingActive();

    /** @brief 在正文屏（含目录/设置浮层）；阅读灰 AA 刷屏用 */
    static bool IsReadScreenActive();

    /** @brief 虚拟键覆盖：注册到 VkKey_AttachScreen.on_key，返回 true 表示已消费 */
    static bool OnVkKey(const char* key_name);

    /** @brief 执行正文、目录或书架纯翻页，首尾边界不触发返回或全局回退。 */
    static bool OnPageKey(const char* key_name, bool long_press);

    /** @brief BOOT 短按：正文切换悬浮排版卡片；其余页面不消费 */
    static bool OnBootClick();

    /**
     * @brief BOOT 长按：进百问（正文先落盘并释放 session）；盖板 vk_home 长按不进百问
     * @note 盖板 prev/next 长按：书库/目录/正文自按下起每 1s ±10 页，松手停止
     */
    static bool OnBootLongPress();

    /** @brief 虚拟键长按；返回 true 表示已消费 */
    static bool OnVkKeyLongPress(const char* key_name);

    /** @brief 虚拟键抬起；返回 true 表示已消费 */
    static bool OnVkKeyPressUp(const char* key_name);

    /** @brief 进入待机：停钟并取消后台工作，完成后异步关闭资源。 */
    static void OnEnterStandby();

    /** @brief 唤醒后等待旧任务退出，再恢复资源、计时及未完成编排。 */
    static void OnResumeFromStandby();

    /** @brief UI Tick 非阻塞检查待机收尾，任务结束后关闭资源或恢复编排。 */
    static void PollStandbyWork();
};
