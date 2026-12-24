#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include "sysmgmt/power/policy/power_policy.h"
#include "infra/tasks/task_create.h"
#include "boards/common/display/epdiy/epd_highlevel.h"
#include "boards/common/display/epdiy/epdiy.h"
#include "boards/common/display/epdiy/waveforms/my_waveform.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "boards/common/bus/flash_access.h"
#include "boards/common/display/epdiy/panel/epd_board_adapter.h"
#include "boards/common/display/frontlight.h"
#include "boards/common/input/touch/ft6336u/touch_input.h"
#include "boards/common/power/power_hw.h"
#include "boards/common/storage/sd_log_writer.h"
#include "infra/storage/settings.h"
#include "epd_panel.h"
#include "ui/common/drawing/display.h"
#include "ui/common/drawing/display_orient.h"
#include "ui/common/drawing/font/font_loader.h"
#include "ui/common/drawing/rendering/epd_page_transition.h"
#include "ui/common/drawing/rendering/epd_prepare.h"
#include "ui/common/drawing/rendering/epd_reader_aa.h"
#include "sysmgmt/update/update_presentation.h"
#include "config.h"

extern "C" {
#include "boards/common/display/epdiy/output_lcd/lcd_driver.h"
}
#if defined(CONFIG_IDF_TARGET_ESP32S31)
extern "C" bool epd_pixel_order_selftest(void);
#endif

static constexpr const char* TAG = "EpdRefresh";
enum class EpdRefreshPageDraw { None, Binary, Gray };

struct EpdRefreshGrayRefresh {
    bool reader_aa = false;
    bool reuse_change_analysis = false;  // 复用物理基准未变化时已有的模式判断
    bool* deferred_by_navigation = nullptr; // 仅普通补充帧可在更新物理基准前撤回
    uint32_t navigation_at_dequeue = 0; // 检查已被目标页提交清除的导航请求
};

static uint8_t *render_fb, *pending_fb, *effect_fb;
static uint8_t* effect_source_fb;
static EpdRippleColumn* ripple_columns;
static size_t fb_bytes;
static SemaphoreHandle_t mailbox;
static TaskHandle_t worker;
static std::atomic<int> refresh_profile{BOARD_REFRESH_PROFILE_DEFAULT};
static std::atomic<int> full_refresh_count{BOARD_DISPLAY_PARTIALS_PER_FULL};
static std::atomic<bool> save_screen_settings{false};
static constexpr int kBlackDepthMv[] = {1200, 1600, 2000};  // 原黑色深度三档电压绝对值，毫伏
static std::atomic<int> black_depth{0};
static std::atomic<bool> save_black_depth{false};
static std::atomic<bool> black_depth_fallback{false};  // 开机读取失败后才启用旧档位
static std::atomic<int> requested_vcom{0};             // 0 表示尚未取得有效校准值
static std::atomic<int> applied_vcom{0};
static bool pending_full, pending_stream, pending_light, pending_reader_aa;
static bool pending_details; // 由邮箱锁保护，切页提交覆盖旧页的补充内容
static std::atomic<bool> navigation_pending{false}; // 交接期间保留旧页提交，等待目标页覆盖
static std::atomic<bool> content_change{false}; // 同屏切换由下一次内容提交完成交接
static std::atomic<uint32_t> navigation_generation{0}; // 每次提交导航意图递增
static bool panel_powered = false;  // Worker-owned; retained only across a page animation.
static bool pending_scroll = false, pending_scroll_settle = false;
static std::atomic<bool> ui_scrolling{false}, next_scroll_settle{false};
static int pending_turn;
static int pending_orient = 0;
static uint32_t submitted;
static uint32_t drawing_sequence;  // 仅刷新任务写入，用于关联一次提交中的多次绘制
static std::atomic<uint32_t> completed{0}, updates{0}, errors{0}, coalesced{0}, last_ms{0};
static int completed_error; // 由邮箱锁保护，与刷新完成序号同时发布
static std::atomic<int> last_error{0}, last_mode{0}, partials{0}, effect{1}, next_turn{0};
// Testing an animation must not enable it for ordinary book navigation.
static std::atomic<int> screen_effect{static_cast<int>(EpdEffect::None)};
static std::atomic<int> reader_effect{static_cast<int>(EpdEffect::None)};
static constexpr unsigned kScreenChange = 1;
static constexpr unsigned kFullGc = 2;
static constexpr unsigned kBlackEqualize = 4;
static std::atomic<unsigned> next_screen_change{0};
static unsigned pending_screen_change = 0;
static int64_t pending_at = 0;
static std::atomic<bool> busy{false}, test_active{false}, stop_test{false};
static std::atomic<unsigned> render_owner{0};              // 0 为空闲，1 为 UI 构建/绘制，2 为物理更新。
static std::atomic<bool> panel_requested{false};           // 更新任务等待交接时阻止新的 UI 绘制。
static std::atomic<TaskHandle_t> ui_render_task{nullptr};  // UI 构建/绘制区所属任务。
static unsigned ui_render_depth;                           // 仅所属任务访问，最外层结束后才归还物理更新权限。

class EpdRefreshPanelRenderGuard {
public:
    EpdRefreshPanelRenderGuard() {
        panel_requested.store(true, std::memory_order_release);
        unsigned expected = 0;
        while (!render_owner.compare_exchange_weak(expected, 2, std::memory_order_acq_rel)) {
            expected = 0;
            vTaskDelay(1);
        }
        panel_requested.store(false, std::memory_order_release);
    }

    ~EpdRefreshPanelRenderGuard() {
        render_owner.store(0, std::memory_order_release);
    }
};

static std::atomic<uint32_t> cancel_generation{0};
static std::atomic<uint32_t> tests_submitted{0}, tests_completed{0}, test_ms{0}, test_frames{0};
static std::atomic<int> test_mode{0};

struct EpdRefreshTestJob {
    EpdPattern pattern;
    int mode;
    bool clean;
    int repeats;
    uint32_t generation, sequence;
};

