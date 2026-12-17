#pragma once
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <cJSON.h>
#include <esp_log.h>
#include "boards/common/storage/sd_access.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_paths.h"

using PhoneStorageJson = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

// 通话存储共用的有界读取；仅不存在的文件按空数据处理。
static bool PhoneStorageRead(const char* tag, const char* path, size_t maximum, PhoneStorageJson& json) {
    SdAccessTransaction access;
    if (!access) {
        LogStorageError(tag, access.Error());
        return false;
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path, "rb"), std::fclose);
    if (!file) {
        if (errno == ENOENT) {
            return true;
        }
        LogStorageError(tag, StorageErrorFromErrno(StorageStage::Open, errno));
        return false;
    }
    if (std::fseek(file.get(), 0, SEEK_END) != 0) {
        LogStorageError(tag, StorageErrorFromErrno(StorageStage::Seek, errno));
        return false;
    }
    const long size = std::ftell(file.get());
    if (size <= 0 || static_cast<size_t>(size) > maximum) {
        ESP_LOGE(tag, "operation=load stage=size result=invalid");
        return false;
    }
    if (std::fseek(file.get(), 0, SEEK_SET) != 0) {
        LogStorageError(tag, StorageErrorFromErrno(StorageStage::Seek, errno));
        return false;
    }
    const size_t bytes = static_cast<size_t>(size);
    std::unique_ptr<char[]> body(new char[bytes + 1]);
    if (std::fread(body.get(), 1, bytes, file.get()) != bytes || std::ferror(file.get())) {
        LogStorageError(tag, StorageErrorFromErrno(StorageStage::Read, errno));
        return false;
    }
    body[bytes] = '\0';
    json.reset(cJSON_ParseWithLengthOpts(body.get(), bytes + 1, nullptr, true));
    if (!cJSON_IsObject(json.get())) {
        ESP_LOGE(tag, "operation=load stage=json result=invalid");
        return false;
    }
    return true;
}

// 复用现有原子替换；失败时保留旧文件，不记录路径、号码和 JSON 内容。
static bool PhoneStorageWrite(const char* tag, const char* directory, const char* path, const cJSON* json,
                              const char* child = nullptr) {
    std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(json), cJSON_free);
    if (!text) {
        ESP_LOGE(tag, "operation=save stage=json result=no_memory");
        return false;
    }
    {
        SdAccessTransaction access;
        if (!access) {
            LogStorageError(tag, access.Error());
            return false;
        }
        errno = 0;
        if (SdEnsureDirectory(directory) != 1 || (child && !SdEnsureDir(child))) {
            LogStorageError(tag, StorageErrorFromErrno(StorageStage::CreateDirectory, errno ? errno : ENOTDIR));
            return false;
        }
    }
    return WriteFileAtomic(path, reinterpret_cast<const uint8_t*>(text.get()), std::strlen(text.get()));
}
