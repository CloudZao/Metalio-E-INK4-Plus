#include <cerrno>
#include <cctype>
#include <climits>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <strings.h>
#include <sys/stat.h>
#include <esp_log.h>
#include <esp_timer.h>
#include "device_profile.h"
#include "boards/common/board/board.h"
#include "business/transfer/sd_files.h"
#include "infra/image/image_stream.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/network/http/http_download_file.h"
#include "infra/storage/json_file.h"
#include "infra/storage/sd_file_commit.h"
#include "infra/storage/settings.h"

#define TAG "DeviceProfile"

static std::string Directory() {
    auto id = ApiDeviceId();
    std::erase(id, ':');
    if (id.size() != 12) {
        return {};
    }
    for (auto& c : id) {
        c = std::toupper(static_cast<unsigned char>(c));
    }
    return SD_PATH_DEVICE "/" + id;
}

static bool ClearOwner(const std::string& dir) {
    if (dir.empty()) {
        return false;
    }
    struct stat st{};
    if (stat(dir.c_str(), &st) != 0) {
        if (errno == ENOENT) {
            return true;
        }
        ESP_LOGE(TAG, "operation=clear stage=stat errno=%d", errno);
        return false;
    }
    const auto result = SdFileDelete(dir.c_str(), true, nullptr, nullptr);
    if (result != SdFileStatus::Ok) {
        ESP_LOGE(TAG, "operation=clear stage=delete result=%d", static_cast<int>(result));
        return false;
    }
    return true;
}

bool DeviceProfileReset(bool mounted) try {
    Settings store("device_profile", true);
    const int epoch = store.GetInt("epoch");
    if (store.ReadFailed() || !store.SetInt("epoch", epoch == INT_MAX ? 1 : epoch + 1) ||
        !store.Commit() || (mounted && !ClearOwner(Directory()))) {
        ESP_LOGE(TAG, "operation=reset result=failed");
        return false;
    }
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=reset result=no_memory");
    return false;
}

static int Number(const cJSON* root, const char* key) {
    const auto* n = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsNumber(n) && n->valueint == n->valuedouble ? n->valueint : -1;
}

static const char* Text(const cJSON* root, const char* key) {
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, key));
}

static bool Current(const DeviceProfile& data) {
    Settings store("device_profile");
    return data.mount == SdAccessMountGeneration() && store.GetInt("epoch") == data.epoch && !store.ReadFailed();
}

bool DeviceProfileLoad(DeviceProfile& data, int size) {
    SdAccessTransaction access;
    const auto dir = Directory();
    if (!access || dir.empty()) {
        return false;
    }
    Settings store("device_profile");
    data.epoch = store.GetInt("epoch");
    data.mount = SdAccessMountGeneration();
    JsonFileRoot json(nullptr, cJSON_Delete);
    if (store.ReadFailed() || !ReadJsonFile(TAG, (dir + "/profile.json").c_str(), 4096, json)) {
        return false;
    }
    if (!json) {
        data.rebuild = data.epoch != 0;
        return true;
    }
    const char* owner = Text(json.get(), "binding_id");
    const char* nickname = Text(json.get(), "nickname");
    if (Number(json.get(), "epoch") != data.epoch || !owner || !nickname) {
        data.rebuild = true;
        return ClearOwner(dir);
    }
    data.owner = owner;
    data.nickname = nickname;
    data.picture = Number(json.get(), "avatar_version");
    data.profile = Number(json.get(), "profile_version");
    data.has_avatar = Number(json.get(), "has_avatar") == 1;
    data.rebuild = Number(json.get(), "rebuild") == 1;
    if (data.has_avatar) {
        if (DecodePngFileToL8((dir + "/avatar.png").c_str(), size, size, data.avatar)) {
            return true;
        }
        ESP_LOGW(TAG, "operation=load stage=avatar result=unavailable");
        data.avatar.Reset();
        data.has_avatar = false;
        data.rebuild = true;
        data.picture = 0;
    }
    return true;
}