static EpdRefreshTestJob test_job{};
static bool test_pending;
static int pattern = -1;  // Worker-owned. Test patterns survive status-bar updates.
static int pattern_mode = MODE_GC16;
static int pattern_phase;
static bool state_unknown;
static bool gray_on_panel;         // Worker-owned: native gray must not become a new baseline.
static bool startup_frame = true;  // 首帧同步初始化白边，刷新方式遵循屏幕设置

static void KeepWhiteBorder(uint8_t* fb) {
    constexpr int border = DISPLAY_WHITE_BORDER_PIXELS;
    const int row_bytes = epd_width() / 2;
    for (int y = 0; y < epd_height(); ++y) {
        uint8_t* row = fb + y * row_bytes;
        if (y < border || y >= epd_height() - border) {
            memset(row, 255, row_bytes);
        } else {
            memset(row, 255, border / 2);
            memset(row + row_bytes - border / 2, 255, border / 2);
        }
    }
}

static __attribute__((noinline)) void Put(uint8_t* fb, int x, int y, int color) {
    uint8_t& v = fb[y * (epd_width() / 2) + x / 2];
    v = x & 1 ? (v & 15) | (color << 4) : (v & 240) | color;
}

static __attribute__((noinline, noclone)) void PatternLabel(
    uint8_t* fb, const char* text, int x, int y, int size, bool grayscale = false) {
    for (const char* c = text; *c; ++c) {
        GlyphInfo g{};
        if (!get_glyph(*c, size, 2, &g)) {
            continue;
        }
        for (int gy = 0; gy < g.height; ++gy) {
            for (int gx = 0; gx < g.width; ++gx) {
                const int n = gy * g.width + gx;
                if (n / 4 >= g.bmp_len) {
                    continue;
                }
                const int coverage = (g.bitmap[n / 4] >> (6 - 2 * (n & 3))) & 3;
                const int lx = x + g.x_offset + gx, ly = y + gy;
                if (lx >= 24 && lx < DISPLAY_CONTENT_W - 24 && ly >= 540 && ly < 1090) {
                    Put(fb, ly + DISPLAY_CONTENT_TOP_INSET, DISPLAY_WIDTH - 1 - (lx + DISPLAY_CONTENT_LEFT_INSET),
                        grayscale ? 15 - coverage * 5 : (coverage >= 2 ? 0 : 15));
                }
            }
        }
        x += g.advance;
    }
}

static void Pattern(uint8_t* fb, int selected, int phase = 0) {
    static constexpr uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    // Logical preview rectangle matches the test page. Controls remain usable.
    for (int y = 540; y < 1090; ++y) {
        for (int x = 24; x < DISPLAY_CONTENT_W - 24; ++x) {
            int c = 15;
            switch (static_cast<EpdPattern>(selected)) {
                case EpdPattern::White:
                    c = phase & 1 ? 0 : 15;
                    break;
                case EpdPattern::Black:
                    c = phase & 1 ? 15 : 0;
                    break;
                case EpdPattern::Checker:
                    c = ((x / 24 + y / 24 + phase) & 1) ? 0 : 15;
                    break;
                case EpdPattern::Gray:
                    c = y < 1020 ? (x - 24) * 16 / (DISPLAY_CONTENT_W - 48) : 15;
                    break;
                case EpdPattern::Dither: {
                    const int level = (x - 24) * 16 / (DISPLAY_CONTENT_W - 48);
                    c = y >= 1020 || bayer[y & 3][x & 3] < (level * 16 + 7) / 15 ? 15 : 0;
                    break;
                }
                case EpdPattern::Lines:
                    c = ((x + phase * 4) % 16 < 2 || y % 40 < 2) ? 0 : 15;
                    break;
                case EpdPattern::Text:
                    c = 15;
                    break;
            }
            Put(fb, y + DISPLAY_CONTENT_TOP_INSET, DISPLAY_WIDTH - 1 - (x + DISPLAY_CONTENT_LEFT_INSET), c);
        }
        if ((y & 63) == 0) {
            vTaskDelay(1);
        }
    }
    if (selected == static_cast<int>(EpdPattern::Gray) || selected == static_cast<int>(EpdPattern::Dither)) {
        for (int level = 0; level < 16; ++level) {
            char label[3];
            snprintf(label, sizeof(label), "%02d", level);
            PatternLabel(fb, label, 29 + level * (DISPLAY_CONTENT_W - 48) / 16, 1025, 18);
        }
        PatternLabel(fb,
                     selected == static_cast<int>(EpdPattern::Gray) ? "GC/GL native 0=black 15=white"
                                                                    : "B/W dither reference 0=black 15=white",
                     40, 1057, 18);
    }
    if (selected == static_cast<int>(EpdPattern::Text)) {
        const char* sample = "Display 0123456789 AaBb Ww Mm";
        for (int row = 0; row < 8; ++row) {
            PatternLabel(fb, sample, 42, 565 + row * 60, 25, pattern_mode != MODE_DU);
        }
    }
}

static const EpdWaveform* ProfileWaveform(int profile, int mode = MODE_DU, bool reader_aa = false) {
    if (mode == MODE_GL16 && reader_aa && profile >= 1) {
        return my_waveform_gray8();
    }
    if (profile >= 1 && my_waveform_fast()) {
        return my_waveform_fast();
    }
    return &MY_WAVEFORM;
}

