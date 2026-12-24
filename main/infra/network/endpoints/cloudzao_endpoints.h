#pragma once

#ifdef __cplusplus
extern "C" {
#endif

extern const char cloudzao_log_upload_host[];
extern const char cloudzao_path_device_logs[];
extern const char cloudzao_app_store_url[];                        // 应用商店默认 API 基址
extern const char cloudzao_app_store_bug_reports_url[];            // 应用问题反馈地址，%s 为应用 ID
extern const char cloudzao_host[];                                 // 业务 API 基址
extern const char cloudzao_ota_url[];                              // OTA 检查地址
extern const char cloudzao_profile_url[];
extern const char cloudzao_profile_confirm_url[];
extern const char cloudzao_profile_rebuild_url[];
extern const char cloudzao_app_download_url[];
extern const char yunxin_ota_url[];                                // 云信 OTA 检查地址
extern const char yunxin_binding_url[];                            // 国际版云信扫码绑定完整地址
extern const char yunxin_websocket_url[];                          // 云信 WebSocket 基址
extern const char yunxin_app_key[];                                // 云信应用标识
extern const char yunxin_token[];                                  // 云信 WebSocket Token
extern const char cloudzao_dictionaries_url[];                     // 词表清单接口
extern const char cloudzao_book_tools_url[];                       // 书籍/字体转换工具页
extern const char cloudzao_resource_host[];                        // 公共资源域名
extern const char cloudzao_font_pack_download_url[];               // 扩展字库下载地址
extern const char cloudzao_path_asr_transcribe[];                  // ASR 转写上传
extern const char cloudzao_path_checklist_items_all[];             // 全部待办
extern const char cloudzao_path_checklist_item_prefix[];           // 待办项前缀
extern const char cloudzao_path_checklist_item_complete_suffix[];  // 待办项完成后缀
extern const char cloudzao_path_weather_latest[];                  // 实时天气
extern const char cloudzao_path_device_settings_tts[];             // TTS 偏好
extern const char cloudzao_audiobook_preview_url[];                // 听书音色试听完整地址
extern const char cloudzao_audiobook_voices_url[];                 // 听书音色列表完整地址
extern const char cloudzao_audiobook_ws_url[];                     // 听书 WebSocket 地址
extern const char cloudzao_push_resources_host[];                  // 推送资源 API 基址
extern const char cloudzao_path_push_resources_next[];             // 下一条推送
extern const char cloudzao_path_push_resources[];                  // 推送队列删除
extern const char cloudzao_reading_sync_url[];                     // 阅读进度同步地址
extern const char cloudzao_plan_balance_url[];                     // 设备套餐余额查询地址
extern const char cloudzao_vision_upload_host[];                   // 视觉上传基址
extern const char cloudzao_path_vision_upload[];                   // 视觉上传路径

extern const char cloudzao_workbuddy_host[];                         // WorkBuddy 服务配置
extern const char cloudzao_path_workbuddy_authorization[];           // WorkBuddy 设备授权
extern const char cloudzao_path_workbuddy_authorization_sessions[];  // WorkBuddy 扫码授权会话
extern const char cloudzao_path_workbuddy_text_turn[];               // WorkBuddy 服务配置
extern const char cloudzao_path_workbuddy_asr_stream[];              // WorkBuddy 服务配置
extern const char cloudzao_path_workbuddy_local_messages[];          // WorkBuddy 服务配置
extern const char cloudzao_path_workbuddy_local_status[];            // WorkBuddy 服务配置
extern const char cloudzao_path_workbuddy_local_reply[];             // WorkBuddy 服务配置

#ifdef __cplusplus
}
#endif
