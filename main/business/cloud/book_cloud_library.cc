#include <esp_log.h>
#include <unistd.h>
#include "business/cloud/book_cloud_library.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "infra/storage/sd_file_commit.h"
#include "boards/common/board/board.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "infra/storage/sd_paths.h"
#include "business/reader/book_cover_sidecar.h"
#include "business/reader/book_library.h"
#include "infra/network/http/http_download_file.h"
#include "sysmgmt/power/policy/power_policy.h"

static constexpr const char* TAG = "BookCloud";

std::string CloudBookTask::FileExtension() const {
    if (format == "EBOOK_V1" || format == "EBOOK") {
        return ".ebook";
    }
    if (format == "EPUB") {
        return ".epub";
    }
    if (format == "TXT") {
        return ".txt";
    }
    return ".ebook";
}

std::string CloudBookTask::LocalPath() const {
    std::string path = SD_PATH_BOOKS;
    if (!path.empty() && path.back() != '/') {
        path.push_back('/');
    }
    // 优先用接口 name（如「三国志.ebook」）；去掉路径分隔，避免穿越目录
    std::string file = name;
    if (!file.empty()) {
        const size_t slash = file.find_last_of("/\\");
        if (slash != std::string::npos) {
            file = file.substr(slash + 1);
        }
    }
    if (file.empty() || file == "." || file == "..") {
        file = book_id.empty() ? "book" : book_id;
        file.append(FileExtension());
    } else if (DetectFormatByPath(file.c_str()) == BookFormat::kUnknown) {
        // name 无已知扩展名时补上，保证书库扫描能识别
        file.append(FileExtension());
    }
    if (!SdIsValidFileName(file.c_str())) {
        return {};
    }
    path.append(file);
    return path;
}

bool DownloadCloudBook(const CloudBookTask& task, std::string& err_out, CloudDownloadProgressFn on_progress,
                       void* progress_user, DownloadGate* gate, const char* save_path,
                       bool overwrite) {
    err_out.clear();
    PowerNeedHold hold_net(PowerNeed::OtaDownload);
    if (gate != nullptr && gate->IsCancelled()) {
        err_out = LangString_BOOK_CANCELLED;
        return false;
    }
    if (!Board::GetInstance().EnsureNetworkReady()) {
        err_out = LangString_BOOK_NET_NOT_READY;
        return false;
    }
    if (!SdCardManager::GetInstance().IsMounted()) {
        err_out = LangString_BOOK_NO_SD_SHORT;
        return false;
    }
    if (!SdEnsureAppLayout()) {
        err_out = LangString_BOOK_STORAGE_UNAVAIL;
        return false;
    }
    if (task.download_url.empty()) {
        err_out = LangString_BOOK_NO_DOWNLOAD_URL;
        return false;
    }

    const std::string final_path = save_path != nullptr ? save_path : task.LocalPath();
    // 必须落在书库目录下，防止异常 name 写出目录外
    const std::string books_prefix = std::string(SD_PATH_BOOKS) + "/";
    if (final_path.rfind(books_prefix, 0) != 0 && final_path != SD_PATH_BOOKS) {
        err_out = LangString_BOOK_PATH_INVALID;
        return false;
    }
    const std::string tmp_path = final_path + ".tmp";

    if (!DownloadHttpToFile(task.download_url.c_str(), tmp_path.c_str(),
                            task.sha256.empty() ? nullptr : task.sha256.c_str(), task.file_size, on_progress,
                            progress_user, err_out, gate)) {
        return false;
    }
    if (gate != nullptr && gate->IsCancelled()) {
        unlink(tmp_path.c_str());
        err_out = LangString_BOOK_CANCELLED;
        return false;
    }

    const auto commit = SdCommitFile(tmp_path, final_path, overwrite);
    if (commit != SdCommitResult::Ok) {
        err_out = commit == SdCommitResult::Conflict ? LangString_CLOUD_FILE_EXISTS : LangString_CLOUD_SAVE_FAIL;
        unlink(tmp_path.c_str());
        return false;
    }
    ESP_LOGI(TAG, "saved cloud book");

    DeleteBookCoverSidecar(final_path.c_str());
    const BookFormat fmt = DetectFormatByPath(final_path.c_str());
    if ((fmt == BookFormat::kEbook || fmt == BookFormat::kEpub) && !SaveBookCoverSidecar(final_path.c_str())) {
        ESP_LOGW(TAG, "operation=cover source=book_content result=unavailable");
    }
    // 磁盘书库已变；读侧 Ensure/首页 Load 前勿复用旧缓存
    InvalidateBookLibraryCache();
    return true;
}