static EpdDrawError Draw(EpdiyHighlevelState* hl, int mode, bool full, bool clean, bool keep_power = false,
                         EpdRefreshPageDraw page = EpdRefreshPageDraw::None, int orient = 0,
                         EpdRefreshGrayRefresh gray = {}) {
    const bool cleanup = full || clean || state_unknown;
    // 未执行中间刷新时沿用 Worker 的分析；动画推进物理基准后重新检查。
    // DU 可从灰阶推至黑白，只有写入中间灰阶才需要 GL16。
    if (!gray.reuse_change_analysis && pattern < 0 && !cleanup && page == EpdRefreshPageDraw::None && mode == MODE_DU &&
        EpdAnalyzeChanges(hl->back_fb, hl->front_fb, fb_bytes).writes_gray) {
        mode = MODE_GL16;
    }
    const bool complete_waveform = full || state_unknown || (clean && mode == MODE_GC16);
    const bool reveal = page == EpdRefreshPageDraw::Binary;
    const bool gray_reveal = page == EpdRefreshPageDraw::Gray;
    const int profile = refresh_profile.load();
    const EpdWaveform* spatial =
        gray_reveal ? my_waveform_wipe_gl(profile)
                    : (reveal ? (profile >= 2 ? my_waveform_wipe_reveal_short() : my_waveform_wipe_reveal()) : nullptr);
    if (page != EpdRefreshPageDraw::None && !spatial) {
        last_error.store(EPD_DRAW_FAILED_ALLOC);
        ++errors;
        ESP_LOGW(TAG, "wipe LUT unavailable; use full GC");
        return EPD_DRAW_FAILED_ALLOC;
    }
    // The existing 30-phase optical 8-gray table is sufficient for A2 text edges.
    // Reuse it unchanged for reading (including intermediate frames); cleaning stays GC16.
    const bool ota_progress = OtaUpgradeScreen::IsActive() && !cleanup && page == EpdRefreshPageDraw::None;
    const EpdWaveform* ordinary = (profile >= 2 || ota_progress) && mode == MODE_DU
                                      ? (profile == 2 && !ota_progress ? my_waveform_fast_du() : my_waveform_short_du())
                                      : ProfileWaveform(profile, mode, gray.reader_aa && !cleanup);
    const EpdWaveform* waveform = complete_waveform ? &MY_WAVEFORM : (spatial ? spatial : ordinary);
    const char* path = complete_waveform ? "full"
                                         : (spatial ? (gray_reveal ? "wipe-gray" : "wipe-bw")
                                                    : (ota_progress && mode == MODE_DU ? "ota-du" : "normal"));
    int phases = 0;
    for (int i = 0; i < waveform->num_modes; ++i) {
        if (waveform->mode_data[i]->type == mode) {
            phases = waveform->mode_data[i]->range_data[0]->phases;
            break;
        }
    }
    if (gray_reveal && !complete_waveform) {
        phases += 9;
    }
    epd_hl_waveform(hl, waveform);
    KeepWhiteBorder(hl->front_fb);
    // Serialize the complete waveform (including recovery clears) with OTA flash
    // writes; holding only the log storage lock does not protect against OTA.
    EpdRefreshPanelRenderGuard render_guard;
    FlashCacheGuard flash_guard;

    // Flash writes pause cache/other-core execution and starve LCD bounce refill.
    // CaptureLog still buffers messages; the logger flushes after the waveform ends.
    struct LogStorageGuard {
        LogStorageGuard() {
            SdLogWriter_LockForDisplayRefresh();
        }

        ~LogStorageGuard() {
            SdLogWriter_UnlockForDisplayRefresh();
        }
    } log_storage_guard;

    const int64_t start = esp_timer_get_time();
    const bool navigation_before_draw = navigation_pending.load(std::memory_order_acquire);
    if (gray.deferred_by_navigation && (navigation_before_draw ||
        navigation_generation.load(std::memory_order_acquire) != gray.navigation_at_dequeue)) {
        *gray.deferred_by_navigation = true;
        return EPD_DRAW_SUCCESS;
    }
    PowerCpuWorkHold cpu_work(PowerCpuState::Special);
    if (!cpu_work.IsReady()) {
        if (panel_powered) {
            touch_input_set_feed_paused(true);
            epd_poweroff();
            panel_powered = false;
            touch_input_set_feed_paused(false);
        }
        Display::SetPanelBusy(false);
        last_error.store(EPD_DRAW_CPU_FREQ_FAILED);
        ++errors;
        return EPD_DRAW_CPU_FREQ_FAILED;
    }
    Display::SetPanelBusy(true);
    touch_input_set_feed_paused(true);
    if (!panel_powered) {
        epd_poweron();
        panel_powered = true;
    }
    if (startup_frame) {
        assert(epd_lcd_white_border_pixels() == DISPLAY_WHITE_BORDER_PIXELS);
        epd_lcd_prime_white_border(true);
    }
    touch_input_set_feed_paused(false);
    EpdDrawError result = EPD_DRAW_SUCCESS;
    if (!epd_board_adapter_pmic_ok()) {
        result = EPD_DRAW_EMPTY_LINE_QUEUE;
    } else {
        if (page != EpdRefreshPageDraw::None && !cleanup) {
            // Pack every pixel explicitly so equality/dirtiness checks cannot
            // suppress conditioning pulses. Binary pages encode band/flags;
            // gray pages retain target/old gray and use renderer band delays.
            if (reveal) {
                EpdPackBinaryReveal(hl->difference_fb, hl->back_fb, hl->front_fb, epd_width(), epd_height(), orient);
            } else {
                EpdPackDifference(hl->difference_fb, hl->back_fb, hl->front_fb, fb_bytes);
            }
            const int spatial_mode = gray_reveal ? MODE_GL16 | MODE_SPATIAL_WIPE_GL | ((orient & 3) << 13) : MODE_DU;
            result = epd_draw_base(epd_full_screen(), hl->difference_fb, epd_full_screen(),
                                   static_cast<EpdDrawMode>(spatial_mode | MODE_PACKING_1PPB_DIFFERENCE), 25, nullptr,
                                   nullptr, spatial);
            if (result == EPD_DRAW_SUCCESS) {
                memcpy(hl->back_fb, hl->front_fb, fb_bytes);
            }
        } else if (clean || state_unknown) {
            // Only reset the old-frame baseline AFTER physically clearing the panel.
            result = epd_clear_checked();
            if (result == EPD_DRAW_SUCCESS) {
                result = epd_hl_update_screen_from_white(hl, static_cast<EpdDrawMode>(mode), 25);
            }
        } else if (!cleanup && pattern < 0 && (mode == MODE_DU || mode == MODE_GL16)) {
            // 普通 DU/GL 同次刷新覆盖整页纯黑目标，避免差分行列筛选漏掉补黑。
            result = epd_hl_update_screen(hl, static_cast<EpdDrawMode>(mode | MODE_EQUALIZE_BLACK), 25);
        } else if (full || mode == MODE_GC16 || pattern >= 0) {
            // Diagnostic patterns intentionally exercise their requested
            // waveform, including equal-value conditioning, like full draws.
            result = epd_hl_update_screen_full(hl, static_cast<EpdDrawMode>(mode), 25);
        } else {
            result = epd_hl_update_screen(hl, static_cast<EpdDrawMode>(mode), 25);
        }
    }
    const auto initial_result = result;
    const bool recovered = (result & EPD_DRAW_EMPTY_LINE_QUEUE) && epd_board_adapter_pmic_ok();
    if (recovered) {
        // An interrupted waveform leaves the optical state unknown. Recover
        // once while flash is still excluded; another differential update cannot
        // safely use the old framebuffer as its physical baseline.
        ESP_LOGW(TAG, "scan underrun; recover with clear and full GC16");
        epd_hl_waveform(hl, &MY_WAVEFORM);
        result = epd_clear_checked();
        if (result != EPD_DRAW_SUCCESS) {
            ESP_LOGW(TAG, "clear interrupted; reset panel power and retry once");
            epd_poweroff();
            panel_powered = false;
            vTaskDelay(pdMS_TO_TICKS(20));
            epd_poweron();
            panel_powered = true;
            result = epd_clear_checked();
        }
        if (result == EPD_DRAW_SUCCESS) {
            result = epd_hl_update_screen_from_white(hl, MODE_GC16, 25);
        }
        mode = MODE_GC16;
        full = true;
        if (result != EPD_DRAW_SUCCESS) {
            ESP_LOGE(TAG, "scan recovery failed: 0x%x", static_cast<unsigned>(result));
        }
    }
    if (startup_frame) {
        epd_lcd_prime_white_border(false);
        if (result == EPD_DRAW_SUCCESS) {
            startup_frame = false;
        }
    }
    touch_input_set_feed_paused(true);
    if (!keep_power || result != EPD_DRAW_SUCCESS) {
        epd_poweroff();
        panel_powered = false;
    }
    touch_input_set_feed_paused(false);
    Display::SetPanelBusy(panel_powered);
    state_unknown = result != EPD_DRAW_SUCCESS;
    if (state_unknown) {
        ++errors;
    }
    last_error.store(result);
    last_mode.store(mode);
    const auto elapsed = esp_timer_get_time() - start;
    last_ms.store(elapsed / 1000);
    ++updates;
    if (result != EPD_DRAW_SUCCESS) {
        ESP_LOGE(TAG, "refresh failed seq=%u result=0x%x", static_cast<unsigned>(drawing_sequence),
                 static_cast<unsigned>(result));
    }
    ESP_LOGD(TAG,
             "seq=%u profile=%d/%d path=%s phases=%d orient=%d aa=%d "
             "mode=%d full=%d clean=%d recover=%d first_err=0x%x cost=%ums err=0x%x",
             (unsigned)drawing_sequence, profile, refresh_profile.load(), path, phases, orient, gray.reader_aa, mode,
             full, clean, recovered, (unsigned)initial_result, (unsigned)last_ms.load(), (unsigned)result);
    return result;
}

