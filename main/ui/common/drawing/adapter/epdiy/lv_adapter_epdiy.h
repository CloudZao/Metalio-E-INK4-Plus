/**
 * @brief EPDiy + LVGL9 真刷：产品首页 / 百问钩子
 */
#pragma once

#include <chrono>
#include <atomic>
#include <esp_timer.h>
#include "ui/common/drawing/display.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"

struct EpdStatusBar;

/**
 * @brief EPDiy + LVGL9：默认 I1，内容按需 L8 灰度渲染；转发百问 SetChatMessage / 状态栏
 */
class LvAdapterEpdiy : public Display {
public:
    /** @brief 当前适配器单例（Board Display 即本类） */
    static LvAdapterEpdiy* Instance();

    /** @brief LVGL 已初始化并可刷屏 / lv_async */
    bool IsReady() const {
        return lvgl_ready_;
    }

    /** @brief 抢 LVGL 递归锁（供 ScreenLvAsync 等非 DisplayLockGuard 路径） */
    bool LockUi(int timeout_ms) {
        return Lock(timeout_ms);
    }

    /** @brief 释放 LVGL 递归锁 */
    void UnlockUi() {
        Unlock();
    }

    /** @brief 初始化 LVGL、资源及字库，建立启动界面。 */
    bool Init(bool cellular_hardware);

    /** @brief 在 UI 上下文轮询输入、后台完成结果和 LVGL 定时器。 */
    void Tick();

    /** @brief 标记系统准备完成 */
    void SetSystemReady();

    /** @brief 强制 GC16 全刷当前帧 */
    void FullRefresh();

    /** @brief 流式刷新期间抑制周期性 GC16（仅 DU） */
    void SetStreamPaintMode(bool on);

    /** @brief 状态栏标题前缀（如百问会话名）；空则清除 */
    void SetStatusTitlePrefix(const char* prefix);

    /**
     * @brief 从 resources mmap 取资源指针
     * @return true 找到
     */
    bool TryGetResource(const char* name, const uint8_t** mem, size_t* size) const;

    /** @brief 更新状态栏文案并缓存正文，供通知结束后恢复。 */
    void SetStatus(const char* status) override;

    /** @brief 显示临时状态栏通知，duration_ms 指定持续时间。 */
    void ShowNotification(const char* notification, int duration_ms = 3000) override;

    /**
     * @brief 显示低电关机顶部提示，等待物理刷新并保留三秒；失败返回 false
     * @param low_voltage true 显示低电压提示，false 显示电量耗尽提示
     */
    bool ShowLowBatteryShutdownNotice(bool low_voltage);

    /** @brief 将会话消息转交百问页面处理。 */
    void SetChatMessage(const char* role, const char* content) override;

    /** @brief 在百问页面显示情绪状态。 */
    void SetEmotion(const char* emotion) override;

    /** @brief 刷新当前绑定的网络、静音、电池和空闲状态控件。 */
    void UpdateStatusBar(bool update_all = false) override;

    /** @brief 绑定当前页状态栏控件 */
    void BindStatusBar(lv_obj_t* status_label, lv_obj_t* notification_label, lv_obj_t* network_label,
                       lv_obj_t* battery_label, lv_obj_t* battery_pct_label, lv_obj_t* mute_label);

    /** @brief 获取当前绑定的状态栏标签，供临时面板关闭时恢复绑定 */
    EpdStatusBar GetBoundStatusBar() const;

    /**
     * @brief 兼容 397 BindStatusWidgets 参数序
     * @note network, mute, battery, status, notification, low_battery_popup[, battery_pct]
     */
    void BindStatusWidgets(lv_obj_t* network, lv_obj_t* mute, lv_obj_t* battery, lv_obj_t* status,
                           lv_obj_t* notification, lv_obj_t* /*low_battery_popup*/, lv_obj_t* battery_pct = nullptr) {
        BindStatusBar(status, notification, network, battery, battery_pct, mute);
    }

