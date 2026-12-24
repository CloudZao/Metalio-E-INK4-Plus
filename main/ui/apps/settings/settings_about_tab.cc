#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <esp_app_desc.h>
#include <esp_chip_info.h>
#include <esp_flash.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_psram.h>
#include <freertos/FreeRTOS.h>
#include <lvgl.h>
#include "boards/common/storage/sd_access.h"
#include "business/device_profile.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "infra/storage/file_size.h"
#include "infra/image/image_decode.h"
#include "infra/image/image_stream.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/drawing/ui_scale.h"
#include "sysmgmt/update/firmware_update.h"
#include "ui/apps/settings/settings_tabs.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/board/board.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_network_tab.h"
#include "ui/apps/settings/settings_device_binding.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/display.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "sysmgmt/update/update_presentation.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_text.h"

static constexpr const char* TAG = "SettingsAbout";

static std::atomic<bool> s_tab_alive{false};
static std::atomic<uint32_t> s_check_gen{0};
static std::atomic<bool> s_check_busy{false};
static bool s_about_prompt = false;  // LVGL task / lock only.

struct SettingsAboutTabCheckResultMsg {
    uint32_t gen = 0;            // 页面请求代次
    FirmwareCheckResult result;  // 领域查询结果，不截断下载地址
};

static void SetStatusTip(const char* text) {
    auto* display = Board::GetInstance().GetDisplay();
    if (display != nullptr && text != nullptr) {
        display->SetStatus(text);
    }
}

static void AsyncApplyCheckResult(void* p) try {
    std::unique_ptr<SettingsAboutTabCheckResultMsg> msg(static_cast<SettingsAboutTabCheckResultMsg*>(p));
    if (msg == nullptr) {
        return;
    }
    const uint32_t gen = msg->gen;
    const bool alive = s_tab_alive.load(std::memory_order_acquire);
    const bool current = (gen == s_check_gen.load(std::memory_order_acquire));

    if (!alive || !current) {
        return;
    }

    if (msg->result.status != FirmwareCheckStatus::Available) {
        SetStatusTip(msg->result.status != FirmwareCheckStatus::Current ? LangString_OTA_CHECK_FAILED
                                                                        : LangString_OTA_ALREADY_LATEST);
        s_check_busy.store(false, std::memory_order_release);
        return;
    }

    // 显示新版本确认框，升级交由工作任务执行。
    std::string url = std::move(msg->result.url);
    std::string cur = std::move(msg->result.current);
    std::string next = std::move(msg->result.version);

    const bool shown = OtaConfirmDialog::ShowAsync(
        cur.c_str(), next.c_str(), OtaConfirmDialog::Mode::About,
        [url = std::move(url), cur, next, gen](OtaConfirmDialog::Choice choice) {
            if (gen != s_check_gen.load(std::memory_order_acquire)) {
                return;
            }
            s_about_prompt = false;
            s_check_busy.store(false, std::memory_order_release);
            if (choice == OtaConfirmDialog::Choice::Upgrade && s_tab_alive.load(std::memory_order_acquire) &&
                !FirmwareUpdate::GetInstance().RequestFromUrl(url, cur, next)) {
                SetStatusTip(LangString_UPGRADE_FAILED);
            }
        });

    s_about_prompt = shown;
    if (!shown) {
        SetStatusTip(LangString_OTA_CHECK_FAILED);
        s_check_busy.store(false, std::memory_order_release);
    }
} catch (const std::bad_alloc&) {
    s_check_busy.store(false, std::memory_order_release);
    ESP_LOGE(TAG, "operation=present_firmware_check result=no_memory");
    SetStatusTip(LangString_OTA_CHECK_FAILED);
}

static void PostCheckResult(uint32_t gen, FirmwareCheckResult result) {
    auto* msg = new (std::nothrow) SettingsAboutTabCheckResultMsg{gen, std::move(result)};
    auto* adapter = LVAdapterDisplay::Instance();
    bool posted = false;
    if (adapter != nullptr && adapter->IsReady() && adapter->LockUi(-1)) {
        if (s_tab_alive.load(std::memory_order_acquire) && gen == s_check_gen.load(std::memory_order_acquire)) {
            posted = msg != nullptr && lv_async_call(AsyncApplyCheckResult, msg) == LV_RESULT_OK;
            if (!posted) {
                s_check_busy.store(false, std::memory_order_release);
                SetStatusTip(LangString_OTA_CHECK_FAILED);
                ESP_LOGE(TAG, "operation=present_firmware_check result=dispatch_failed");
            }
        }
        adapter->UnlockUi();
    }
    if (!posted) {
        delete msg;
    }
}