static EpdDrawError FullRefreshBeforeFrame(EpdiyHighlevelState* hl) {
    if (!effect_fb) {
        last_error.store(EPD_DRAW_FAILED_ALLOC);
        ++errors;
        ESP_LOGE(TAG, "screen clean failed: missing buffer");
        return EPD_DRAW_FAILED_ALLOC;
    }
    uint8_t* target = hl->front_fb;
    memset(effect_fb, 255, fb_bytes);
    hl->front_fb = effect_fb;
    const auto result = Draw(hl, MODE_GC16, true, false, true);
    hl->front_fb = target;
    if (result == EPD_DRAW_SUCCESS) {
        gray_on_panel = false;
    }
    return result;
}

static void Transition(EpdiyHighlevelState* hl, int direction, EpdEffect selected_effect, int orient = 0,
                       bool gray = false, bool reader_aa = false) {
    if (!effect_fb || !direction || selected_effect == EpdEffect::None || state_unknown || gray_on_panel ||
        pattern == static_cast<int>(EpdPattern::Gray)) {
        return;
    }
    const bool ripple = selected_effect == EpdEffect::Ripple;
    if (ripple && (!effect_source_fb || !ripple_columns)) {
        return;
    }
    uint8_t* target = hl->front_fb;
    const auto logical = EpdPageLogicalPoint(0, 0, epd_width(), epd_height(), orient);
    const bool landscape = orient == 1 || orient == 2;
    const int origin_x = (landscape ? DISPLAY_CONTENT_TOP_INSET : DISPLAY_CONTENT_LEFT_INSET) + DisplayUiOffsetX();
    const int origin_y = (landscape ? DISPLAY_CONTENT_LEFT_INSET : DISPLAY_CONTENT_TOP_INSET) + DisplayUiOffsetY();
    const int left = std::clamp(origin_x, 0, logical.width);
    const int top = std::clamp(origin_y, 0, logical.height);
    const int width =
        std::clamp(origin_x + (landscape ? DisplayUiContentH() : DisplayUiContentW()), 0, logical.width) - left;
    const int height =
        std::clamp(origin_y + (landscape ? DisplayUiContentW() : DisplayUiContentH()), 0, logical.height) - top;
    if (ripple) {
        if (width <= 0 || height <= 0) {
            return;
        }
        // The physical back frame changes after every update. Sample a frozen old
        // page so a moving lens never magnifies an already warped frame.
        memcpy(effect_source_fb, hl->back_fb, fb_bytes);
    }
    const int frames = ripple ? kEpdRippleSteps : 2;
    const int64_t animation_start = esp_timer_get_time();
    int64_t previous_frame_us = 0;
    for (int step = 1; step <= frames; ++step) {
        if (stop_test.load()) {
            break;
        }
        // A slow panel must not queue all intermediate frames ahead of the page.
        if (ripple && step > 1 && esp_timer_get_time() - animation_start + previous_frame_us > kEpdRippleBudgetUs) {
            break;
        }
        const int64_t frame_start = esp_timer_get_time();
        const auto wave = EpdMakeRippleFrame(width, height, direction, step);
        if (ripple) {
            EpdComposeRippleFrame(effect_fb, effect_source_fb, target, ripple_columns, wave, left, top, epd_width(),
                                  epd_height(), orient);
        } else {
            EpdComposePageFrame(effect_fb, hl->back_fb, target, epd_width(), epd_height(), orient, direction, step);
        }
        hl->front_fb = effect_fb;
        // The caller always draws the final page and closes the power session.
        auto result = Draw(hl, gray ? MODE_GL16 : MODE_DU, false, false, true, EpdRefreshPageDraw::None, orient,
                           {reader_aa});
        hl->front_fb = target;
        previous_frame_us = esp_timer_get_time() - frame_start;
        if (result != EPD_DRAW_SUCCESS) {
            break;
        }
    }
}

