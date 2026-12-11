#include <new>
#include <utility>
#include "mcp_tools.h"
#include "sysmgmt/tasks/task_executor.h"
#include "infra/protocols/mcp/mcp_server.h"
#include "boards/common/board/board.h"
#include "boards/common/audio/audio_codec.h"
#include "boards/common/camera/camera.h"
#include "boards/common/display/backlight.h"
#include "business/conversation/vision/camera_vision.h"
#include "lang_literals.h"

static CameraVision s_vision;

void InitializeDeviceMcpTools(Board& board, const McpToolActions& actions,
                              std::function<void(const std::string&)> send) {
    auto& server = McpServer::GetInstance();
    auto& vision = s_vision;
    server.Configure({std::move(send),
                      [](std::function<void()> task) { return TaskExecutor::Schedule(std::move(task)); },
                      [](const std::string& url, const std::string& token) { s_vision.Configure(url, token); }});
    server.AddTool("self.get_device_status",
                   LangLiteral_MCP_TOOL_GET_DEVICE_STATUS,
                   PropertyList(), [&board](const PropertyList&) -> ReturnValue {
                       std::string status = board.GetDeviceStatusJson();
                       if (status.empty()) {
                           throw std::bad_alloc();
                       }
                       return status;
                   });

    server.AddTool("self.audio_speaker.set_volume",
                   LangLiteral_MCP_TOOL_SET_SPEAKER_VOLUME,
                   PropertyList({Property("volume", kPropertyTypeInteger, 0, 100)}),
                   [&board](const PropertyList& properties) -> ReturnValue {
                       auto* codec = board.GetAudioCodec();
                       if (codec == nullptr) {
                           return false;
                       }
                       const int volume = properties["volume"].value<int>();
                       codec->SetOutputVolume(volume);
                       return true;
                   });

    if (auto* backlight = board.GetBacklight()) {
        server.AddTool("self.screen.set_brightness", LangLiteral_MCP_TOOL_SET_SCREEN_BRIGHTNESS,
                       PropertyList({Property("brightness", kPropertyTypeInteger, 0, 100)}),
                       [backlight](const PropertyList& properties) -> ReturnValue {
                           backlight->SetBrightness(static_cast<uint8_t>(properties["brightness"].value<int>()), true);
                           return true;
                       });
    }

    if (auto* camera = board.GetCamera()) {
        server.AddTool("self.camera.take_photo",
                       LangLiteral_MCP_TOOL_TAKE_PHOTO,
                       PropertyList({Property("question", kPropertyTypeString)}),
                       [camera, &vision](const PropertyList& properties) -> ReturnValue {
                           return vision.TakePhoto(*camera, properties["question"].value<std::string>());
                       });
    }

    server.AddUserOnlyTool("self.get_system_info", LangLiteral_MCP_TOOL_GET_SYSTEM_INFORMATION, PropertyList(),
                           [&board](const PropertyList&) -> ReturnValue {
                               std::string info = board.GetSystemInfoJson();
                               if (info.empty()) {
                                   throw std::bad_alloc();
                               }
                               return info;
                           });

    if (actions.reboot) {
        server.AddUserOnlyTool("self.reboot", LangLiteral_MCP_TOOL_REBOOT_THE_SYSTEM, PropertyList(),
                               [request = actions.reboot](const PropertyList&) -> ReturnValue { return request(); });
    }

    if (actions.upgrade) {
        server.AddUserOnlyTool("self.upgrade_firmware",
                               LangLiteral_MCP_TOOL_DOWNLOAD_AND_INSTALL_FIRMWARE_THEN_REBOOT,
                               PropertyList({Property("url", kPropertyTypeString)}),
                               [request = actions.upgrade](const PropertyList& properties) -> ReturnValue {
                                   return request(properties["url"].value<std::string>());
                               });
    }
}
