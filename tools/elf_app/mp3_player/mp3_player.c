#include <errno.h>
#include "app_api.h"

/** @brief 提供独立 ELF 所需的本地内存复制 */
void* memcpy(void* destination, const void* source, size_t length) {
    unsigned char* out = destination;
    const unsigned char* in = source;
    for (size_t i = 0; i < length; ++i) out[i] = in[i];
    return destination;
}

/** @brief 提供独立 ELF 所需的本地内存初始化 */
void* memset(void* destination, int value, size_t length) {
    unsigned char* out = destination;
    for (size_t i = 0; i < length; ++i) out[i] = (unsigned char)value;
    return destination;
}

enum { VIEW_MAIN, VIEW_DOWNLOAD, VIEW_DELETE, VIEW_STREAM };
enum { FILE_NONE, FILE_INIT, FILE_LIST, FILE_NAV, FILE_DELETE };
enum {
    PREVIOUS = 1, PLAY, NEXT, STOP, DELETE_VIEW, DOWNLOAD_VIEW,
    PAGE_PREVIOUS, RELOAD, PAGE_NEXT, BACK, DOWNLOAD, EDIT_URL, EDIT_NAME, DELETE_CONFIRM,
    STREAM_VIEW, STREAM_START, FORMAT_MP3, FORMAT_OPUS, FORMAT_WAV,
    PRESET_MP3, PRESET_OPUS, PRESET_WAV,
    ROW_FIRST = 32
};

static const struct {
    const char* url; // 公开测试音频直链
    uint32_t format; // 与音频内容匹配的格式
} stream_presets[] = {
    {"https://www.w3school.com.cn/i/horse.mp3", XZ_APP_AUDIO_MP3},
    {"https://dl.espressif.cn/dl/audio/gs-16b-1c-44100hz.opus", XZ_APP_AUDIO_OGG_OPUS},
    {"https://g-adoc.alcasset.com/media/maas_docs/sfm-cn/zh/audios/6a4b3c2d1e0f9093.wav", XZ_APP_AUDIO_WAV_PCM}
};

static const xz_app_api_t* api;
static int zh, view, directory_ready, file_task, delete_waiting, reload_pending;
static uint32_t file_id, download_id;
static uint64_t delete_deadline;
static uint64_t delete_retry_at;
static unsigned delete_attempts;
static char selected[247], delete_name[247], download_name[247];
static char url[1025], save_name[247] = "download.mp3";
static char playing_url[1025];
static unsigned stream_format = XZ_APP_AUDIO_MP3, playing_format;
static int stream_selected, url_supported;
static char names[4][247];
static unsigned count;
static uint32_t page, page_next, scan_cursor, scan_skip;
static int more, navigation, found_selected;
static char nav_first[247], nav_previous[247];
static char message[160], text[384];
static unsigned used;
static uint32_t last_audio_state = UINT32_MAX;
static uint64_t last_position = UINT64_MAX, last_duration = UINT64_MAX;
static uint32_t last_received = UINT32_MAX;
static void* panel;
static void* title_label;
static void* state_label;
static void* message_label;
static void* play_button;
static void* rows[4];
static void* previous_button;
static void* next_button;
static void* delete_button;
static void* download_button;
static void* page_previous;
static void* page_next_button;
static void* refresh_button;
static void* url_input;
static void* name_input;
static void* confirm_button;
static void* back_button;

static void Tick(void* context);
static void Click(void* context);
static int Render(int target);
static void StartListing(uint32_t target, uint32_t cursor, uint32_t skip);

static const char* Tr(const char* cn, const char* en) { return zh ? cn : en; }

static void Copy(char* out, unsigned capacity, const char* in) {
    unsigned n = 0;
    while (in[n] && n + 1 < capacity) {
        out[n] = in[n];
        ++n;
    }
    out[n] = 0;
}