static int SelectedVcomMv() {
    const int calibrated = requested_vcom.load();
    if (calibrated) {
        return calibrated;
    }
    if (black_depth_fallback.load()) {
        return -kBlackDepthMv[black_depth.load()];
    }
    return -EPD_VCOM_MV;
}

static void Worker(void*) {
    auto* hl = EpdPanel_GetHighlevelState();
    uint32_t consumed = 0;
    int applied_profile = refresh_profile.load();
    epd_hl_waveform(hl, ProfileWaveform(applied_profile));
    bool profile_full = true;
    int current_vcom = SelectedVcomMv();
    epd_set_vcom(-current_vcom);
    applied_vcom.store(current_vcom);
    TickType_t wait_ticks = pdMS_TO_TICKS(100);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, wait_ticks);
        wait_ticks = pdMS_TO_TICKS(100);
        bool full = false, stream = false, light = false, frame = false, test = false, screen_change = false;
        bool details = false;
        bool scrolling = false, scroll_settle = false, reader_aa = false, full_gc = false, equalize_black = false;
        int turn = 0, orient = 0;
        uint32_t sequence = consumed;
        int frame_error = 0;
        EpdRefreshTestJob job{};
        xSemaphoreTake(mailbox, portMAX_DELAY);
        const uint32_t navigation_at_dequeue = navigation_generation.load(std::memory_order_acquire);
        if (submitted != consumed && !navigation_pending.load(std::memory_order_acquire)) {
            // 合并切页构建与状态更新，仅等待合并窗口的剩余时间。
            if (pending_screen_change) {
                const int64_t remaining_us = 60000 - (esp_timer_get_time() - pending_at);
                if (remaining_us > 0) {
                    wait_ticks = static_cast<TickType_t>(
                        (remaining_us * configTICK_RATE_HZ + 999999) / 1000000);
                    xSemaphoreGive(mailbox);
                    continue;
                }
            }
            memcpy(hl->front_fb, pending_fb, fb_bytes);
            sequence = submitted;
            full = pending_full;
            stream = pending_stream;
            light = pending_light;
            details = pending_details;
            pending_details = false;
            turn = pending_turn;
            orient = pending_orient;
            reader_aa = pending_reader_aa;
            scrolling = pending_scroll;
            scroll_settle = pending_scroll_settle;
            pending_scroll_settle = false;
            screen_change = (pending_screen_change & kScreenChange) != 0;
            full_gc = (pending_screen_change & kFullGc) != 0;
            equalize_black = (pending_screen_change & kBlackEqualize) != 0;
            pending_screen_change = 0;
            pending_full = pending_light = false;
            pending_turn = 0;
            frame = true;
        }
        if (test_pending) {
            job = test_job;
            test_pending = false;
            test = true;
        }
        if (frame || test) {
            busy.store(true);
        }
        xSemaphoreGive(mailbox);
        drawing_sequence = sequence;
        const bool persist_screen_settings = save_screen_settings.exchange(false);
        const int selected_profile = refresh_profile.load();
        if (selected_profile != applied_profile) {
            epd_hl_waveform(hl, ProfileWaveform(selected_profile));
            applied_profile = selected_profile;
            profile_full = true;
        }
        if (persist_screen_settings) {
            Settings settings("screen", true);
            if (!settings.SetInt("refresh_profile", selected_profile) ||
                !settings.SetInt("page_effect", screen_effect.load()) ||
                !settings.SetInt("full_refresh_n", full_refresh_count.load()) || !settings.Commit()) {
                ESP_LOGE(TAG, "screen settings save failed");
            }
        }
        if (save_black_depth.exchange(false)) {
            const int depth = black_depth.load();
            Settings settings("screen", true);
            if (!settings.SetInt("black_depth", depth) || !settings.Commit()) {
                ESP_LOGE(TAG, "black depth save failed level=%d", depth);
            }
        }
        const int selected_vcom = SelectedVcomMv();
        if (selected_vcom != current_vcom) {
            // 与共享电源复位共用闸门，仅在当前波形结束后切换校准值。
            FlashCacheGuard panel_guard;
            if (panel_powered) {
                epd_poweroff();
                panel_powered = false;
            }
            epd_set_vcom(-selected_vcom);
            current_vcom = selected_vcom;
            applied_vcom.store(current_vcom);
            profile_full = true;
            ESP_LOGI(TAG, "display vcom=%d mV", current_vcom);
        }
        // 退出测试时保留物理灰阶状态，由下一次推白或必要清屏更新基线。
        if (!test_active.load()) {
            pattern = -1;
            test = false;
            if (job.sequence) {
                tests_completed.store(job.sequence);
            }
        }
        if (frame || test) {
            busy.store(true);
        }
        if (test) {
            unsigned drawn = 0;
            pattern = static_cast<int>(job.pattern);
            pattern_mode = job.mode;
            for (int i = 0; i < job.repeats && test_active.load() && job.generation == cancel_generation.load(); ++i) {
                pattern_phase = i;
                Pattern(hl->front_fb, pattern, pattern_phase);
                if (i == 0) {
                    const int requested_turn = next_turn.exchange(0);
                    if (turn || requested_turn) {
                        Transition(hl, turn ? turn : requested_turn, static_cast<EpdEffect>(effect.load()), orient);
                    }
                }
                // Pico's native-gray test always starts from physical white and
                // clears again before leaving it. Repeated gray tests need the
                // same starting state, even when the logical pixels are equal.
                const bool native_gray = job.pattern == EpdPattern::Gray;
                const auto result = Draw(hl, job.mode, false, native_gray || gray_on_panel || (job.clean && i == 0));
                if (result == EPD_DRAW_SUCCESS) {
                    gray_on_panel = native_gray;
                }
                ++drawn;
                test_ms.store(last_ms.load());
                test_mode.store(job.mode);
                if (result != EPD_DRAW_SUCCESS) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            if (frame) {
                frame_error = ESP_ERR_INVALID_STATE;
            }
            frame = false;
            partials.store(0);
            test_frames.store(drawn);
            tests_completed.store(job.sequence);
        }
        if (frame) {
            if (pattern >= 0) {
                Pattern(hl->front_fb, pattern, pattern_phase);
            }
            const uint32_t draws_before = updates.load();
            const bool clean_reveal = (full_gc || startup_frame) &&
                                      screen_effect.load() == static_cast<int>(EpdEffect::Wipe);
            const auto preparation = clean_reveal ? FullRefreshBeforeFrame(hl) : EPD_DRAW_SUCCESS;
            const auto analysis = EpdAnalyzeChanges(hl->back_fb, hl->front_fb, fb_bytes);
            const int changed = analysis.changed;
            const bool binary_pages = analysis.binary;
            const int partials_before = partials.load();
            // 推白模式先清理再显现；直接模式将开关机及待机目标一次上屏。
            // 小范围状态更新同样累计局刷次数，避免长期刷新却无法触发清屏。
            bool promote = !clean_reveal && (profile_full || full || state_unknown ||
                                             (pattern < 0 && !stream && !scrolling && !scroll_settle && changed > 0 &&
                                              partials.load() >= full_refresh_count.load()));
            const auto page_effect = static_cast<EpdEffect>(
                screen_change ? screen_effect.load() : (pattern < 0 ? reader_effect.load() : effect.load()));
            const bool gray_page_turn = turn && page_effect != EpdEffect::None && !binary_pages;
            const bool wipe_screen = screen_change && page_effect == EpdEffect::Wipe;
            const bool wipe_turn = turn && page_effect == EpdEffect::Wipe;
            const int wipe_orient = screen_change || clean_reveal ? orient : EpdWipeOrient(orient, turn);
            bool combined = false;
            if ((wipe_screen || wipe_turn || clean_reveal) && !promote && preparation == EPD_DRAW_SUCCESS) {
                if (pattern < 0 && !gray_on_panel && binary_pages && effect_fb) {
                    combined = Draw(hl, MODE_DU, false, false, false, EpdRefreshPageDraw::Binary, wipe_orient) ==
                               EPD_DRAW_SUCCESS;
                    if (!combined) {
                        promote = true;
                    }
                } else if (pattern < 0 && !gray_on_panel && effect_fb) {
                    combined = Draw(hl, MODE_GL16, false, false, false, EpdRefreshPageDraw::Gray, wipe_orient) ==
                               EPD_DRAW_SUCCESS;
                    if (!combined) {
                        promote = true;
                    }
                } else {
                    promote = true;
                }
            }
            if (!promote && !screen_change && !wipe_turn && !clean_reveal) {
                Transition(hl, turn, page_effect, orient, gray_page_turn, reader_aa);
            }
            // A failed intermediate frame invalidates the physical baseline.
            promote |= state_unknown;
            const bool quality_turn = turn && page_effect == EpdEffect::Page;
            // 普通差分只按变化像素是否写入灰阶选波形，动画与滚动收尾独立处理。
            int mode = promote ? MODE_GC16
                               : ((analysis.writes_gray || scroll_settle ||
                                   (!scrolling && (quality_turn || gray_page_turn)))
                                      ? MODE_GL16
                                      : MODE_DU);
            const bool reset_gray =
                !full_gc && gray_on_panel && (pattern != static_cast<int>(EpdPattern::Gray) || promote || turn);
            bool deferred = false;
            const bool can_defer = details && !screen_change && !full && !full_gc && !startup_frame && !light &&
                                   !turn && !scrolling && !scroll_settle && !equalize_black && !state_unknown &&
                                   !panel_powered && pattern < 0;
            const auto result = preparation != EPD_DRAW_SUCCESS
                                    ? preparation
                                    : (!combined && (changed || promote || reset_gray || screen_change || turn ||
                                                     scroll_settle || equalize_black)
                                           ? Draw(hl, mode, promote, reset_gray, false, EpdRefreshPageDraw::None,
                                                  orient, {reader_aa, updates.load() == draws_before,
                                                           can_defer ? &deferred : nullptr, navigation_at_dequeue})
                                           : EPD_DRAW_SUCCESS);
            if (deferred) {
                // 保留序号与目标缓冲供切页提交覆盖；导航若被撤销则仍可处理旧页补充帧。
                xSemaphoreTake(mailbox, portMAX_DELAY);
                if (submitted == sequence) {
                    pending_details = true;
                }
                xSemaphoreGive(mailbox);
                busy.store(false);
                continue;
            }
            // 每个实际上屏的目标帧只记录一次，扫描期间不打印或遍历额外像素。
            if (updates.load() != draws_before || result != EPD_DRAW_SUCCESS) {
                ESP_LOGD(TAG,
                         "route seq=%u merged=%u screen=%d full_gc=%d turn=%d stream=%d scroll=%d settle=%d "
                         "changed=%d binary=%d writes_gray=%d promote=%d combined=%d equalize=%d partials=%d",
                         (unsigned)sequence, (unsigned)(sequence - consumed - 1), screen_change, full_gc, turn, stream,
                         scrolling, scroll_settle, changed, binary_pages, analysis.writes_gray, promote, combined,
                         equalize_black, partials_before);
            }
            const int actual_mode = updates.load() != draws_before ? last_mode.load() : 0;
            if (result == EPD_DRAW_SUCCESS) {
                profile_full = false;
                gray_on_panel = pattern == static_cast<int>(EpdPattern::Gray);
                if (actual_mode == MODE_GC16 || clean_reveal) {
                    partials.store(0);
                } else if (changed > 0 || equalize_black) {
                    ++partials;
                }
                if (light) {
                    Frontlight::GetInstance().RestoreBrightness();
                }
            }
            frame_error = result;
        }
        if (sequence != consumed) {
            xSemaphoreTake(mailbox, portMAX_DELAY);
            completed_error = frame_error;
            consumed = sequence;
            completed.store(consumed, std::memory_order_release);
            xSemaphoreGive(mailbox);
        }
        busy.store(false);
    }
}

