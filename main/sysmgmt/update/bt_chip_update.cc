#include "bt_chip_update.h"

#include <atomic>
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "assets/lang_config.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/audio/bluetooth/bt_chip_ota.h"
#include "boards/common/input/input.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "infra/storage/sd_paths.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/power/standby_presentation.h"
#include "sysmgmt/system_control.h"
#include "sysmgmt/system_notice.h"
#include "sysmgmt/system_state.h"
#include "sysmgmt/update/firmware_update.h"
#include "sysmgmt/update/update_presentation.h"

static constexpr const char* TAG = "BtChipUpdate";
static constexpr uint32_t kTaskStackBytes = 6144;  // SD 读写需内部 RAM 栈
static constexpr int kVersionWaitMs = 1500;        // 等待版本查询应答
static constexpr int kAudioStopTimeoutMs = 30000;  // 等待音频任务退出
static constexpr int kVersionQueryAttempts = 20;   // 串口事务忙时重试版本查询

static std::atomic<bool> s_busy{false};

static void ReadCurrentVersion(char* version, size_t capacity) {
    const int64_t deadline = esp_timer_get_time() + int64_t(kVersionWaitMs) * 1000;
    while (!BluetoothAudio_GetVersion(version, capacity)) {
        if (esp_timer_get_time() >= deadline) {
            snprintf(version, capacity, "%s", "—");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static bool StopAudio() {
    auto& audio = AudioRuntime::GetInstance();
    audio.StopIfRunning();
    const int64_t deadline = esp_timer_get_time() + int64_t(kAudioStopTimeoutMs) * 1000;
    while (audio.HasWork()) {
        if (esp_timer_get_time() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return true;
}

void BtChipUpdate::CheckAndUpgrade(bool manual) {
    const char* path = SD_PATH_BT_OTA_FIRMWARE;
    struct stat st{};
    if (!SdCardManager::GetInstance().IsMounted() || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        ESP_LOGI(TAG, "operation=check result=no_package");
        if (manual) {
            OtaConfirmDialog::ShowMissingPackageNotice();
        }
        return;
    }
    if (!BtChipOta_ValidateFile(path, nullptr)) {
        UiShowSystemAlert(LangString_ERROR, LangString_BT_OTA_FILE_INVALID, "circle_xmark");
        return;
    }
    char version[48];
    ReadCurrentVersion(version, sizeof(version));
    if (FirmwareUpdate::GetInstance().IsBusy() || SystemState::GetInstance().Phase() == SystemPhase::Restarting) {
        return;
    }
    const auto choice = OtaConfirmDialog::ShowBlocking(version, "", OtaConfirmDialog::Mode::BtSd);
    if (choice != OtaConfirmDialog::Choice::Upgrade) {
        ESP_LOGI(TAG, "upgrade not confirmed choice=%d", int(choice));
        return;
    }

    PowerNeedHold power(PowerNeed::OtaDownload);
    if (!StopAudio()) {
        ESP_LOGW(TAG, "operation=prepare stage=audio result=busy");
        UiShowSystemAlert(LangString_ERROR, LangString_UPGRADE_FAILED, "circle_xmark");
        return;
    }
    InputSamplingPause touch_pause;
    if (!SystemState::GetInstance().BeginUpdate()) {
        ESP_LOGW(TAG, "operation=prepare result=lifecycle_changed");
        return;
    }
    if (!OtaUpgradeScreen::Show(version, "")) {
        ESP_LOGW(TAG, "upgrade UI show incomplete; continuing with keys locked");
    }
    OtaUpgradeScreen::SetProgress(0);

    const BtChipOtaError error = BtChipOta_Run(path, [](int percent) { OtaUpgradeScreen::SetProgress(percent); });
    if (error == BtChipOtaError::None) {
        OtaUpgradeScreen::SetProgress(100);
        OtaUpgradeScreen::SetHint(LangString_OTA_SUCCESS_REBOOT);
        vTaskDelay(pdMS_TO_TICKS(1200));
        if (unlink(path) != 0) {
            ESP_LOGW(TAG, "failed to remove %s: errno=%d", path, errno);
        }
    } else {
        ESP_LOGE(TAG, "upgrade failed stage=%s", BtChipOta_ErrorName(error));
        OtaUpgradeScreen::SetHint(LangString_UPGRADE_FAILED);
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
    // 芯片可能仍停在 OTA 模式，整机重启后由开机流程复位蓝牙芯片并重新下发模式
    SystemRequestReboot();
}

/** @brief 开机时芯片先复位并配置模式，结束后才能可靠应答版本查询和进入 OTA */
static void PrepareBootCheck() {
    BluetoothAudio_WaitModeReady(kBluetoothAudioInitWaitMs);
    while (StandbyPresentation::IsActive()) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    for (int attempt = 0; attempt < kVersionQueryAttempts; ++attempt) {
        if (BluetoothAudio_QueryVersion() != ESP_ERR_TIMEOUT) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void BtChipUpdate::UpdateTask(void* argument) {
    if (argument != nullptr) {
        PrepareBootCheck();
    } else {
        BluetoothAudio_QueryVersion();
    }
    CheckAndUpgrade(argument == nullptr);
    s_busy.store(false, std::memory_order_release);
    vTaskDelete(nullptr);
}

bool BtChipUpdate::RequestFromSd() {
    return StartTask(false);
}

bool BtChipUpdate::RequestOnBoot() {
    struct stat st{};
    if (!SdCardManager::GetInstance().IsMounted() || stat(SD_PATH_BT_OTA_FIRMWARE, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    return StartTask(true);
}

bool BtChipUpdate::StartTask(bool boot) {
    static int boot_marker = 0;
    bool idle = false;
    if (!s_busy.compare_exchange_strong(idle, true, std::memory_order_acq_rel)) {
        return false;
    }
    if (FirmwareCreateTask(UpdateTask, "bt_chip_update", kTaskStackBytes, boot ? &boot_marker : nullptr, 5, nullptr,
                           tskNO_AFFINITY, 0) != pdPASS) {
        ESP_LOGE(TAG, "operation=request result=task_create_failed");
        s_busy.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

bool BtChipUpdate::IsBusy() {
    return s_busy.load(std::memory_order_acquire);
}