static int Same(const char* a, const char* b) {
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static unsigned Length(const char* value) {
    unsigned length = 0;
    while (value[length]) ++length;
    return length;
}

static unsigned char Lower(unsigned char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }

static int Mp3(const char* name) {
    const unsigned n = Length(name);
    return n > 4 && name[n - 4] == '.' && Lower(name[n - 3]) == 'm' &&
        Lower(name[n - 2]) == 'p' && name[n - 1] == '3';
}

static void Empty(void) { used = 0; text[0] = 0; }

static void Add(const char* value) {
    while (*value && used + 1 < sizeof(text)) text[used++] = *value++;
    text[used] = 0;
}

static void Number(uint64_t value) {
    char digits[20];
    unsigned n = 0;
    do {
        digits[n++] = '0' + value % 10;
        value /= 10;
    } while (value);
    while (n && used + 1 < sizeof(text)) text[used++] = digits[--n];
    text[used] = 0;
}

static void Clock(uint64_t milliseconds) {
    const uint64_t seconds = milliseconds / 1000;
    if (seconds / 60 < 10) Add("0");
    Number(seconds / 60);
    Add(":");
    if (seconds % 60 < 10) Add("0");
    Number(seconds % 60);
}

static void SetText(void* object, const char* value) {
    if (object) api->set_text(object, value);
}

static void Enabled(void* object, int enabled) {
    if (object) api->set_enabled(object, enabled);
}

static void Message(const char* cn, const char* en) {
    Copy(message, sizeof(message), Tr(cn, en));
    SetText(message_label, message);
}

static void Error(int result) {
    const char* value = Tr("操作未完成，请重试", "Operation failed. Please retry.");
    if (result == XZ_APP_ERR_BUSY) value = Tr("文件正在处理，请稍后重试", "Files are busy. Retry shortly.");
    if (result == XZ_APP_ERR_EXISTS) value = Tr("同名文件已存在，请换名或先删除", "File exists. Rename or delete it first.");
    if (result == XZ_APP_ERR_IO || result == XZ_APP_ERR_NOT_FOUND) value = Tr("请检查网络、音频文件和 SD 卡", "Check the network, file and SD card.");
    if (result == XZ_APP_ERR_NOT_READY) value = Tr("暂未就绪，请稍后重试", "Not ready. Retry shortly.");
    if (result == XZ_APP_ERR_INVALID || result == XZ_APP_ERR_UNSUPPORTED) value = Tr("输入或音频格式不支持", "Unsupported input or audio format.");
    if (result == XZ_APP_ERR_LIMIT) value = Tr("空间不足、文件过大或名称过长", "Not enough space, or file/name too large.");
    if (result == XZ_APP_ERR_CANCELLED) value = Tr("操作已中断，可重新尝试", "Operation interrupted. You can retry.");
    api->notify(api->host_context, value);
}

static void MusicPath(const char* name, char* output, unsigned capacity) {
    Copy(output, capacity, "music/");
    Copy(output + 6, capacity - 6, name);
}

static void ShortName(const char* name) {
    Empty();
    const unsigned limit = (api->width - 72) / 25 * 2 - 3;
    unsigned units = 0;
    while (*name) {
        const unsigned char c = (unsigned char)*name;
        const unsigned bytes = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
        const unsigned width = c < 128 ? 1 : 2;
        if (units + width > limit) {
            Add("...");
            break;
        }
        for (unsigned i = 0; i < bytes && name[i] && used + 1 < sizeof(text); ++i) text[used++] = name[i];
        text[used] = 0;
        name += bytes;
        units += width;
    }
}

static void Controls(void) {
    const int busy = file_task != FILE_NONE || delete_waiting;
    if (view == VIEW_MAIN) {
        Enabled(previous_button, directory_ready && !busy);
        Enabled(next_button, directory_ready && !busy);
        Enabled(play_button, (selected[0] || stream_selected) && !busy);
        Enabled(delete_button, selected[0] && !stream_selected && !busy && !download_id);
        Enabled(download_button, !busy);
        Enabled(page_previous, page && !busy);
        Enabled(page_next_button, more && !busy);
        Enabled(refresh_button, !busy);
        for (unsigned i = 0; i < 4; ++i) Enabled(rows[i], i < count && !busy);
    } else if (view == VIEW_DOWNLOAD) {
        Enabled(download_button, download_id || directory_ready);
    } else if (view == VIEW_DELETE) {
        Enabled(confirm_button, !busy);
        Enabled(back_button, !busy);
    }
}

static void ShowRows(void) {
    if (view != VIEW_MAIN) return;
    for (unsigned i = 0; i < 4; ++i) {
        ShortName(i < count ? names[i] : "-");
        SetText(rows[i], text);
        if (rows[i]) {
            const xz_app_style_t style = {25, XZ_APP_ALIGN_LEFT, 8, 1, i < count && Same(selected, names[i])};
            api->set_style(rows[i], &style);
        }
    }
    ShortName(stream_selected ? Tr("URL 音频", "URL audio") :
        selected[0] ? selected : Tr("请选择一个 MP3 文件", "Select an MP3 file"));
    SetText(title_label, text);
    Controls();
}

static int PlayName(const char* name) {
    char relative[256], path[241];
    MusicPath(name, relative, sizeof(relative));
    const int resolved = api->file_get_sd_path(api->host_context, relative, path, sizeof(path));
    if (resolved < 0) return resolved;
    const xz_app_audio_config_t config = {
        .struct_size = sizeof(config), .source = XZ_APP_AUDIO_SD,
        .format = XZ_APP_AUDIO_MP3, .path = path
    };
    const int result = api->audio_play(api->host_context, &config);
    if (result == XZ_APP_OK) {
        stream_selected = 0;
        Copy(selected, sizeof(selected), name);
        last_audio_state = UINT32_MAX;
        ShowRows();
    }
    return result;
}

static int SubmitFile(unsigned operation, const char* path, uint32_t cursor, int task) {
    const xz_app_file_config_t config = {
        .struct_size = sizeof(config), .operation = operation, .path = path, .cursor = cursor
    };
    const int result = api->file_start(api->host_context, &config, &file_id);
    if (result == XZ_APP_OK) file_task = task;
    Controls();
    return result;
}

static void CloseFile(void) {
    if (file_id) api->file_close(api->host_context, file_id);
    file_id = 0;
    file_task = FILE_NONE;
}

static void StartListing(uint32_t target, uint32_t cursor, uint32_t skip) {
    page = target;
    scan_cursor = cursor;
    scan_skip = skip;
    count = 0;
    more = 0;
    Message("正在读取音乐目录", "Reading music folder");
    const int result = SubmitFile(XZ_APP_FILE_LIST, "music", scan_cursor, FILE_LIST);
    if (result != XZ_APP_OK) {
        Error(result);
        ShowRows();
    }
}

static void Reload(void) {
    if (file_task || delete_waiting) return;
    reload_pending = 0;
    if (directory_ready) StartListing(0, 0, 0);
    else {
        Message("正在准备音乐目录", "Preparing music folder");
        const int result = SubmitFile(XZ_APP_FILE_MKDIR, "music", 0, FILE_INIT);
        if (result != XZ_APP_OK) Error(result);
    }
}

static void Navigate(int direction) {
    navigation = direction;
    found_selected = 0;
    nav_first[0] = nav_previous[0] = 0;
    scan_cursor = 0;
    Message("正在查找曲目", "Finding track");
    const int result = SubmitFile(XZ_APP_FILE_LIST, "music", 0, FILE_NAV);
    if (result != XZ_APP_OK) Error(result);
}

static void FinishList(const xz_app_file_status_t* status) {
    int result = XZ_APP_OK;
    int complete = 0;
    char next_name[247] = "";
    for (uint32_t i = 0; i < status->entries; ++i) {
        xz_app_file_entry_t entry = {.struct_size = sizeof(entry)};
        result = api->file_get_entry(api->host_context, file_id, i, &entry);
        if (result != XZ_APP_OK) break;
        if (entry.directory || !Mp3(entry.name)) continue;
        if (file_task == FILE_NAV) {
            if (!nav_first[0]) Copy(nav_first, sizeof(nav_first), entry.name);
            if (navigation > 0 && found_selected) {
                Copy(next_name, sizeof(next_name), entry.name);
                complete = 1;
                break;
            }
            if (Same(entry.name, selected)) {
                found_selected = 1;
                if (navigation < 0 && nav_previous[0]) {
                    Copy(next_name, sizeof(next_name), nav_previous);
                    complete = 1;
                    break;
                }
            }
            Copy(nav_previous, sizeof(nav_previous), entry.name);
        } else if (scan_skip) {
            --scan_skip;
        } else if (count < 4) {
            Copy(names[count++], sizeof(names[0]), entry.name);
            if (count == 4) page_next = scan_cursor + i + 1;
        } else {
            more = 1;
            complete = 1;
            break;
        }
    }
    const int task = file_task;
    const uint32_t next_cursor = status->next_cursor;
    CloseFile();
    if (result != XZ_APP_OK) {
        Error(result);
        Controls();
        return;
    }
    if (!complete && next_cursor) {
        scan_cursor = next_cursor;
        result = SubmitFile(XZ_APP_FILE_LIST, "music", scan_cursor, task);
        if (result != XZ_APP_OK) Error(result);
        return;
    }
    if (task == FILE_NAV) {
        if (!complete) Copy(next_name, sizeof(next_name), navigation > 0 ? nav_first : nav_previous);
        if (next_name[0]) {
            result = PlayName(next_name);
            if (result != XZ_APP_OK) Error(result);
            Message("", "");
        } else Message("music/ 中没有 MP3 文件", "No MP3 files in music/");
    } else if (!count && page) {
        StartListing(0, 0, 0);
        return;
    } else {
        if (!selected[0] && count) Copy(selected, sizeof(selected), names[0]);
        if (!count) Message("music/ 中没有 MP3 文件", "No MP3 files in music/");
        else {
            Empty();
            Add(Tr("音乐 · 第 ", "Music · Page "));
            Number(page + 1);
            if (zh) Add(" 页");
            Copy(message, sizeof(message), text);
            SetText(message_label, message);
        }
    }
    ShowRows();
}

static void PollFile(void) {
    if (!file_id) return;
    xz_app_file_status_t status = {.struct_size = sizeof(status)};
    int result = api->file_get_status(api->host_context, file_id, &status);
    if (result == XZ_APP_OK && status.state == XZ_APP_FILE_RUNNING) return;
    const int task = file_task;
    if (result == XZ_APP_OK) result = status.result;
    if (result == XZ_APP_OK && (task == FILE_LIST || task == FILE_NAV)) {
        FinishList(&status);
        return;
    }
    CloseFile();
    if (task == FILE_DELETE) {
        if ((result == XZ_APP_ERR_BUSY || (result == XZ_APP_ERR_IO && status.error_code == EACCES)) &&
            delete_attempts < 3 && api->monotonic_ms() < delete_deadline) {
            delete_waiting = 1;
            delete_retry_at = api->monotonic_ms() + 500;
            return;
        }
        delete_waiting = 0;
        if (result == XZ_APP_OK || result == XZ_APP_ERR_NOT_FOUND) {
            if (Same(selected, delete_name)) selected[0] = 0;
        } else Error(result);
        if (!Render(VIEW_MAIN)) Error(XZ_APP_ERR_MEMORY);
        else Reload();
        return;
    }
    if (result != XZ_APP_OK) {
        if (task == FILE_INIT || result == XZ_APP_ERR_NOT_FOUND) directory_ready = 0;
        Message("操作未完成，请刷新或重试", "Please refresh or retry");
        Error(result);
        Controls();
        return;
    }
    if (task == FILE_INIT) {
        directory_ready = 1;
        StartListing(0, 0, 0);
    }
}

static int SaveForm(void) {
    if (view != VIEW_DOWNLOAD && view != VIEW_STREAM) return XZ_APP_OK;
    int result = url_input ? api->get_text(url_input, url, sizeof(url)) : XZ_APP_ERR_NOT_READY;
    if (result < 0) return result;
    if (view == VIEW_STREAM) return XZ_APP_OK;
    result = name_input ? api->get_text(name_input, save_name, sizeof(save_name)) : XZ_APP_ERR_NOT_READY;
    return result < 0 ? result : XZ_APP_OK;
}

static int PlayUrl(const char* address, unsigned format) {
    const xz_app_audio_config_t config = {
        .struct_size = sizeof(config), .source = XZ_APP_AUDIO_URL,
        .format = format, .path = address
    };
    const int result = api->audio_play(api->host_context, &config);
    if (result == XZ_APP_OK) {
        Copy(playing_url, sizeof(playing_url), address);
        playing_format = format;
        stream_selected = 1;
        last_audio_state = UINT32_MAX;
        ShowRows();
    }
    return result;
}

static void StartDownload(void) {
    int result = SaveForm();
    if (result != XZ_APP_OK) {
        Error(result);
        return;
    }
    int valid = (Lower(url[0]) == 'h' && Lower(url[1]) == 't' && Lower(url[2]) == 't' && Lower(url[3]) == 'p' &&
        ((url[4] == ':' && url[5] == '/' && url[6] == '/') ||
         (Lower(url[4]) == 's' && url[5] == ':' && url[6] == '/' && url[7] == '/')));
    if (!valid) {
        api->notify(api->host_context, Tr("请输入 HTTP/HTTPS 直链", "Enter a direct HTTP/HTTPS URL"));
        return;
    }
    valid = Mp3(save_name) && save_name[0] != '.';
    for (const unsigned char* p = (const unsigned char*)save_name; *p; ++p) {
        if (*p < 32 || *p == 127 || *p == '/' || *p == '\\' || *p == ':' || *p == '*' ||
            *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|') valid = 0;
    }
    if (!valid) {
        api->notify(api->host_context, Tr("请输入有效的 .mp3 文件名", "Enter a valid .mp3 filename"));
        return;
    }
    char path[256], resolved[241];
    MusicPath(save_name, path, sizeof(path));
    result = api->file_get_sd_path(api->host_context, path, resolved, sizeof(resolved));
    if (result < 0) {
        Error(result);
        return;
    }
    const xz_app_net_config_t config = {
        .struct_size = sizeof(config), .protocol = XZ_APP_NET_HTTP, .address = url,
        .timeout_ms = 300000, .method = "GET", .receive_buffer_size = 4096
    };
    result = api->download_start(api->host_context, &config, path, 0, &download_id);
    if (result != XZ_APP_OK) {
        Error(result);
        return;
    }
    result = api->set_keep_awake(api->host_context, 1);
    if (result != XZ_APP_OK) {
        api->network_close(api->host_context, download_id);
        download_id = 0;
        Error(result);
        return;
    }
    Copy(download_name, sizeof(download_name), save_name);
    last_received = UINT32_MAX;
    Message("正在下载", "Downloading");
    SetText(download_button, Tr("取消下载", "Cancel download"));
}

static void PollDownload(void) {
    if (!download_id) return;
    xz_app_net_status_t status = {.struct_size = sizeof(status)};
    int result = api->network_get_status(api->host_context, download_id, &status);
    if (result == XZ_APP_OK && status.worker_running) {
        if (status.received_bytes != last_received) {
            Empty();
            Add(Tr("已接收 ", "Received "));
            Number(status.received_bytes / 1024);
            Add(" KiB");
            Copy(message, sizeof(message), text);
            SetText(message_label, message);
            last_received = status.received_bytes;
        }
        return;
    }
    if (result == XZ_APP_OK) result = status.state == XZ_APP_NET_COMPLETE ? XZ_APP_OK :
        status.result == XZ_APP_OK ? XZ_APP_ERR_CANCELLED : status.result;
    api->network_close(api->host_context, download_id);
    download_id = 0;
    api->set_keep_awake(api->host_context, 0);
    if (view == VIEW_DOWNLOAD) SetText(download_button, Tr("开始下载", "Download"));
    if (result == XZ_APP_OK) {
        Message("下载完成，可返回选择播放", "Downloaded. Select it to play.");
        if (!selected[0]) Copy(selected, sizeof(selected), download_name);
        reload_pending = 1;
        if (view == VIEW_MAIN && !file_task) Reload();
    } else {
        Message("下载未完成，请检查直链或重试", "Download incomplete. Check the URL.");
        Error(result == XZ_APP_ERR_NOT_FOUND ? XZ_APP_ERR_CANCELLED : result);
    }
    Controls();
}

static void PollAudio(void) {
    if (view != VIEW_MAIN && view != VIEW_STREAM) return;
    xz_app_audio_status_t status = {.struct_size = sizeof(status)};
    const int result = api->audio_get_status(api->host_context, &status);
    if (result != XZ_APP_OK) {
        if (last_audio_state != UINT32_MAX - 1) Error(result);
        last_audio_state = UINT32_MAX - 1;
        return;
    }
    if (status.state != last_audio_state || status.position_ms / 1000 != last_position || status.duration_ms != last_duration) {
        const char* cn[] = {"就绪", "加载中", "播放中", "已暂停", "已结束", "失败"};
        const char* en[] = {"Ready", "Loading", "Playing", "Paused", "Finished", "Error"};
        Empty();
        Add(status.state <= XZ_APP_AUDIO_ERROR ? Tr(cn[status.state], en[status.state]) : "");
        Add("  ");
        Clock(status.state == XZ_APP_AUDIO_STOPPED ? 0 : status.position_ms);
        Add(" / ");
        if (status.duration_ms && status.state != XZ_APP_AUDIO_STOPPED) Clock(status.duration_ms);
        else Add("--:--");
        SetText(state_label, text);
        SetText(play_button, status.state == XZ_APP_AUDIO_PLAYING || status.state == XZ_APP_AUDIO_LOADING ?
            Tr("暂停", "Pause") : status.state == XZ_APP_AUDIO_PAUSED ? Tr("继续", "Resume") : Tr("播放", "Play"));
        if (status.state == XZ_APP_AUDIO_ERROR && last_audio_state != XZ_APP_AUDIO_ERROR) Error(status.result);
        last_audio_state = status.state;
        last_position = status.position_ms / 1000;
        last_duration = status.duration_ms;
    }
}

static void Tick(void* context) {
    (void)context;
    PollFile();
    PollDownload();
    if (reload_pending && view == VIEW_MAIN && !file_task && !delete_waiting) Reload();
    if (delete_waiting && !file_task) {
        if (api->monotonic_ms() >= delete_deadline) {
            delete_waiting = 0;
            SetText(confirm_button, Tr("确认删除", "Confirm delete"));
            Error(XZ_APP_ERR_BUSY);
            Controls();
        } else if (api->monotonic_ms() >= delete_retry_at) {
            char path[256];
            MusicPath(delete_name, path, sizeof(path));
            const int result = SubmitFile(XZ_APP_FILE_REMOVE, path, 0, FILE_DELETE);
            if (result == XZ_APP_OK) {
                delete_waiting = 0;
                ++delete_attempts;
            }
            else if (result != XZ_APP_ERR_BUSY) {
                delete_waiting = 0;
                SetText(confirm_button, Tr("确认删除", "Confirm delete"));
                Error(result);
                Controls();
            }
        }
    }
    PollAudio();
    Controls();
}

static void SubmitInput(void* context) {
    (void)context;
    api->keyboard_close(api->host_context);
}

static void Click(void* context) {
    const unsigned action = (unsigned)(uintptr_t)context;
    int result = XZ_APP_OK;
    if ((file_task || delete_waiting) && action != STOP && action != BACK) return;
    if (action == EDIT_URL || action == EDIT_NAME) {
        api->keyboard_close(api->host_context);
        if (!api->keyboard(api->host_context, api->root, action == EDIT_URL ? url_input : name_input)) Error(XZ_APP_ERR_MEMORY);
        return;
    }
    api->keyboard_close(api->host_context);
    if (action == BACK) {
        if (file_task == FILE_DELETE || delete_waiting) return;
        result = SaveForm();
        if (result != XZ_APP_OK) {
            Error(result);
            return;
        }
        if (!Render(VIEW_MAIN)) Error(XZ_APP_ERR_MEMORY);
        else if (!file_task) Reload();
    } else if (action == DOWNLOAD_VIEW) {
        if (!Render(VIEW_DOWNLOAD)) Error(XZ_APP_ERR_MEMORY);
    } else if (action == STREAM_VIEW || action == FORMAT_MP3 || action == FORMAT_OPUS || action == FORMAT_WAV) {
        result = SaveForm();
        if (result != XZ_APP_OK) {
            Error(result);
            return;
        }
        if (action != STREAM_VIEW) stream_format = action == FORMAT_MP3 ? XZ_APP_AUDIO_MP3 :
            action == FORMAT_OPUS ? XZ_APP_AUDIO_OGG_OPUS : XZ_APP_AUDIO_WAV_PCM;
        if (!Render(VIEW_STREAM)) Error(XZ_APP_ERR_MEMORY);
    } else if (action == STREAM_START) {
        result = SaveForm();
        if (result == XZ_APP_OK) result = PlayUrl(url, stream_format);
    } else if (action >= PRESET_MP3 && action <= PRESET_WAV) {
        const unsigned index = action - PRESET_MP3;
        Copy(url, sizeof(url), stream_presets[index].url);
        stream_format = stream_presets[index].format;
        if (!Render(VIEW_STREAM)) {
            Error(XZ_APP_ERR_MEMORY);
            return;
        }
        result = PlayUrl(url, stream_format);
    } else if (action == DOWNLOAD) {
        if (download_id) {
            api->network_close(api->host_context, download_id);
            download_id = 0;
            api->set_keep_awake(api->host_context, 0);
            Message("已请求取消，正在收尾", "Cancellation requested");
            SetText(download_button, Tr("开始下载", "Download"));
        } else StartDownload();
    } else if (action == DELETE_VIEW && selected[0] && !stream_selected && !download_id && !file_task) {
        Copy(delete_name, sizeof(delete_name), selected);
        if (!Render(VIEW_DELETE)) Error(XZ_APP_ERR_MEMORY);
    } else if (action == DELETE_CONFIRM) {
        result = api->audio_stop(api->host_context);
        if (result == XZ_APP_OK) {
            delete_waiting = 1;
            delete_deadline = api->monotonic_ms() + 3000;
            delete_retry_at = api->monotonic_ms() + 300;
            delete_attempts = 0;
            SetText(confirm_button, Tr("删除中", "Deleting"));
            Controls();
        }
    } else if (action == STOP) {
        if (file_task == FILE_NAV) CloseFile();
        result = api->audio_stop(api->host_context);
    } else if (action == RELOAD) Reload();
    else if (action == PAGE_PREVIOUS && page) StartListing(page - 1, 0, (page - 1) * 4);
    else if (action == PAGE_NEXT && more) StartListing(page + 1, page_next, 0);
    else if (action == PREVIOUS || action == NEXT) Navigate(action == PREVIOUS ? -1 : 1);
    else if (action >= ROW_FIRST && action < ROW_FIRST + count) result = PlayName(names[action - ROW_FIRST]);
    else if (action == PLAY && (selected[0] || stream_selected)) {
        xz_app_audio_status_t status = {.struct_size = sizeof(status)};
        result = api->audio_get_status(api->host_context, &status);
        if (result == XZ_APP_OK) {
            if (status.state == XZ_APP_AUDIO_PAUSED) result = api->audio_pause(api->host_context, 0);
            else if (status.state == XZ_APP_AUDIO_PLAYING || status.state == XZ_APP_AUDIO_LOADING) result = api->audio_pause(api->host_context, 1);
            else result = stream_selected ? PlayUrl(playing_url, playing_format) : PlayName(selected);
        }
    }
    if (result != XZ_APP_OK) Error(result);
    Tick(0);
}

static int Back(void* context) {
    (void)context;
    if (view == VIEW_MAIN) return 0;
    Click((void*)(uintptr_t)BACK);
    return 1;
}

static void Exit(void* context) {
    (void)context;
    api->audio_stop(api->host_context);
    CloseFile();
    if (download_id) api->network_close(api->host_context, download_id);
    download_id = 0;
    api->set_keep_awake(api->host_context, 0);
    api->keyboard_close(api->host_context);
}

static void* Label(int x, int y, int width, int height, const char* value, unsigned size, unsigned align) {
    void* object = api->label(panel, x, y, width, height, value);
    const xz_app_style_t style = {size, align, 0, 0, 0};
    if (object) api->set_style(object, &style);
    return object;
}

static void* Button(int x, int y, int width, int height, const char* value, unsigned action) {
    void* object = api->button(panel, x, y, width, height, value, Click, (void*)(uintptr_t)action);
    const xz_app_style_t style = {25, XZ_APP_ALIGN_CENTER, 10, 2, action == PLAY || action == DOWNLOAD};
    if (object) api->set_style(object, &style);
    return object;
}

static int Render(int target) {
    api->keyboard_close(api->host_context);
    api->clear_children(api->root);
    view = target;
    title_label = state_label = message_label = play_button = 0;
    previous_button = next_button = delete_button = download_button = 0;
    page_previous = page_next_button = refresh_button = 0;
    url_input = name_input = confirm_button = back_button = 0;
    for (unsigned i = 0; i < 4; ++i) rows[i] = 0;
    const int width = api->width - 32, height = api->height - 32, third = (width - 24) / 3;
    panel = api->container(api->root, 16, 16, width, height, 0);
    if (!panel) return 0;
    if (!Label(0, 0, width, 40, target == VIEW_MAIN ? Tr("MP3 播放器", "MP3 Player") :
        target == VIEW_DOWNLOAD ? Tr("网络音频", "Online audio") : target == VIEW_STREAM ? Tr("URL 播放", "URL playback") :
        Tr("删除文件", "Delete file"), 30, XZ_APP_ALIGN_CENTER)) return 0;
    if (target == VIEW_MAIN) {
        title_label = Label(0, 44, width, 36, "", 25, XZ_APP_ALIGN_CENTER);
        state_label = Label(0, 84, width, 36, "", 25, XZ_APP_ALIGN_CENTER);
        previous_button = Button(0, 124, third, 56, Tr("上一首", "Previous"), PREVIOUS);
        play_button = Button(third + 12, 124, third, 56, Tr("播放", "Play"), PLAY);
        next_button = Button((third + 12) * 2, 124, third, 56, Tr("下一首", "Next"), NEXT);
        if (!Button(0, 188, third, 52, Tr("停止", "Stop"), STOP)) return 0;
        delete_button = Button(third + 12, 188, third, 52, Tr("删除", "Delete"), DELETE_VIEW);
        download_button = Button((third + 12) * 2, 188, third, 52, Tr("网络", "Online"), DOWNLOAD_VIEW);
        message_label = Label(0, 244, width, 32, message, 25, XZ_APP_ALIGN_CENTER);
        for (unsigned i = 0; i < 4; ++i) {
            rows[i] = Button(0, 280 + i * 46, width, 42, "", ROW_FIRST + i);
            if (!rows[i]) return 0;
        }
        page_previous = Button(0, 478, third, 52, Tr("上页", "Page back"), PAGE_PREVIOUS);
        refresh_button = Button(third + 12, 478, third, 52, Tr("刷新", "Refresh"), RELOAD);
        page_next_button = Button((third + 12) * 2, 478, third, 52, Tr("下页", "Page next"), PAGE_NEXT);
        if (!title_label || !state_label || !previous_button || !play_button || !next_button || !delete_button ||
            !download_button || !message_label || !page_previous || !refresh_button || !page_next_button) return 0;
        last_audio_state = UINT32_MAX;
        ShowRows();
    } else if (target == VIEW_DOWNLOAD) {
        if (!Label(0, 48, width, 36, Tr("音频直链（最多 256 字符）", "Direct URL (up to 256 characters)"), 25, XZ_APP_ALIGN_LEFT)) return 0;
        url_input = api->input(panel, 0, 88, width, 64, url, 256, SubmitInput, 0);
        if (!Button(0, 164, width, 48, Tr("编辑地址", "Edit URL"), EDIT_URL) ||
            !Label(0, 220, width, 36, Tr("保存文件名（.mp3）", "Save filename (.mp3)"), 25, XZ_APP_ALIGN_LEFT)) return 0;
        name_input = api->input(panel, 0, 256, width, 48, save_name, 48, SubmitInput, 0);
        if (!Button(0, 316, width, 48, Tr("编辑文件名", "Edit filename"), EDIT_NAME)) return 0;
        message_label = Label(0, 372, width, 64, message, 25, XZ_APP_ALIGN_LEFT);
        void* stream_entry = Button(0, 444, width, 44, Tr("URL 流式播放", "Play from URL"), STREAM_VIEW);
        if (!stream_entry) return 0;
        Enabled(stream_entry, url_supported);
        download_button = Button(0, height - 68, (width - 12) / 2, 56,
            download_id ? Tr("取消下载", "Cancel download") : Tr("开始下载", "Download"), DOWNLOAD);
        back_button = Button((width + 12) / 2, height - 68, (width - 12) / 2, 56, Tr("返回", "Back"), BACK);
        if (!url_input || !name_input || !message_label || !download_button || !back_button) return 0;
    } else if (target == VIEW_STREAM) {
        if (!Button(0, 48, third, 44, Tr("MP3 示例", "MP3 demo"), PRESET_MP3) ||
            !Button(third + 12, 48, third, 44, Tr("Opus 示例", "Opus demo"), PRESET_OPUS) ||
            !Button((third + 12) * 2, 48, third, 44, Tr("WAV 示例", "WAV demo"), PRESET_WAV) ||
            !Label(0, 100, width, 32, Tr("音频直链（最多 256 字符）", "Direct URL (up to 256 characters)"), 25, XZ_APP_ALIGN_LEFT)) return 0;
        url_input = api->input(panel, 0, 136, width, 56, url, 256, SubmitInput, 0);
        if (!Button(0, 200, width, 44, Tr("编辑地址", "Edit URL"), EDIT_URL) ||
            !Button(0, 256, third, 44, "MP3", FORMAT_MP3) ||
            !Button(third + 12, 256, third, 44, "Opus", FORMAT_OPUS) ||
            !Button((third + 12) * 2, 256, third, 44, "WAV", FORMAT_WAV)) return 0;
        const char* format_name = stream_format == XZ_APP_AUDIO_MP3 ? "MP3" : stream_format == XZ_APP_AUDIO_OGG_OPUS ? "Ogg Opus" : "WAV PCM";
        Empty();
        Add(Tr("播放：", "Play: "));
        Add(format_name);
        if (!Button(0, 312, width, 48, text, STREAM_START)) return 0;
        state_label = Label(0, 372, width, 40, "", 25, XZ_APP_ALIGN_CENTER);
        play_button = Button(0, 420, (width - 12) / 2, 48, Tr("播放", "Play"), PLAY);
        if (!Button((width + 12) / 2, 420, (width - 12) / 2, 48, Tr("停止", "Stop"), STOP) ||
            !Label(0, 472, width, 24, Tr("流式播放不保存到 SD 卡", "Streams without saving to SD"), 20, XZ_APP_ALIGN_CENTER)) return 0;
        back_button = Button(0, height - 68, width, 56, Tr("返回", "Back"), BACK);
        if (!url_input || !state_label || !play_button || !back_button) return 0;
        last_audio_state = UINT32_MAX;
    } else {
        if (!Label(0, 48, width, 40, Tr("删除后无法恢复", "Deletion cannot be undone"), 25, XZ_APP_ALIGN_CENTER) ||
            !Label(0, 96, width, height - 250, delete_name, 25, XZ_APP_ALIGN_LEFT)) return 0;
        confirm_button = Button(0, height - 136, width, 56, Tr("确认删除", "Confirm delete"), DELETE_CONFIRM);
        back_button = Button(0, height - 68, width, 56, Tr("取消", "Cancel"), BACK);
        if (!confirm_button || !back_button) return 0;
    }
    Controls();
    return 1;
}

/** @brief 创建支持本地与 URL 音频播放的播放器 */
int app_main(int argc, char** argv) {
    if (argc != 1 || !argv || !argv[0]) return XZ_APP_ERR_INVALID;
    api = (const xz_app_api_t*)argv[0];
    if (api->abi_version != XZ_APP_ABI_VERSION || !XZ_APP_HAS_FIELD(api, download_start)) return XZ_APP_ERR_UNSUPPORTED;
    const uint32_t required = XZ_APP_CAP_AUDIO | XZ_APP_CAP_TIMER | XZ_APP_CAP_WIDGETS | XZ_APP_CAP_FILES | XZ_APP_CAP_NETWORK |
        XZ_APP_CAP_TIME | XZ_APP_CAP_KEEP_AWAKE | XZ_APP_CAP_BACK | XZ_APP_CAP_EXIT | XZ_APP_CAP_NOTICE;
    if ((api->capabilities & required) != required || !api->audio_get_caps || !api->audio_play || !api->audio_pause ||
        !api->audio_stop || !api->audio_get_status || !api->timer_start || !api->monotonic_ms || !api->set_on_exit ||
        !api->set_on_back || !api->set_keep_awake || !api->container || !api->label || !api->button || !api->set_style ||
        !api->set_text || !api->set_enabled || !api->clear_children || !api->notify || !api->input || !api->get_text ||
        !api->keyboard || !api->keyboard_close || !api->file_start || !api->file_get_status || !api->file_get_entry ||
        !api->file_get_sd_path || !api->file_close || !api->download_start || !api->network_get_status || !api->network_close ||
        api->width < 480 || api->height < 600) return XZ_APP_ERR_UNSUPPORTED;
    xz_app_audio_caps_t caps = {.struct_size = sizeof(caps)};
    const int result = api->audio_get_caps(api->host_context, &caps);
    if (result != XZ_APP_OK) return result;
    if (!(caps.formats & XZ_APP_AUDIO_MP3) || !(caps.sources & XZ_APP_AUDIO_SD)) return XZ_APP_ERR_UNSUPPORTED;
    url_supported = (caps.sources & XZ_APP_AUDIO_URL) != 0;
    zh = !api->language || api->language[0] != 'e';
    if (!Render(VIEW_MAIN)) return XZ_APP_ERR_MEMORY;
    if (api->set_on_exit(api->host_context, Exit, 0) != XZ_APP_OK ||
        api->set_on_back(api->host_context, Back, 0) != XZ_APP_OK ||
        !api->timer_start(api->host_context, 200, 1, Tick, 0)) return XZ_APP_ERR_MEMORY;
    Reload();
    Tick(0);
    return XZ_APP_OK;
}
