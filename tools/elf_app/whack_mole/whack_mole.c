#include "app_api.h"
#include "mole_assets.h"

void* memcpy(void* destination, const void* source, size_t length) {
    unsigned char* out = (unsigned char*)destination;
    const unsigned char* in = (const unsigned char*)source;
    for (size_t i = 0; i < length; ++i) out[i] = in[i];
    return destination;
}
void* memset(void* destination, int value, size_t length) {
    unsigned char* out = (unsigned char*)destination;
    for (size_t i = 0; i < length; ++i) out[i] = (unsigned char)value;
    return destination;
}

static const xz_app_api_t* api;
static void* holes[9];
static void* score_label;
static void* hint_label;
static void* start_button;
static void* pause_button;
static void* home_button;
static void* difficulty_buttons[2];
static void* mole_image;
static int chinese;
static int mole = -1;
static int mole_host = -1;
static int running;
static int paused;
static int finished;
static int difficulty;
static int use_image;
static int use_audio;
static int music_on;
static int music_paused;
static int hole_size;
static unsigned score;
static unsigned appeared;
static unsigned left_seconds;
static unsigned move_ticks;
static unsigned second_ticks;
static uint32_t rng = 0x6d2b79f5u;
static char line[96];
static unsigned used;

/* 计时 500 毫秒。简单每 3 秒、45 秒；困难每 2 秒、30 秒。 */
static const unsigned round_seconds[] = {45, 30};
static const unsigned move_every[] = {6, 4};

