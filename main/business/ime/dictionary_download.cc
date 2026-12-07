#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <sys/stat.h>
#include <unistd.h>
#include <cJSON.h>
#include <esp_log.h>
#include <esp_vfs_fat.h>
#include "dictionary_download.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "assets/lang_app_store.h"
#include "boards/common/board/board.h"
#include "boards/common/storage/sd_access.h"
#include "infra/diagnostics/firmware_memory.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/network/http/http_download_file.h"
#include "infra/storage/sd_file_commit.h"
#include "infra/storage/sd_paths.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "DictionaryDownload";
static std::weak_ptr<DictionaryDownloadRequest> s_download; // 仅由 UI 线程提交，工作任务持有寿命

static void SetDictionaryError(DictionaryDownloadRequest& request, const char* message) {
    std::snprintf(request.error, sizeof(request.error), "%s", message);
}

static bool ParseDictionaryInfo(const std::string& body, const std::string& file_name, std::string& url, uint64_t& size) {
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_ParseWithLength(body.data(), body.size()), cJSON_Delete);
    auto* code = cJSON_GetObjectItemCaseSensitive(root.get(), "code");
    auto* entries = cJSON_GetObjectItemCaseSensitive(root.get(), "data");
    if (!cJSON_IsNumber(code) || code->valuedouble != 0 || !cJSON_IsArray(entries)) {
        return false;
    }
    cJSON* entry = nullptr;
    cJSON_ArrayForEach(entry, entries) {
        auto* name = cJSON_GetObjectItemCaseSensitive(entry, "fileName");
        if (!cJSON_IsString(name) || file_name != name->valuestring) {
            continue;
        }
        auto* address = cJSON_GetObjectItemCaseSensitive(entry, "downloadUrl");
        auto* length = cJSON_GetObjectItemCaseSensitive(entry, "size");
        if (!cJSON_IsString(address)) {
            return false;
        }
        const std::string endpoint = cloudzao_dictionaries_url;
        const auto slash = endpoint.find('/', sizeof("https://") - 1);
        if (slash == std::string::npos || std::strncmp(address->valuestring, endpoint.c_str(), slash + 1) != 0) {
            return false;
        }
        if (cJSON_IsString(length)) {
            const char* begin = length->valuestring;
            const char* end = begin + std::strlen(begin);
            const auto parsed = std::from_chars(begin, end, size);
            if (parsed.ec != std::errc{} || parsed.ptr != end) {
                return false;
            }
        } else if (cJSON_IsNumber(length) && std::isfinite(length->valuedouble) &&
                   length->valuedouble == std::trunc(length->valuedouble) &&
                   length->valuedouble > 0 && length->valuedouble <= INT32_MAX) {
            size = static_cast<uint64_t>(length->valuedouble);
        }
        if (size == 0 || size > INT32_MAX) {
            return false;
        }
        url = address->valuestring;
        return true;
    }
    return false;
}

static bool ReadDictionaryInfo(DictionaryDownloadRequest& request, std::string& url, uint64_t& size) {
    auto network = Board::GetInstance().GetNetwork();
    auto http = network ? network->CreateHttp(0) : nullptr;
    if (!http) {
        return false;
    }
    DownloadGate::Binding binding(&request.gate, http.get(), true);
    if (!binding) {
        return false;
    }
    http->SetTimeout(15000);
    ApiApplyCommonHeaders(http);
    if (!http->Open("GET", cloudzao_dictionaries_url)) {
        return false;
    }
    const int status = http->GetStatusCode();
    if (status != 200) {
        ESP_LOGE(TAG, "operation=catalog stage=http status=%d", status);
        SetDictionaryError(request, LangString_DICTIONARY_FETCH_FAILED);
        return false;
    }
    std::string body;
    char buffer[512];
    while (!request.gate.IsCancelled()) {
        const int bytes = http->Read(buffer, sizeof(buffer));
        if (bytes < 0 || body.size() + bytes > 64 * 1024) {
            return false;
        }
        if (bytes == 0) {
            break;
        }
        body.append(buffer, bytes);
    }
    if (request.gate.IsCancelled()) {
        return false;
    }
    return ParseDictionaryInfo(body, request.file_name, url, size);
}