static void OnFirmwareRowClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    if (!s_tab_alive.load(std::memory_order_acquire)) {
        return;
    }
    if (s_check_busy.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (OtaConfirmDialog::IsActive()) {
        s_check_busy.store(false, std::memory_order_release);
        return;
    }

    const uint32_t gen = s_check_gen.fetch_add(1, std::memory_order_acq_rel) + 1;
    SetStatusTip(LangString_CHECKING_NEW_VERSION);
    if (!FirmwareUpdate::GetInstance().RequestVersionCheck(
            [gen] {
                return s_tab_alive.load(std::memory_order_acquire) &&
                       gen == s_check_gen.load(std::memory_order_acquire);
            },
            [gen](FirmwareCheckResult result) { PostCheckResult(gen, std::move(result)); })) {
        SetStatusTip(LangString_OTA_CHECK_FAILED);
        s_check_busy.store(false, std::memory_order_release);
    }
}

struct SettingsProfileView {
    RasterImage logo;
    RasterImage photo;
    lv_obj_t* image = nullptr;
    lv_obj_t* name = nullptr;
    std::shared_ptr<DeviceProfile> data;
    unsigned mount = 0;
    int size = 0;
    bool sync = false;
};

// 仅在设置页内复用同一张卡的资料，按用户信息页尺寸解码，首页缩小显示。
static std::string s_cached_name;
static unsigned s_cached_mount = 0;
static RasterImage s_cached_photo;

void SettingsClearDeviceProfile() {
    s_cached_name.clear();
    s_cached_photo = {};
}

static UiPageLifecycle s_profile_page;
static SettingsProfileView* s_profile = nullptr;

struct SettingsProfileJob : ScreenUiCompletion {
    std::shared_ptr<DeviceProfile> data;
    uint32_t generation = 0;
    bool success = false;
};

// 加载、同步与确认均需读取 NVS 恢复出厂代次，必须使用内部 RAM 栈。
static constexpr auto kProfileTask = TaskDomain::Transfer;

static void ConfirmProfile() {
    auto data = std::move(s_profile->data);
    if (data && lv_obj_is_visible(s_profile->name) && lv_obj_is_visible(s_profile->image) &&
        !TaskExecutor::Schedule([data] { DeviceProfileConfirm(*data); }, kProfileTask)) {
        ESP_LOGW(TAG, "operation=profile stage=confirm result=deferred");
    }
}

static void SetProfilePhoto(SettingsProfileView& view, RasterImage photo) {
    lv_image_set_src(view.image, &view.logo.dsc);
    view.photo = std::move(photo);
    if (!view.photo.empty()) {
        lv_image_set_src(view.image, &view.photo.dsc);
    }
    EpdSetContentRole(view.image, view.photo.empty() ? EpdContentRole::Monochrome : EpdContentRole::Photo);
    lv_obj_center(view.image);
}

static void ShowCachedProfile(SettingsProfileView& view) {
    const char* name = s_cached_name.empty() ? BOARD_NAME : s_cached_name.c_str();
    if (std::strcmp(lv_label_get_text(view.name), name)) {
        lv_label_set_text(view.name, name);
    }
    RasterImage photo;
    if (!s_cached_photo.empty() && !ScaleRasterToFit(s_cached_photo, view.size, view.size, photo)) {
        ESP_LOGW(TAG, "operation=profile stage=scale result=failed");
        return;
    }
    if (photo.width != view.photo.width || photo.pixels != view.photo.pixels) {
        SetProfilePhoto(view, std::move(photo));
    }
}

static void ApplyProfile(ScreenUiCompletion* completion) {
    std::unique_ptr<SettingsProfileJob> job(static_cast<SettingsProfileJob*>(completion));
    if (!s_profile_page.IsCurrent(job->generation)) {
        return;
    }
    auto& view = *s_profile;
    auto& data = *job->data;
    if (data.mount != SdAccessMountGeneration() || (!job->success && !data.owner_changed)) {
        return;
    }
    if (!job->success) {
        data.nickname.clear();
        data.has_avatar = false;
        data.avatar.Reset();
    }
    if (!data.avatar.empty() || !data.has_avatar) {
        s_cached_photo = std::move(data.avatar);
    }
    s_cached_mount = data.mount;
    s_cached_name = data.nickname;
    ShowCachedProfile(view);
    if (view.sync) {
        view.data = std::move(job->data);
    } else if (job->success && (data.ack_picture || data.ack_profile)) {
        if (data.ack_picture) {
            lv_obj_invalidate(view.image);
        }
        if (data.ack_profile) {
            lv_obj_invalidate(view.name);
        }
        view.data = std::move(job->data);
        s_profile_page.DeferDetails(ConfirmProfile);
    }
}