static bool Save(const DeviceProfile& data, const std::string& dir) {
    JsonFileRoot json(cJSON_CreateObject(), cJSON_Delete);
    auto* j = json.get();
    return j && cJSON_AddNumberToObject(j, "epoch", data.epoch) &&
           cJSON_AddStringToObject(j, "binding_id", data.owner.c_str()) &&
           cJSON_AddStringToObject(j, "nickname", data.nickname.c_str()) &&
           cJSON_AddNumberToObject(j, "avatar_version", data.picture) &&
           cJSON_AddNumberToObject(j, "profile_version", data.profile) &&
           cJSON_AddNumberToObject(j, "has_avatar", data.has_avatar) &&
           cJSON_AddNumberToObject(j, "rebuild", data.rebuild) &&
           WriteJsonFile(TAG, SD_PATH_DEVICE, (dir + "/profile.json").c_str(), j, dir.c_str());
}

static bool Request(std::string& out, const char* url, const char* body) {
    if (!url || !*url) {
        ESP_LOGD(TAG, "operation=sync stage=config result=unconfigured");
        return false;
    }
    auto* network = Board::GetInstance().GetNetwork();
    if (!network || !Board::GetInstance().IsNetworkReady()) {
        ESP_LOGW(TAG, "operation=sync stage=network result=unavailable");
        return false;
    }
    auto http = network->CreateHttp(0);
    if (!http) {
        ESP_LOGW(TAG, "operation=sync stage=create_client result=failed");
        return false;
    }
    struct Close {
        Http* client;
        ~Close() { client->Close(); }
    } close{http.get()};
    if (body) {
        ApiApplyJsonHeaders(http);
        http->SetContent(std::string(body));
    } else {
        ApiApplyCommonHeaders(http);
    }
    http->SetHeader("Accept", "application/json");
    http->SetTimeout(10000);
    http->SetRequestDeadline(esp_timer_get_time() + 10000000);
    if (!http->Open(body ? "POST" : "GET", url)) {
        ESP_LOGW(TAG, "operation=sync stage=open error=%d", http->GetLastError());
        return false;
    }
    const int status = http->GetStatusCode();
    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "operation=sync status=%d", status);
        return false;
    }
    char block[512];
    for (;;) {
        int n = http->Read(block, sizeof(block));
        if (!n && !out.empty()) {
            return true;
        }
        if (n <= 0 || out.size() + n > 32768) {
            ESP_LOGW(TAG, "operation=sync stage=read result=invalid");
            return false;
        }
        out.append(block, n);
    }
}

static JsonFileRoot Exchange(const char* url, const char* body = nullptr) {
    JsonFileRoot root(nullptr, cJSON_Delete);
    std::string response;
    if (Request(response, url, body)) {
        root.reset(cJSON_ParseWithLengthOpts(response.c_str(), response.size() + 1, nullptr, true));
        const int code = Number(root.get(), "code");
        if (code != 0) {
            ESP_LOGW(TAG, "operation=sync stage=response code=%d", code);
            root.reset();
        }
    }
    return root;
}

static bool IsTrustedAvatarUrl(std::string_view url) {
    const bool secure = url.starts_with("https://");
    if ((!secure && !url.starts_with("http://")) || url.find_first_of(" \t\r\n\\#") != std::string_view::npos) {
        return false;
    }
    url.remove_prefix(secure ? 8 : 7);
    const auto path = url.find_first_of("/?");
    auto host = url.substr(0, path);
    const std::string_view port = secure ? ":443" : ":80";
    if (host.ends_with(port)) {
        host.remove_suffix(port.size());
    }
    return !host.empty() && host.size() == std::strlen(cloudzao_resource_host) &&
           strncasecmp(host.data(), cloudzao_resource_host, host.size()) == 0;
}

static bool DownloadAvatar(const cJSON* avatar, const std::string& path, int size, RasterImage& image) {
    const char* url = Text(avatar, "url");
    if (!url || !IsTrustedAvatarUrl(url)) {
        return false;
    }
    const auto tmp = path + ".tmp";
    std::string error;
    if (!DownloadHttpToFile(url, tmp.c_str(), nullptr, 0, nullptr, nullptr, error, nullptr, nullptr,
                            HttpDownloadIdentity::Anonymous)) {
        return false;
    }
    const auto* bytes = cJSON_GetObjectItemCaseSensitive(avatar, "size");
    struct stat st{};
    const bool complete = !bytes || (cJSON_IsNumber(bytes) && stat(tmp.c_str(), &st) == 0 &&
                                     st.st_size == bytes->valuedouble);
    if (complete && DecodePngFileToL8(tmp.c_str(), size, size, image) &&
        SdCommitFile(tmp, path, true) == SdCommitResult::Ok) {
        return true;
    }
    if (std::remove(tmp.c_str()) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "operation=sync stage=cleanup errno=%d", errno);
    }
    image.Reset();
    return false;
}

