#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int x;        // 逻辑竖屏 X
    int y;        // 逻辑竖屏 Y
    int raw_x;    // 芯片原始 X
    int raw_y;    // 芯片原始 Y
    int start_x;  // 本轮按下起点的逻辑竖屏 X
    int start_y;  // 本轮按下起点的逻辑竖屏 Y
    uint32_t context; // 与该次按压对应的早震状态
} touch_input_point_t;

typedef struct {
    bool ok;
    uint32_t samples, read_errors, irqs;
    int last_error, raw_x, raw_y, irq_level, pause_depth;
} touch_input_stats_t;
touch_input_stats_t touch_input_stats(void);

typedef enum {
    TouchInputSampleReleased,  // 正常抬起
    TouchInputSamplePressed,   // 按下或移动，坐标有效
    TouchInputSampleCancelled, // 读取异常，取消当前手势
} touch_input_sample_state_t;

/**
 * @brief 交付触摸按下、抬起或采样失败的取消事件
 * @return 与该次按压关联的反馈状态，抬起及取消时返回零
 * @note 在 touch_feed 任务调用，可做盖板键；勿长时间占 I2C/LVGL
 */
typedef uint32_t (*touch_input_sample_cb_t)(touch_input_sample_state_t state, int raw_x, int raw_y, int lx, int ly);

/**
 * @brief 复位并探测 FT6336U；GPIO5 下降沿中断 + 独立 feed 任务
 * @return true 芯片有应答
 */
bool touch_input_init(void);

/**
 * @brief 注册采样回调（可空）；盖板键 / 早震等挂这里
 */
void touch_input_set_sample_cb(touch_input_sample_cb_t cb);

/**
 * @brief 读屏内触点（无 I2C；由 feed 更新）
 * @return true 应报 PRESSED（含队列中的历史按压）
 * @note 按下与松手均返回本轮起点及最新坐标；按下与抬起按采样顺序交付，连续移动合并
 */
bool touch_input_read(touch_input_point_t* out);

/**
 * @brief 是否还有未交付的触摸事件
 */
bool touch_input_has_pending_edges(void);

/** @brief 丢弃旧页面触摸事件，当前按住时等待物理抬起再接纳新手势 */
void touch_input_discard_pending(void);

/**
 * @brief 供 indev：标记盖板键占用，屏内点不喂 LVGL
 */
void touch_input_set_ui_suppress(bool suppress);

/**
 * @brief 暂停/恢复 touch_feed（待机 Park/GC16 与浅睡前；对齐 397 PauseStandbyBackgroundWork）
 * @note 保留已采样的 press/release；恢复后继续交付，避免刷屏吞掉点击
 */
void touch_input_set_feed_paused(bool paused);

/**
 * @brief 触控芯片是否已探测成功
 */
bool touch_input_ok(void);

#ifdef __cplusplus
}
#endif