bool EpdTryBeginUiRender() {
    const auto task = xTaskGetCurrentTaskHandle();
    if (ui_render_task.load(std::memory_order_acquire) == task) {
        ++ui_render_depth;
        return true;
    }
    const bool panel_busy = Display::IsPanelBusy();
    if (panel_busy || panel_requested.load(std::memory_order_acquire)) {
        return false;
    }
    unsigned expected = 0;
    if (!render_owner.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        return false;
    }
    ui_render_depth = 1;
    ui_render_task.store(task, std::memory_order_release);
    return true;
}

void EpdSetNavigationPending(bool pending) {
    content_change.store(false, std::memory_order_release);
    navigation_pending.store(pending, std::memory_order_release);
    if (pending) {
        navigation_generation.fetch_add(1, std::memory_order_release);
    }
    if (!pending && worker) {
        xTaskNotifyGive(worker);
    }
}

void EpdRequestContentChange() {
    if (!navigation_pending.exchange(true, std::memory_order_acq_rel)) {
        content_change.store(true, std::memory_order_release);
        navigation_generation.fetch_add(1, std::memory_order_release);
    }
}

void EpdEndUiRender() {
    assert(ui_render_task.load(std::memory_order_acquire) == xTaskGetCurrentTaskHandle());
    assert(ui_render_depth > 0);
    if (--ui_render_depth != 0) {
        return;
    }
    ui_render_task.store(nullptr, std::memory_order_release);
    render_owner.store(0, std::memory_order_release);
}