bool DeviceProfileSync(DeviceProfile& data, int size) {
    const auto dir = Directory();
    if (dir.empty() || !Current(data)) {
        return false;
    }
    const bool rebuild = data.rebuild;
    auto root = Exchange(rebuild ? kApiProfileRebuildUrl : kApiProfileUrl);
    if (!root) {
        return false;
    }
    auto* j = cJSON_GetObjectItemCaseSensitive(root.get(), "data");
    const int bound = Number(j, "bound");
    const auto* owner = Text(j, "binding_id");
    if (bound != 0 && (bound != 1 || !owner || !*owner || std::strlen(owner) > 256)) {
        ESP_LOGW(TAG, "operation=sync stage=binding result=invalid");
        return false;
    }
    const bool profile_update = Number(j, "profile_update") == 1;
    const bool avatar_update = Number(j, "avatar_update") == 1;
    data.owner_changed = bound ? data.owner != owner : !data.owner.empty();
    if (!data.owner_changed && !rebuild && (!bound || (!profile_update && !avatar_update))) {
        return true;
    }
    SdAccessTransaction access;
    if (!access || !Current(data)) {
        return false;
    }
    if (data.owner_changed) {
        if (!ClearOwner(dir)) {
            return false;
        }
        data.nickname.clear();
        data.has_avatar = false;
        data.picture = data.profile = 0;
        data.owner = bound ? owner : "";
    }
    if (!bound) {
        data.rebuild = false;
        return !data.epoch || Save(data, dir);
    }
    data.rebuild = data.owner_changed && !rebuild && (!profile_update || !avatar_update);
    bool dirty = data.owner_changed || rebuild;
    auto* profile = cJSON_GetObjectItemCaseSensitive(j, "profile");
    auto* avatar = cJSON_GetObjectItemCaseSensitive(j, "avatar");
    const auto* name = Text(profile, "nickname");
    const int version = Number(profile, "version");
    const int picture = Number(avatar, "version");
    const int enabled = Number(avatar, "enabled");
    data.ack_profile = profile_update && name && std::strlen(name) <= 256 && version > 0;
    if (data.ack_profile && (data.profile != version || data.nickname != name)) {
        data.nickname = name;
        data.profile = version;
        dirty = true;
    }
    if (avatar_update && picture > 0 && Number(avatar, "ready") == 1 && (enabled == 0 || enabled == 1)) {
        const auto path = dir + "/avatar.png";
        const bool changed = picture != data.picture || data.has_avatar != (enabled == 1);
        if (!changed) {
            data.ack_picture = true;
        } else if (!enabled) {
            data.ack_picture = std::remove(path.c_str()) == 0 || errno == ENOENT;
            if (!data.ack_picture) {
                ESP_LOGE(TAG, "operation=sync stage=remove_avatar errno=%d", errno);
            }
        } else {
            data.ack_picture = SdEnsureDirectory(SD_PATH_DEVICE) && SdEnsureDir(dir.c_str()) &&
                               DownloadAvatar(avatar, path, size, data.avatar);
            if (!data.ack_picture) {
                ESP_LOGW(TAG, "operation=sync stage=avatar result=failed");
            }
        }
        if (data.ack_picture && changed) {
            data.picture = picture;
            data.has_avatar = enabled == 1;
            dirty = true;
        }
    }
    if (dirty && !Save(data, dir)) {
        ESP_LOGE(TAG, "operation=sync stage=save result=failed");
        return false;
    }
    return true;
}

void DeviceProfileConfirm(const DeviceProfile& data) {
    if (!Current(data)) {
        return;
    }
    JsonFileRoot json(cJSON_CreateObject(), cJSON_Delete);
    auto* j = json.get();
    if (!j || !cJSON_AddStringToObject(j, "binding_id", data.owner.c_str()) ||
        (data.ack_picture && !cJSON_AddNumberToObject(j, "avatar_version", data.picture)) ||
        (data.ack_profile && !cJSON_AddNumberToObject(j, "profile_version", data.profile))) {
        ESP_LOGE(TAG, "operation=confirm result=no_memory");
        return;
    }
    std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(j), cJSON_free);
    if (!text || !Exchange(kApiProfileConfirmUrl, text.get())) {
        ESP_LOGW(TAG, "operation=confirm result=deferred");
    }
}
