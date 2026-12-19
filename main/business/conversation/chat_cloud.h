#pragma once

#include <atomic>
#include <new>
#include <esp_log.h>
#include "sdkconfig.h"
#include "infra/network/cloud_configuration.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/storage/settings.h"
#include "sysmgmt/storage/user_config.h"

enum class ChatCloudProvider { Baiwen = 0, Yunxin = 2 };
inline constexpr ChatCloudProvider kChatCloudDefaultProvider =
    static_cast<ChatCloudProvider>(BOARD_CHAT_PROVIDER_DEFAULT);
static_assert(BOARD_CHAT_PROVIDER_DEFAULT == 0 || BOARD_CHAT_PROVIDER_DEFAULT == 2);

inline ChatCloudProvider ChatCloudDetailactive = kChatCloudDefaultProvider;
inline std::atomic<bool> chat_cloud_detail_local_tts{true};

/** @brief 在内部 RAM 启动任务中加载云服务配置，须先于界面和网络任务执行 */
inline void ChatCloudInitializeFromNvs() {
    Settings settings(kChatCloudNvsNamespace);
    const int stored = settings.GetInt("provider", static_cast<int>(kChatCloudDefaultProvider));
    const bool supported = stored == static_cast<int>(ChatCloudProvider::Baiwen) ||
                           stored == static_cast<int>(ChatCloudProvider::Yunxin);
    const auto provider = supported ? static_cast<ChatCloudProvider>(stored) : kChatCloudDefaultProvider;
    ChatCloudDetailactive = provider;
    chat_cloud_detail_local_tts.store(
        provider != ChatCloudProvider::Yunxin || settings.GetBool("yx_tts", true), std::memory_order_release);
}

/** @brief 获取本次启动正在使用的云服务 */
inline ChatCloudProvider ChatCloudActiveProvider() {
    return ChatCloudDetailactive;
}

/** @brief 查询当前服务是否为网易云信 */
inline bool ChatCloudIsYunxin() {
    return ChatCloudActiveProvider() == ChatCloudProvider::Yunxin;
}

/** @brief 读取当前服务已成功保存的本地播报开关 */
inline bool ChatCloudLocalTtsEnabled() {
    return chat_cloud_detail_local_tts.load(std::memory_order_acquire);
}

/** @brief 查询当前服务是否允许语音播报 */
inline bool ChatCloudSpeechPlaybackEnabled() {
    return !ChatCloudIsYunxin() || ChatCloudLocalTtsEnabled();
}

/**
 * @brief 在内部 RAM 任务中保存本地播报开关，成功提交后才更新内存状态
 * @return 成功返回 true；失败保留原开关，百问服务的播报设置由远端管理。
 */
inline bool ChatCloudSaveLocalTtsEnabled(bool enabled) try {
    if (!ChatCloudIsYunxin()) {
        return false;
    }
    Settings settings(kChatCloudNvsNamespace, true);
    if (!settings.SetBool("yx_tts", enabled) || !settings.Commit()) {
        return false;
    }
    chat_cloud_detail_local_tts.store(enabled, std::memory_order_release);
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE("ChatCloud", "operation=save_local_tts result=no_memory");
    return false;
}

/** @brief 查询当前服务是否具备建立会话所需的配置 */
inline bool ChatCloudAvailable() {
    return ChatCloudIsYunxin() || ApiHasHost();
}

/** @brief 获取当前服务的 WebSocket 配置域 */
inline const char* ChatCloudWebsocketNamespace() {
    return ChatCloudIsYunxin() ? "yx_websocket" : "websocket";
}

/** @brief 获取当前服务的 MQTT 配置域 */
inline const char* ChatCloudMqttNamespace() {
    return ChatCloudIsYunxin() ? "yx_mqtt" : "mqtt";
}

/** @brief 根据当前设备标识生成云信实时服务入口，仅用于网络请求 */
inline std::string ChatCloudYunxinWebsocketUrl(const std::string& mac) {
    return std::string(yunxin_websocket_url) + "?device_id=" + mac + "&app_key=" + yunxin_app_key;
}

/** @brief 为基础设施提供本次会话的产品配置快照，不记录凭据。 */
inline CloudConfiguration ChatCloudConfiguration(const std::string& device_id) {
    CloudConfiguration config;
    config.available = ChatCloudAvailable();
    config.separate_chat_configuration = ChatCloudIsYunxin();
    config.websocket_namespace = ChatCloudWebsocketNamespace();
    config.mqtt_namespace = ChatCloudMqttNamespace();
    if (ChatCloudIsYunxin()) {
        config.chat_configuration_url = yunxin_ota_url;
        config.websocket_url = ChatCloudYunxinWebsocketUrl(device_id);
        config.websocket_token = yunxin_token;
        config.websocket_version = 1;
    }
    return config;
}