bool EpdRefreshInit() {
    if (worker) {
        return true;
    }
    {
        Settings settings("screen");
        int saved = settings.GetInt("refresh_profile", -1);
        if (saved < 0) {
            const int legacy = settings.GetInt("refresh_mode", -1);
            saved = legacy < 0 ? BOARD_REFRESH_PROFILE_DEFAULT : (legacy == 1 ? 1 : 0);
        }
        if (saved == 3) {
            saved = 2;  // 已移除的极速档迁移为快速。
        }
        if (!EpdProfileSupported(static_cast<EpdRefreshProfile>(saved))) {
            saved = BOARD_REFRESH_PROFILE_DEFAULT;
        }
        if (saved >= 1 && !my_waveform_fast()) {
            saved = 0;
        }
        refresh_profile.store(saved);
        const int count = settings.GetInt("full_refresh_n", BOARD_DISPLAY_PARTIALS_PER_FULL);
        full_refresh_count.store(EpdFullRefreshCountSupported(count)
                                     ? count : BOARD_DISPLAY_PARTIALS_PER_FULL);
        const int page_effect = settings.GetInt("page_effect", static_cast<int>(EpdEffect::None));
        screen_effect.store(page_effect == static_cast<int>(EpdEffect::Wipe)
                                ? page_effect : static_cast<int>(EpdEffect::None));
        const int depth = settings.GetInt("black_depth", 0);
        black_depth.store(depth >= 0 && depth <= 2 ? depth : 0);
        ESP_LOGI(TAG, "refresh profile=%d", saved);
    }
    #if defined(CONFIG_IDF_TARGET_ESP32S31)
    if (!epd_pixel_order_selftest()) {
        ESP_LOGE(TAG, "S31 pixel/LUT/mask failed");
        return false;
    }
    ESP_LOGI(TAG, "S31 pixel/LUT/mask verified");
    #endif
    fb_bytes = static_cast<size_t>(epd_width() / 2) * epd_height();
    // EPDiy's vector difference routine requires 16-byte-aligned source buffers.
    render_fb = static_cast<uint8_t*>(heap_caps_aligned_alloc(16, fb_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    pending_fb = static_cast<uint8_t*>(heap_caps_aligned_alloc(16, fb_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    effect_fb = static_cast<uint8_t*>(heap_caps_aligned_alloc(16, fb_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    // One immutable old page plus a small column table, allocated once.
    const size_t column_bytes = std::max(epd_width(), epd_height()) * sizeof(EpdRippleColumn);
    effect_source_fb = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(16, fb_bytes + column_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (effect_source_fb) {
        ripple_columns = reinterpret_cast<EpdRippleColumn*>(effect_source_fb + fb_bytes);
    } else {
        ESP_LOGW(TAG, "vertical ripple disabled: no source-frame memory");
    }
    mailbox = xSemaphoreCreateMutex();
    if (!render_fb || !pending_fb || !mailbox) {
        return false;
    }
    memset(render_fb, 255, fb_bytes);
    memset(pending_fb, 255, fb_bytes);
    // 相间推进优先于 UI，仍由更高优先级的供数任务抢占。
    return FirmwareCreateTask(Worker, "epd_refresh", 6144, nullptr, configMAX_PRIORITIES - 2, &worker, 1, 0) ==
           pdPASS;
}

uint8_t* EpdRenderBuffer() {
    return render_fb;
}

EpdFrameBuffer EpdGetFrameBuffer() {
    return {render_fb, epd_width(), epd_height(), epd_width() / 2, 4};
}

uint32_t EpdSubmit(bool full, bool stream, bool restore_light, bool details) {
    if (!worker) {
        return 0;
    }
    xSemaphoreTake(mailbox, portMAX_DELAY);
    if (submitted != completed.load()) {
        ++coalesced;
    }
    memcpy(pending_fb, render_fb, fb_bytes);
    pending_full |= full;
    pending_stream = stream;
    pending_light |= restore_light;
    pending_reader_aa = EpdReaderAaEnabled();
    pending_scroll = ui_scrolling.load();
    pending_scroll_settle |= next_scroll_settle.exchange(false);
    if (pending_scroll) {
        pending_scroll_settle = false;
    }
    const unsigned screen_change = next_screen_change.exchange(false);
    pending_screen_change |= screen_change;
    const bool replace_content = content_change.exchange(false, std::memory_order_acq_rel);
    pending_details = (pending_details || details) && !replace_content && !(pending_screen_change & kScreenChange);
    // 目标画面提交时结束交接，导航期间的旧页状态仍留在合并队列。
    if (replace_content || (screen_change & kScreenChange)) {
        navigation_pending.store(false, std::memory_order_release);
    }
    pending_at = esp_timer_get_time();
    const int turn = next_turn.exchange(0);
    if (turn) {
        pending_turn = turn;
    }
    pending_orient = DisplayUiGetOrient();
    uint32_t seq = ++submitted;
    xSemaphoreGive(mailbox);
    xTaskNotifyGive(worker);
    return seq;
}

bool EpdWait(uint32_t sequence, uint32_t timeout_ms) {
    if (!sequence) {
        return false;
    }
    const int64_t until = esp_timer_get_time() + timeout_ms * 1000LL;
    while (static_cast<int32_t>(completed.load(std::memory_order_acquire) - sequence) < 0) {
        if (ui_render_task.load(std::memory_order_acquire) == xTaskGetCurrentTaskHandle()) {
            ESP_LOGE(TAG, "panel wait inside UI render");
            return false;
        }
        if (esp_timer_get_time() > until) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return last_error.load() == 0;
}

EpdRefreshStats EpdGetStats() {
    uint32_t seq = 0;
    uint32_t done = 0;
    int error = 0;
    bool pending = false;
    if (mailbox) {
        xSemaphoreTake(mailbox, portMAX_DELAY);
        seq = submitted;
        done = completed.load();
        error = completed_error;
        pending = test_pending;
        xSemaphoreGive(mailbox);
    }
    return {seq,
            done,
            coalesced.load(),
            updates.load(),
            errors.load(),
            last_ms.load(),
            error,
            last_mode.load(),
            partials.load(),
            busy.load() || pending || seq != done,
            test_active.load(),
            tests_submitted.load(),
            tests_completed.load(),
            test_ms.load(),
            test_frames.load(),
            test_mode.load()};
}

void EpdSetEffect(EpdEffect value) {
    effect.store(static_cast<int>(value));
}

void EpdSetReaderEffect(EpdEffect value) {
    reader_effect.store(static_cast<int>(value));
}

void EpdRequestPageTurn(int direction, const EpdPageTurnArea&) {
    stop_test.store(false);
    next_turn.store(direction);
}

void EpdCancelPageTurn() {
    stop_test.store(true);
    next_turn.store(0);
    if (mailbox) {
        xSemaphoreTake(mailbox, portMAX_DELAY);
        pending_turn = 0;
        xSemaphoreGive(mailbox);
    }
}

void EpdRequestScreenChange(bool full_gc) {
    next_screen_change.fetch_or(kScreenChange | (full_gc ? kFullGc : 0));
}

void EpdRequestBlackEqualization() {
    next_screen_change.fetch_or(kBlackEqualize);
}

void EpdSetTestActive(bool active) {
    test_active.store(active);
    if (!active) {
        EpdTestStop();
    }
}

bool EpdTestRequest(EpdPattern p, int mode, bool clean, int repeats) {
    if (!worker || !test_active.load() || repeats < 1 || repeats > 20 || (p == EpdPattern::Gray && mode == MODE_DU) ||
        (mode != MODE_DU && mode != MODE_GL16 && mode != MODE_GC16)) {
        return false;
    }
    xSemaphoreTake(mailbox, portMAX_DELAY);
    bool ok = !test_pending;
    if (ok) {
        stop_test.store(false);
        test_job = {p, mode, clean, repeats, cancel_generation.load(), ++tests_submitted};
        test_pending = true;
    }
    xSemaphoreGive(mailbox);
    if (ok) {
        xTaskNotifyGive(worker);
    }
    return ok;
}

void EpdTestStop() {
    ++cancel_generation;
    stop_test.store(true);
}

void EpdSetUiScrolling(bool scrolling) {
    ui_scrolling.store(scrolling);
    if (scrolling) {
        next_scroll_settle.store(false);
    }
}

void EpdRequestUiScrollSettle() {
    next_scroll_settle.store(true);
}

int EpdGetFullRefreshCount() {
    return full_refresh_count.load();
}

bool EpdSetFullRefreshCount(int count) {
    if (!worker || !EpdFullRefreshCountSupported(count)) {
        return false;
    }
    if (full_refresh_count.exchange(count) != count) {
        save_screen_settings.store(true);
        xTaskNotifyGive(worker);
    }
    return true;
}

EpdEffect EpdGetScreenEffect() {
    return static_cast<EpdEffect>(screen_effect.load());
}

bool EpdSetScreenEffect(EpdEffect selected) {
    if (!worker || (selected != EpdEffect::Wipe && selected != EpdEffect::None)) {
        return false;
    }
    if (screen_effect.exchange(static_cast<int>(selected)) != static_cast<int>(selected)) {
        save_screen_settings.store(true);
        xTaskNotifyGive(worker);
    }
    return true;
}

EpdRefreshProfile EpdGetRefreshProfile() {
    return static_cast<EpdRefreshProfile>(refresh_profile.load());
}

bool EpdSetRefreshProfile(EpdRefreshProfile profile) {
    if (!worker || !EpdProfileSupported(profile)) {
        return false;
    }
    if (profile != EpdRefreshProfile::Clear && !my_waveform_fast()) {
        return false;
    }
    if (refresh_profile.exchange(static_cast<int>(profile)) != static_cast<int>(profile)) {
        save_screen_settings.store(true);
        xTaskNotifyGive(worker);
    }
    return true;
}

EpdBlackDepth EpdGetBlackDepth() {
    return static_cast<EpdBlackDepth>(black_depth.load());
}

bool EpdSetBlackDepth(EpdBlackDepth depth) {
    const int value = static_cast<int>(depth);
    if (value < 0 || value > 2 || requested_vcom.load() != 0) {
        return false;
    }
    if (black_depth.exchange(value) != value) {
        save_black_depth.store(true);
    }
    black_depth_fallback.store(true);
    if (worker) {
        xTaskNotifyGive(worker);
    }
    return true;
}

int EpdGetVcomMv() {
    return applied_vcom.load();
}

bool EpdSetVcomMv(int vcom_mv) {
    if (!worker || vcom_mv > -EPD_VCOM_MIN_MV || vcom_mv < -EPD_VCOM_MAX_MV || vcom_mv % 10) {
        return false;
    }
    requested_vcom.store(vcom_mv);
    xTaskNotifyGive(worker);
    return true;
}