static void LoadProfile(bool sync) try {
    auto job = std::make_unique<SettingsProfileJob>();
    job->data = sync ? std::move(s_profile->data) : std::make_shared<DeviceProfile>();
    job->generation = s_profile_page.Generation();
    job->apply = ApplyProfile;
    if (TaskExecutor::Schedule([work = job.get(), size = UiSx(76) - 2 * UiSx(1), sync] {
            try {
                auto& data = *work->data;
                work->success = s_profile_page.IsCurrent(work->generation) &&
                                (sync ? DeviceProfileSync(data, size) : DeviceProfileLoad(data, size));
            } catch (const std::bad_alloc&) {
                work->success = false;
                ESP_LOGE(TAG, "operation=profile result=no_memory");
            }
            ScreenCompleteWork(work);
        }, kProfileTask)) {
        job.release();
        if (sync) {
            ScreenShowToast(LangString_DEVICE_PROFILE_FETCHING);
        }
    } else {
        ESP_LOGW(TAG, "operation=profile stage=schedule result=failed");
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=profile stage=schedule result=no_memory");
}

static void PollProfile() {
    auto& view = *s_profile;
    if (view.mount != SdAccessMountGeneration()) {
        view.mount = SdAccessMountGeneration();
        s_profile_page.CancelDetails();
        SettingsClearDeviceProfile();
        view.data.reset();
        lv_label_set_text(view.name, BOARD_NAME);
        SetProfilePhoto(view, {});
        LoadProfile(false);
    }
    if (view.sync && view.data && Board::GetInstance().IsNetworkReady()) {
        view.sync = false;
        LoadProfile(true);
    }
}

void SettingsCreateDeviceProfile(lv_obj_t* parent, lv_obj_t* name, int size, bool sync) {
    extern const uint8_t start[] asm("_binary_cloudzao_logo_png_start");
    extern const uint8_t end[] asm("_binary_cloudzao_logo_png_end");
    auto view = std::unique_ptr<SettingsProfileView>(new (std::nothrow) SettingsProfileView);
    if (!view || !DecodePngMemoryToL8(start, end - start, size * 2 / 3, size * 2 / 3, view->logo)) {
        ESP_LOGW(TAG, "operation=logo stage=decode result=unavailable");
        return;
    }
    // 默认标志随主题反色，机主头像保留原始灰度。
    const uint8_t ink = lv_color_luminance(UiColorForeground());
    const uint8_t paper = lv_color_luminance(UiColorBackground());
    for (auto& pixel : view->logo.pixels) {
        pixel = pixel >= 110 ? ink : paper;
    }
    auto* frame = lv_obj_create(parent);
    lv_obj_remove_style_all(frame);
    lv_obj_set_size(frame, size, size);
    lv_obj_set_style_radius(frame, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(frame, true, 0);
    lv_obj_set_style_border_width(frame, UiSx(1), 0);
    lv_obj_set_style_border_color(frame, UiColorForeground(), 0);
    lv_obj_remove_flag(frame, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_move_to_index(frame, 0);
    auto* image = lv_image_create(frame);
    lv_image_set_src(image, &view->logo.dsc);
    lv_obj_center(image);
    lv_obj_add_event_cb(image, [](lv_event_t* event) {
        delete static_cast<SettingsProfileView*>(lv_event_get_user_data(event));
    }, LV_EVENT_DELETE, view.get());
    s_profile = view.release();
    #if !CONFIG_PRODUCT_GLOBAL
    s_profile->image = image;
    s_profile->name = name;
    s_profile->sync = sync;
    s_profile->size = size - 2 * UiSx(1);
    s_profile->mount = SdAccessMountGeneration();
    s_profile_page.Bind(frame, {PollProfile, nullptr, nullptr, 300}, true);
    if (s_cached_mount == s_profile->mount) {
        ShowCachedProfile(*s_profile);
    } else {
        SettingsClearDeviceProfile();
    }
    LoadProfile(false);
    #else
    (void)name;
    (void)sync;
    #endif
}

static void BuildHardwareInfo(lv_obj_t* page, const esp_app_desc_t* app) {
    auto* section = SettingsCreateSection(page, LangString_SETTINGS_HARDWARE_INFO);
    auto* list = SettingsCreateListGroup(section);
    esp_chip_info_t chip = {};
    esp_chip_info(&chip);
    const char* model = LangString_COMMON_UNKNOWN;
    if (chip.model == CHIP_ESP32S3) {
        model = "ESP32-S3";
    } else if (chip.model == CHIP_ESP32S31) {
        model = "ESP32-S31";
    }
    SettingsCreateListRow(list, LangString_SETTINGS_ABOUT_CHIP, model);
    char value[96];
    std::snprintf(value, sizeof(value), LangString_SETTINGS_ABOUT_CORES_FMT, static_cast<unsigned>(chip.cores));
    SettingsCreateListRow(list, LangString_SETTINGS_ABOUT_CORES, value);

    uint32_t flash_size = 0;
    const auto flash_result = esp_flash_get_size(nullptr, &flash_size);
    if (flash_result == ESP_OK) {
        FormatFileSize(value, sizeof(value), flash_size, FileSizeStyle::Bytes);
    } else {
        ESP_LOGW(TAG, "operation=read_flash_size code=%d", flash_result);
    }
    SettingsCreateListRow(list, LangString_SETTINGS_ABOUT_FLASH, flash_result == ESP_OK ? value : LangString_COMMON_UNKNOWN);

    const auto psram = esp_psram_get_size();
    if (psram) {
        FormatFileSize(value, sizeof(value), psram, FileSizeStyle::Bytes);
    }
    SettingsCreateListRow(list, LangString_SETTINGS_ABOUT_PSRAM, psram ? value : LangString_SETTINGS_ABOUT_NONE);

    uint8_t mac[6] = {};
    const auto mac_result = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (mac_result == ESP_OK) {
        std::snprintf(value, sizeof(value), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        ESP_LOGW(TAG, "operation=read_mac code=%d", mac_result);
    }
    SettingsCreateListRow(list, LangString_SETTINGS_ABOUT_MAC, mac_result == ESP_OK ? value : LangString_COMMON_UNKNOWN);
    std::snprintf(value, sizeof(value), "%s %s", app->date, app->time);
    SettingsCreateListRow(list, LangString_SETTINGS_ABOUT_BUILD, value);
}

void SettingsAboutTab_Build(lv_obj_t* page, lv_event_cb_t open_binding) {
    s_check_gen.fetch_add(1);
    s_check_busy.store(false, std::memory_order_release);
    s_tab_alive.store(true, std::memory_order_release);

    auto* header = SettingsCreateSection(page, nullptr);
    SettingsNetworkTab_KeepConnected(header);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_ver(header, UiSy(10), 0);
    auto* model = lv_label_create(header);
    lv_label_set_text(model, BOARD_NAME);
    SettingsCreateDeviceProfile(header, model, UiSx(76), true);
    lv_obj_set_width(model, lv_pct(100));
    lv_label_set_long_mode(model, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(model, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(model, UiFont(), 0);
    lv_obj_set_style_text_color(model, UiColorForeground(), 0);

    auto* list = SettingsCreateListGroup(page);
    lv_obj_add_event_cb(list, [](lv_event_t*) { SettingsAboutTab_Reset(); }, LV_EVENT_DELETE, nullptr);
    DeviceBindingCreateRow(list, LangString_DEVICE_BIND_TITLE, open_binding);
    const auto* app = esp_app_get_description();
    char version[48];
    std::snprintf(version, sizeof(version), LangString_SETTINGS_ABOUT_FW_VER_FMT, app->version);
    SettingsCreateListRow(list, LangString_SETTINGS_ABOUT_FW, version, OnFirmwareRowClicked);
    BuildHardwareInfo(page, app);
}

void SettingsAboutTab_Reset() {
    s_tab_alive.store(false, std::memory_order_release);
    s_check_gen.fetch_add(1, std::memory_order_acq_rel);
    s_check_busy.store(false, std::memory_order_release);
    if (s_about_prompt) {
        OtaConfirmDialog::Dismiss();
        s_about_prompt = false;
    }
}