static void Empty(void) {
    used = 0;
    line[0] = 0;
}
static void Add(const char* text) {
    while (*text && used + 1 < sizeof(line)) line[used++] = *text++;
    line[used] = 0;
}
static void Number(unsigned value) {
    char digits[10];
    unsigned count = 0;
    do {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    while (count) {
        char text[2] = {digits[--count], 0};
        Add(text);
    }
}
static uint32_t Next(void) {
    rng = rng * 1664525u + 1013904223u;
    return rng;
}
static void Style(void* widget, unsigned size, unsigned align, unsigned radius, unsigned border, unsigned primary) {
    if (!widget) return;
    const xz_app_style_t style = {(uint16_t)size, (uint8_t)align, (uint8_t)radius, (uint8_t)border, (uint8_t)primary};
    api->set_style(widget, &style);
}
static void HideMole(int index) {
    if (mole_host != index || index < 0 || !holes[index] || !api->clear_children) return;
    api->clear_children(holes[index]);
    mole_image = 0;
    mole_host = -1;
}
static int ShowMole(int index) {
    xz_app_image_effects_t effects;
    int side;
    if (!use_image || index < 0 || index > 8 || !holes[index]) return 0;
    if (mole_host == index && mole_image) return 1;
    if (mole_host >= 0) HideMole(mole_host);
    side = hole_size - 20;
    if (side < 32) return 0;
    mole_image = api->image(api->host_context, holes[index], 10, 10, side, side);
    if (!mole_image) return 0;
    if (XZ_APP_HAS_FIELD(api, image_set_effects) && api->image_set_effects &&
        (api->capabilities & XZ_APP_CAP_IMAGE_TONE) == XZ_APP_CAP_IMAGE_TONE) {
        memset(&effects, 0, sizeof(effects));
        effects.struct_size = sizeof(effects);
        effects.mode = XZ_APP_IMAGE_MONO;
        effects.threshold = -1;
        effects.gamma = 100;
        effects.crop_width = 10000;
        effects.crop_height = 10000;
        api->image_set_effects(api->host_context, mole_image, &effects);
    }
    if (api->image_load_asset(api->host_context, mole_image, mole_image_offset, mole_image_length) != XZ_APP_OK) {
        api->clear_children(holes[index]);
        mole_image = 0;
        return 0;
    }
    mole_host = index;
    return 1;
}
static void PaintHole(int index, int show_mole) {
    if (index < 0 || index > 8 || !holes[index]) return;
    if (!show_mole) {
        HideMole(index);
        Style(holes[index], 30, XZ_APP_ALIGN_CENTER, 18, 1, 0);
        return;
    }
    Style(holes[index], 30, XZ_APP_ALIGN_CENTER, 18, 3, ShowMole(index) ? 0 : 1);
}
static void Awake(int enabled) {
    if (XZ_APP_HAS_FIELD(api, set_keep_awake) && api->set_keep_awake) api->set_keep_awake(api->host_context, enabled);
}
static void MusicStop(void) {
    if (!music_on) return;
    api->audio_stop(api->host_context);
    music_on = 0;
    music_paused = 0;
}
static void MusicStart(void) {
    xz_app_audio_config_t config;
    if (!use_audio || music_on) return;
    memset(&config, 0, sizeof(config));
    config.struct_size = sizeof(config);
    config.source = XZ_APP_AUDIO_ASSET;
    config.format = XZ_APP_AUDIO_WAV_PCM;
    config.loop = 1;
    config.offset = music_offset;
    config.length = music_length;
    music_on = api->audio_play(api->host_context, &config) == XZ_APP_OK;
    if (!music_on && XZ_APP_HAS_FIELD(api, notify) && api->notify)
        api->notify(api->host_context, chinese ? "背景音乐未就绪" : "Background music unavailable.");
}
static void MusicHold(int hold) {
    if (!use_audio || !music_on || !XZ_APP_HAS_FIELD(api, audio_pause) || !api->audio_pause) return;
    if (music_paused == hold) return;
    if (api->audio_pause(api->host_context, hold) == XZ_APP_OK) music_paused = hold;
}
static void ScoreFraction(void) {
    Number(score);
    Add("/");
    /* 正在露头的这一只先显示在总数里；时间到把它清掉后不再计入。 */
    Number(appeared + (mole >= 0 ? 1u : 0u));
}
static void PaintScore(void) {
    Empty();
    if (!running && finished) {
        Add(chinese ? "时间到  得分 " : "Time  Score ");
        ScoreFraction();
    } else {
        Add(chinese ? "得分 " : "Score ");
        ScoreFraction();
        Add(chinese ? "    剩余 " : "    Time ");
        Number(running ? left_seconds : round_seconds[difficulty]);
        Add(chinese ? " 秒" : " s");
    }
    api->set_text(score_label, line);
}
static void PaintDifficulty(void) {
    unsigned i;
    for (i = 0; i < 2; ++i) {
        Style(difficulty_buttons[i], 25, XZ_APP_ALIGN_CENTER, 12, i == (unsigned)difficulty ? 3 : 1,
              i == (unsigned)difficulty);
        if (XZ_APP_HAS_FIELD(api, set_enabled) && api->set_enabled)
            api->set_enabled(difficulty_buttons[i], running ? 0 : 1);
    }
}
static void PaintChrome(void) {
    PaintScore();
    PaintDifficulty();
    if (paused) api->set_text(hint_label, chinese ? "已暂停" : "Paused");
    else if (running) api->set_text(hint_label, chinese ? "点有老鼠图案的格子" : "Tap the hole with the mole");
    else if (finished) api->set_text(hint_label, chinese ? "点开始，再打一局" : "Tap Start for another round");
    else if (difficulty == 1)
        api->set_text(hint_label, chinese ? "困难：约每 2 秒移动，一局 30 秒" : "Hard: about every 2 s, 30 s round");
    else api->set_text(hint_label, chinese ? "简单：约每 3 秒移动，一局 45 秒" : "Easy: about every 3 s, 45 s round");
    api->set_text(start_button, chinese ? "开始" : "Start");
    api->set_text(pause_button, paused ? (chinese ? "继续" : "Resume") : (chinese ? "暂停" : "Pause"));
    Style(pause_button, 25, XZ_APP_ALIGN_CENTER, 14, 1, paused ? 1 : 0);
    if (XZ_APP_HAS_FIELD(api, set_enabled) && api->set_enabled) api->set_enabled(pause_button, running ? 1 : 0);
}
static void MoveMole(void) {
    const int previous = mole;
    int next = (int)(Next() % 9u);
    if (next == previous) next = (next + 1 + (int)(Next() % 8u)) % 9;
    if (previous >= 0) appeared++;
    mole = next;
    if (previous != mole) PaintHole(previous, 0);
    PaintHole(mole, 1);
    move_ticks = 0;
}
static void Finish(void) {
    running = 0;
    paused = 0;
    finished = 1;
    if (mole >= 0) PaintHole(mole, 0);
    mole = -1;
    Awake(0);
    MusicHold(0);
    PaintChrome();
}
static void Begin(void) {
    if (XZ_APP_HAS_FIELD(api, monotonic_ms) && api->monotonic_ms) rng ^= (uint32_t)api->monotonic_ms();
    if (mole >= 0) PaintHole(mole, 0);
    mole = -1;
    score = 0;
    appeared = 0;
    left_seconds = round_seconds[difficulty];
    running = 1;
    paused = 0;
    finished = 0;
    second_ticks = 0;
    MusicHold(0);
    MoveMole();
    Awake(1);
    PaintChrome();
}
static void Home(void) {
    if (mole >= 0) PaintHole(mole, 0);
    mole = -1;
    running = 0;
    paused = 0;
    finished = 0;
    difficulty = 0;
    score = 0;
    appeared = 0;
    move_ticks = 0;
    second_ticks = 0;
    left_seconds = round_seconds[0];
    Awake(0);
    MusicHold(0);
    PaintChrome();
}
static void Tick(void* context) {
    int second_changed = 0;
    (void)context;
    if (!running || paused) return;
    move_ticks++;
    second_ticks++;
    if (second_ticks >= 2) {
        second_ticks = 0;
        if (left_seconds > 0) left_seconds--;
        second_changed = 1;
    }
    if (second_changed && left_seconds == 0) {
        Finish();
        return;
    }
    if (move_ticks >= move_every[difficulty]) {
        MoveMole();
        PaintScore();
        return;
    }
    if (second_changed) PaintScore();
}
static void Click(void* context) {
    const unsigned key = (unsigned)(uintptr_t)context;
    if (key >= 10 && key <= 11) {
        if (running) return;
        difficulty = (int)(key - 10);
        PaintChrome();
        return;
    }
    if (key == 14) {
        Home();
        return;
    }
    if (key == 13) {
        if (!running) return;
        paused = !paused;
        MusicHold(paused);
        PaintChrome();
        return;
    }
    if (key == 9) {
        Begin();
        return;
    }
    if (!running || paused || key > 8) return;
    if ((int)key != mole) {
        api->set_text(hint_label, chinese ? "这个格子是空的" : "That hole is empty");
        return;
    }
    score++;
    MoveMole();
    PaintChrome();
}
static void Exit(void* context) {
    (void)context;
    running = 0;
    MusicStop();
    Awake(0);
}
int app_main(int argc, char** argv) {
    xz_app_audio_caps_t caps;
    const int pad = 20;
    const int gap = 12;
    int width;
    int cell;
    int i;
    if (argc != 1 || !argv || !argv[0]) return -1;
    api = (const xz_app_api_t*)argv[0];
    if (api->abi_version != XZ_APP_ABI_VERSION || !XZ_APP_HAS_FIELD(api, timer_start) ||
        (api->capabilities & XZ_APP_CAP_TIMER) != XZ_APP_CAP_TIMER || !api->host_context ||
        !api->label || !api->button || !api->set_text || !api->set_style || !api->timer_start ||
        api->width < 480 || api->height < 720) return -1;
    chinese = api->language && api->language[0] == 'z';
    use_image = XZ_APP_HAS_FIELD(api, image_load_asset) && api->clear_children && api->image &&
                api->image_load_asset && (api->capabilities & XZ_APP_CAP_IMAGE) == XZ_APP_CAP_IMAGE &&
                api->asset_size == MOLE_ASSETS_SIZE;
    use_audio = 0;
    if (XZ_APP_HAS_FIELD(api, audio_stop) && api->audio_get_caps && api->audio_play && api->audio_stop &&
        (api->capabilities & XZ_APP_CAP_AUDIO) == XZ_APP_CAP_AUDIO && api->asset_size == MOLE_ASSETS_SIZE) {
        memset(&caps, 0, sizeof(caps));
        caps.struct_size = sizeof(caps);
        use_audio = api->audio_get_caps(api->host_context, &caps) == XZ_APP_OK &&
                    (caps.formats & XZ_APP_AUDIO_WAV_PCM) == XZ_APP_AUDIO_WAV_PCM &&
                    (caps.sources & XZ_APP_AUDIO_ASSET) == XZ_APP_AUDIO_ASSET;
    }

    width = api->width - pad * 2;
    {
        void* title = api->label(api->root, pad, 8, width, 44, chinese ? "打地鼠" : "Whack-a-Mole");
        Style(title, 30, XZ_APP_ALIGN_CENTER, 0, 0, 0);
        if (!title) return -1;
    }
    {
        const int button_w = (width - gap) / 2;
        const char* names_zh[] = {"简单", "困难"};
        const char* names_en[] = {"Easy", "Hard"};
        for (i = 0; i < 2; ++i) {
            difficulty_buttons[i] = api->button(api->root, pad + i * (button_w + gap), 56, button_w, 52,
                                                 chinese ? names_zh[i] : names_en[i], Click, (void*)(uintptr_t)(10 + i));
            if (!difficulty_buttons[i]) return -1;
        }
    }
    score_label = api->label(api->root, pad, 116, width, 40, "");
    Style(score_label, 25, XZ_APP_ALIGN_CENTER, 0, 0, 0);

    {
        const int top = 164;
        const int button_h = 72;
        const int hint_h = 48;
        const int hint_y = api->height - 16 - button_h - 8 - hint_h;
        const int grid_h = hint_y - 12 - top;
        int cell_h;
        int grid;
        int origin_x;
        int origin_y;
        cell = (width - gap * 2) / 3;
        cell_h = (grid_h - gap * 2) / 3;
        if (cell_h < cell) cell = cell_h;
        if (!score_label || cell < 96) return -1;
        hole_size = cell;
        grid = cell * 3 + gap * 2;
        origin_x = pad + (width - grid) / 2;
        origin_y = top + (grid_h - grid) / 2;
        for (i = 0; i < 9; ++i) {
            holes[i] = api->button(api->root, origin_x + (i % 3) * (cell + gap), origin_y + (i / 3) * (cell + gap),
                                    cell, cell, "", Click, (void*)(uintptr_t)i);
            if (!holes[i]) return -1;
            PaintHole(i, 0);
        }
        hint_label = api->label(api->root, pad, hint_y, width, hint_h, "");
        Style(hint_label, 25, XZ_APP_ALIGN_CENTER, 0, 0, 0);
        {
            const int action_w = (width - gap * 2) / 3;
            const int action_y = api->height - 16 - button_h;
            start_button = api->button(api->root, pad, action_y, action_w, button_h, "", Click, (void*)(uintptr_t)9);
            pause_button = api->button(api->root, pad + action_w + gap, action_y, action_w, button_h, "", Click,
                                        (void*)(uintptr_t)13);
            home_button = api->button(api->root, pad + 2 * (action_w + gap), action_y, action_w, button_h,
                                       chinese ? "选择模式" : "Modes", Click, (void*)(uintptr_t)14);
            Style(start_button, 25, XZ_APP_ALIGN_CENTER, 14, 1, 1);
            Style(pause_button, 25, XZ_APP_ALIGN_CENTER, 14, 1, 0);
            Style(home_button, 25, XZ_APP_ALIGN_CENTER, 14, 1, 0);
        }
        if (!hint_label || !start_button || !pause_button || !home_button) return -1;
    }
    if (XZ_APP_HAS_FIELD(api, set_on_exit) && api->set_on_exit &&
        api->set_on_exit(api->host_context, Exit, 0) != XZ_APP_OK) return -1;
    if (!api->timer_start(api->host_context, 500, 1, Tick, 0)) return -1;
    PaintChrome();
    MusicStart();
    return 0;
}