    /** @brief 下一帧强制 GC16（仅打标，不同步 lv_refr_now，避免阅读首帧嵌套全刷打满 CPU） */
    void RequestFullOnNextCommit();

    /** @brief 下一帧强制 GC16 全刷（对齐 397 RequestNextFullRefresh） */
    void RequestNextFullRefresh() {
        RequestFullOnNextCommit();
        FullRefresh();
    }

    /** @brief 进待机：只攒 FB 不上墨，随后 Park 全刷清理并推白显示画面。 */
    void BeginStandbyEnterPaint();

    /** @brief 按配置保存叠图底图；在待机页面改变方向和内容之前调用。 */
    void PrepareWallpaperOverlay();

    /** @brief 待机定格：冻结 LVGL 绘制及 flush，先全刷白屏再推白上屏，成功返回 true。 */
    bool ParkEpdForStandby();

    /** @brief 退出待机：解冻；下一帧先全刷白屏，再推白恢复界面。 */
    void WakeEpdFromStandby();

    /** @brief 下一帧实际落墨后再恢复前光（配合退出待机） */
    void RequestRestoreFrontlightAfterCommit();

    /** @brief 待机期间暂停 touch_feed（对齐 397，避免刷屏误报触摸） */
    void PauseStandbyBackgroundWork();

    /** @brief 退出待机恢复 touch_feed */
    void ResumeStandbyBackgroundWork();

    /**
     * @brief 显示关机叠图或全屏壁纸，完成物理刷新后冻结提交
     * @return 画面刷新成功返回 true，失败时调用方不得断电
     * @note 可在非 LVGL 任务调用（持内部锁）
     * @note 叠图失败时保留原界面；全屏模式按 NVS、内置图、默认图、关机文案依次回退
     */
    bool ShowPoweredOffScreen();

    /** @brief 关机准备失败后恢复界面输入和刷新，须在界面上下文调用。 */
    void CancelPowerOff();

    /** @brief 关机前 Deep Sleep（S31：刷图后由 PWR_KEY 硬断，暂无独立 deep sleep） */
    void SleepEpdForPowerOff() {}

    /** @brief 触摸复位后踢 indev（S31 无 esp_lv_adapter 路径） */
    void KickTouchInput() {}

    /** @brief 冻结或恢复 LVGL 绘制及 LVGL→EPD flush */
    void FreezeFlush(bool on);

protected:
    bool Lock(int timeout_ms = 0) override;
    void Unlock() override;

private:
    std::atomic<bool> system_ready_pending_{false};  // 板级就绪通知，由 Tick 完成启动收尾
    bool powering_off_ = false;                      // UI 锁保护：关机保存期间停止接受新输入
    lv_obj_t* (*boot_resume_factory_)() = nullptr; // 系统就绪后创建恢复页，不识别具体应用

    /** @brief 写 status 文案（含前缀）并缓存，供通知结束后恢复 */
    void ApplyStatusTextLocked(const char* status);

    /** @brief 换页重绑后立刻灌缓存（电量%/图标/静音/时钟），避免先空再刷 */
    void RestoreStatusWidgetsLocked();

    bool lvgl_ready_ = false;
    lv_obj_t* status_label_ = nullptr;
    lv_obj_t* notification_label_ = nullptr;
    lv_obj_t* network_label_ = nullptr;
    lv_obj_t* battery_label_ = nullptr;
    lv_obj_t* battery_pct_label_ = nullptr;
    lv_obj_t* mute_label_ = nullptr;
    char status_title_prefix_[32] = {};
    char status_body_cache_[64] = {};
    char battery_pct_cache_[8] = {};  // 如「100%」；与 397 一致跨页保留
    int battery_level_cache_ = -1;
    const char* battery_icon_ = nullptr;
    const char* network_icon_ = nullptr;
    bool network_busy_status_ = false;
    char status_before_network_[64] = {};
    bool muted_ = false;
    esp_timer_handle_t notification_timer_ = nullptr;
    std::chrono::system_clock::time_point last_status_update_time_{};
};
