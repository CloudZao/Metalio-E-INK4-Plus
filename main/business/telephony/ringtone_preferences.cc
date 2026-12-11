#include "ringtone_preferences.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <esp_log.h>
#include "boards/common/storage/sd_access.h"
#include "infra/storage/sd_paths.h"
#include "infra/storage/settings.h"

static constexpr const char* kTag = "RingtonePrefs";
static constexpr const char* kNs = "telephony";
static constexpr const char* kRingtoneKey = "ringtone";
static constexpr const char* kVibeKey = "ring_vibe";
static constexpr size_t kAppRootLen = sizeof(SD_APP_ROOT) - 1;
static_assert(SD_PATH_RINGTONE_MUSIC[kAppRootLen] == '/', "ringtone path must be under SD_APP_ROOT");

static bool EndsWithMp3(const char* name) {
    const char* extension = std::strrchr(name, '.');
    return extension && strcasecmp(extension, ".mp3") == 0;
}

static bool FileExists(const std::string& path) {
    SdAccessTransaction transaction;
    if (!transaction) {
        return false;
    }
    struct stat info {};
    return ::stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0;
}

static std::string AbsolutePath(const std::string& basename) {
    return std::string(SD_PATH_RINGTONE_MUSIC) + "/" + basename;
}

static std::string GetSelected() {
    Settings settings(kNs, false);
    return settings.GetString(kRingtoneKey, "");
}

bool RingtoneSetSelected(const std::string& basename) {
    if (!basename.empty()) {
        if (!SdIsValidFileName(basename.c_str()) || !EndsWithMp3(basename.c_str())) {
            return false;
        }
        if (!FileExists(AbsolutePath(basename))) {
            ESP_LOGW(kTag, "operation=select stage=file result=unavailable");
            return false;
        }
    }
    Settings settings(kNs, true);
    return settings.SetString(kRingtoneKey, basename) && settings.Commit();
}

std::string RingtoneEffectiveSelected() {
    const std::string selected = GetSelected();
    if (selected.empty()) {
        return {};
    }
    if (FileExists(AbsolutePath(selected))) {
        return selected;
    }
    ESP_LOGW(kTag, "operation=select stage=sanitize result=none");
    RingtoneSetSelected("");
    return {};
}

bool RingtoneVibrationIsEnabled() {
    Settings settings(kNs, false);
    return settings.GetBool(kVibeKey, true);
}

bool RingtoneVibrationSetEnabled(bool enabled) {
    Settings settings(kNs, true);
    return settings.SetBool(kVibeKey, enabled) && settings.Commit();
}

std::vector<std::string> RingtoneListMp3() {
    std::vector<std::string> files;
    SdAccessTransaction transaction;
    if (!transaction) {
        return files;
    }
    DIR* directory = opendir(SD_PATH_RINGTONE_MUSIC);
    if (!directory) {
        return files;
    }
    while (const dirent* entry = readdir(directory)) {
        if (entry->d_type == DT_DIR || entry->d_name[0] == '.') {
            continue;
        }
        if (!SdIsValidFileName(entry->d_name) || !EndsWithMp3(entry->d_name)) {
            continue;
        }
        files.emplace_back(entry->d_name);
    }
    closedir(directory);
    std::sort(files.begin(), files.end());
    return files;
}

std::string RingtoneDisplayName(const std::string& basename) {
    if (basename.empty()) {
        return {};
    }
    const auto dot = basename.find_last_of('.');
    return dot == std::string::npos ? basename : basename.substr(0, dot);
}

std::string RingtoneRelativePath(const std::string& basename) {
    if (basename.empty()) {
        return {};
    }
    return std::string(SD_PATH_RINGTONE_MUSIC + kAppRootLen + 1) + "/" + basename;
}