static void RunDictionaryDownload(DictionaryDownloadRequest& request) {
    SdAccessTransaction transaction;
    if (!transaction) {
        LogStorageError(TAG, transaction.Error());
        SetDictionaryError(request, LangString_BOOK_STORAGE_UNAVAIL);
        return;
    }
    const unsigned mount = SdAccessMountGeneration();
    const auto cancelled = [&] {
        return request.gate.IsCancelled() || SdAccessIsQuiescing() || mount != SdAccessMountGeneration();
    };
    std::string url;
    uint64_t size = 0;
    if (cancelled()) {
        return;
    }
    if (!ReadDictionaryInfo(request, url, size)) {
        if (!cancelled()) {
            if (!request.error[0]) {
                ESP_LOGE(TAG, "operation=catalog result=unavailable_or_invalid");
            }
            SetDictionaryError(request, LangString_DICTIONARY_FETCH_FAILED);
        }
        return;
    }
    uint64_t total = 0, free = 0;
    const esp_err_t capacity = esp_vfs_fat_info(SD_MOUNT_POINT, &total, &free);
    if (capacity != ESP_OK || free < size || !SdEnsureDirectory(request.destination.substr(0, request.destination.find_last_of('/')).c_str())) {
        ESP_LOGE(TAG, "operation=download stage=storage code=%d enough_space=%d errno=%d", capacity, free >= size, errno);
        SetDictionaryError(request, free < size && capacity == ESP_OK ? LangString_STORAGE_FULL : LangString_BOOK_STORAGE_UNAVAIL);
        return;
    }
    const std::string temporary = request.destination + ".tmp";
    struct TemporaryFile {
        const std::string& path;
        ~TemporaryFile() {
            if (unlink(path.c_str()) != 0 && errno != ENOENT) {
                LogStorageError(TAG, StorageErrorFromErrno(StorageStage::Remove, errno));
            }
        }
    } cleanup{temporary};
    StorageError storage_error;
    std::string transfer_error;
    const bool transferred = DownloadHttpToFile(url.c_str(), temporary.c_str(), nullptr, size,
            [](int percent, void* context) {
                auto* request = static_cast<DictionaryDownloadRequest*>(context);
                request->percent.store(std::min(percent, 99));
                if (SdAccessIsQuiescing()) {
                    request->gate.RequestCancel();
                }
            }, &request, transfer_error, &request.gate, &storage_error);
    if (!transferred || cancelled()) {
        SetDictionaryError(request, transfer_error.c_str());
        if (!transferred && !cancelled() && !storage_error && transfer_error != LangString_BOOK_CHECKSUM_FAIL) {
            ESP_LOGE(TAG, "operation=download stage=transfer result=failed");
        }
        return;
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(temporary.c_str(), "rb"), &std::fclose);
    struct stat info{};
    if (!file || fstat(fileno(file.get()), &info) != 0 || static_cast<uint64_t>(info.st_size) != size ||
        !request.validate(file.get())) {
        ESP_LOGE(TAG, "operation=download stage=validate result=invalid");
        SetDictionaryError(request, LangString_BOOK_CHECKSUM_FAIL);
        return;
    }
    // 提交前关闭读句柄，沿用已有备份替换与失败恢复。
    file.reset();
    if (cancelled()) {
        return;
    }
    if (SdCommitFile(temporary, request.destination, true, {}, &storage_error) != SdCommitResult::Ok) {
        SetDictionaryError(request, LangString_CLOUD_SAVE_FAIL);
        return;
    }
    request.saved = true;
    request.percent.store(100);
    ESP_LOGI(TAG, "operation=download result=saved bytes=%llu", static_cast<unsigned long long>(size));
}

std::shared_ptr<DictionaryDownloadRequest> StartDictionaryDownload(const char* file_name, const char* destination,
                                                               bool (*validate)(FILE*), const char*& error) try {
    error = nullptr;
    if (!file_name || !SdIsValidFileName(file_name) || !destination || !std::strchr(destination, '/') || !validate) {
        error = LangString_BOOK_BAD_ARG;
        return {};
    }
    if (auto current = s_download.lock(); current && !current->completed.load()) {
        error = current->gate.IsCancelled() ? LangString_TRANSFER_CANCELLING : LangString_STORE_BUSY;
        return {};
    }
    auto& board = Board::GetInstance();
    if (!board.IsNetworkReady() || board.IsWifiConfigMode()) {
        error = board.GetNetworkErrorText(LangString_BOOK_NET_NOT_READY);
        return {};
    }
    if (!FirmwarePsramCanAllocate(64 * 1024, 4096)) {
        error = LangString_COMMON_MEMORY_RETRY;
        return {};
    }
    auto request = std::make_shared<DictionaryDownloadRequest>();
    request->mount = SdAccessMountGeneration();
    request->file_name = file_name;
    request->destination = destination;
    request->validate = validate;
    if (!TaskExecutor::Schedule([request] {
        {
            PowerNeedHold activity(PowerNeed::OtaDownload);
            try {
                RunDictionaryDownload(*request);
            } catch (const std::bad_alloc&) {
                ESP_LOGE(TAG, "operation=download stage=allocate result=no_memory");
                SetDictionaryError(*request, LangString_COMMON_MEMORY_RETRY);
            }
        }
        if (!request->saved && !request->error[0]) {
            request->gate.RequestCancel();
        }
        request->completed.store(true, std::memory_order_release);
    }, TaskDomain::Transfer)) {
        error = LangString_COMMON_MEMORY_RETRY;
        ESP_LOGE(TAG, "operation=download stage=schedule result=rejected");
        return {};
    }
    s_download = request;
    return request;
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=download stage=submit result=no_memory");
    error = LangString_COMMON_MEMORY_RETRY;
    return {};
}

void CancelDictionaryDownload(const std::shared_ptr<DictionaryDownloadRequest>& request) try {
    if (!request || request->completed.load(std::memory_order_acquire)) {
        return;
    }
    request->gate.RequestCancel();
    if (!TaskExecutor::Schedule([request] { request->gate.AbortBoundHttp(); }, TaskDomain::Cleanup)) {
        ESP_LOGW(TAG, "operation=cancel stage=schedule result=rejected action=wait_timeout");
    }
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "operation=cancel stage=allocate result=no_memory action=wait_timeout");
}
