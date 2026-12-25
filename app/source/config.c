#include "config.h"
#include "config_defaults.h"
#include "rec_paths.h"
#include "recorder.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* The module writes the same text when the file is missing (sysmod LoadConfig). */
static const char DEFAULTS[] = REC_CONFIG_DEFAULTS;

#define MAX_FILE 4096

/* The app is the only editor during a session. Keep the complete text, including
   unknown keys and comments. The settings worker runs with UI input suspended. */
static char cached[MAX_FILE];
static size_t cachedLen;
static bool readFailed;
#define SLOW_MS 500
static void NoteSlow(const char *what, u64 t0)
{
    const u64 ms = osGetTime() - t0;
    if (ms >= SLOW_MS && ms < 600000)
        app_log("config: %s took %llu ms (SD busy)", what, (unsigned long long)ms);
}

static size_t ReadAll(char *buf, size_t cap)
{
    if (cachedLen && cachedLen < cap) {
        memcpy(buf, cached, cachedLen + 1);
        return cachedLen;
    }
    const u64 t0 = osGetTime();
    FILE *f = fopen(CONFIG_PATH, "r");
    if (!f) {
        readFailed = errno != ENOENT;
        return 0;
    }
    size_t n = fread(buf, 1, cap - 1, f);
    readFailed = (n == cap - 1 && fgetc(f) != EOF) || ferror(f);
    fclose(f);
    buf[n] = 0;
    if (!readFailed) {
        memcpy(cached, buf, n + 1);
        cachedLen = n;
    }
    NoteSlow("read", t0);
    return n;
}

void config_load(Config *c)
{
    c->fps = 30;
    c->screens = SCREENS_BOTH;
    c->lossless = false;
    c->audio = true;
    c->led = 2;
    snprintf(c->hotkey, sizeof(c->hotkey), "R+SELECT");
    c->lang = LANG_EN;
    c->bottomFps = 0;
    c->convertAuto = true;
    c->guideSeen = false;
    c->langSet = false;
    c->replay = false;
    c->autostart = false;
    c->lidWork = true;
    c->mp4Slices = true;
    c->stats = true;
    c->updates = true;
    c->replaySec = 30;
    c->recFromReplay = false;
    c->skipShort = false;
    c->mainBottom = false;
    c->inputs = true;
    c->mp4Inputs = false;
    c->mic = false;
    c->micVolume = 100;
    c->gameVolume = 20;
    c->micFilter = true;
    c->prepProfile = false;
    snprintf(c->replayHotkey, sizeof(c->replayHotkey), "X+SELECT");   /* the module's default too */
    c->shots = true;
    snprintf(c->shotHotkey, sizeof(c->shotHotkey), "Y+SELECT");       /* the module's default too */
    c->shotScreens = SCREENS_BOTH;
    c->shotHotkeySet = false;
    c->topHotkey[0] = c->bottomHotkey[0] = 0;
    c->galDays = true;
    static char buf[MAX_FILE];
    bool ledSet[LED_EV_COUNT] = {false};
    LedEvent ledRead[LED_EV_COUNT];
    ledcfg_defaults(c->ledEv, c->led);
    if (!ReadAll(buf, sizeof(buf)))
        return;
    for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        while (*line == ' ' || *line == '\t')
            line++;
        if (*line == ';' || *line == '#')
            continue;
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = 0;
        char *v = eq + 1;
        v[strcspn(v, "\r ;#")] = 0;
        if (strcasecmp(line, "fps") == 0) {
            int fps = atoi(v);
            if (fps == 30 || fps == 20 || fps == 15 || fps == 45 || fps == 60)
                c->fps = fps;   /* 45 and 60: a New 3DS only (the module keeps 30 on an Old 3DS) */
        } else if (strcasecmp(line, "screens") == 0)
            c->screens = strcasecmp(v, "top") == 0      ? SCREENS_TOP
                         : strcasecmp(v, "bottom") == 0 ? SCREENS_BOTTOM
                                                        : SCREENS_BOTH;
        else if (strcasecmp(line, "bottom_fps") == 0) {
            const int b = atoi(v);
            c->bottomFps = b == 30 || b == 15 || b == 10 || b == 5 || b == 1 ? b : 0;
        } else if (strcasecmp(line, "convert") == 0)
            c->convertAuto = strcasecmp(v, "manual") != 0;
        else if (strcasecmp(line, "quality") == 0)
            c->lossless = strcasecmp(v, "lossless") == 0;
        else if (strcasecmp(line, "audio") == 0)
            c->audio = strcasecmp(v, "off") != 0;
        else if (strcasecmp(line, "led") == 0)
            c->led = strcasecmp(v, "off") == 0 ? 0 : strcasecmp(v, "solid") == 0 ? 1 : 2;
        else if (strcasecmp(line, "hotkey") == 0 && *v)
            snprintf(c->hotkey, sizeof(c->hotkey), "%s", v);
        else if (strcasecmp(line, "lang") == 0) {
            c->lang = i18n_lang_from_code(v);
            c->langSet = true;
        }
        else if (strcasecmp(line, "replay") == 0)
            c->replay = strcasecmp(v, "on") == 0;
        else if (strcasecmp(line, "autostart") == 0)
            c->autostart = strcasecmp(v, "on") == 0;
        else if (strcasecmp(line, "lid_work") == 0)
            c->lidWork = strcasecmp(v, "off") != 0;
        else if (strcasecmp(line, "stats") == 0)
            c->stats = strcasecmp(v, "off") != 0;
        else if (strcasecmp(line, "updates") == 0)
            c->updates = strcasecmp(v, "off") != 0;
        else if (strcasecmp(line, "mp4_threads") == 0)
            c->mp4Slices = strcmp(v, "1") != 0;
        else if (strcasecmp(line, "replay_hotkey") == 0 && *v)
            snprintf(c->replayHotkey, sizeof(c->replayHotkey), "%s", v);
        else if (strcasecmp(line, "screenshots") == 0)
            c->shots = strcasecmp(v, "off") != 0;
        else if (strcasecmp(line, "screenshot_hotkey") == 0 && *v) {
            snprintf(c->shotHotkey, sizeof(c->shotHotkey), "%s", v);
            c->shotHotkeySet = true;
        }
        else if (strcasecmp(line, "hotkey_top") == 0)
            snprintf(c->topHotkey, sizeof(c->topHotkey), "%s", v);
        else if (strcasecmp(line, "hotkey_bottom") == 0)
            snprintf(c->bottomHotkey, sizeof(c->bottomHotkey), "%s", v);
        else if (strcasecmp(line, "screenshot_screens") == 0)
            c->shotScreens = strcasecmp(v, "top") == 0      ? SCREENS_TOP
                             : strcasecmp(v, "bottom") == 0 ? SCREENS_BOTTOM
                                                            : SCREENS_BOTH;
        else if (strcasecmp(line, "rec_from_replay") == 0)
            c->recFromReplay = strcasecmp(v, "on") == 0;
        else if (strcasecmp(line, "skip_short") == 0)
            c->skipShort = strcasecmp(v, "on") == 0;
        else if (strcasecmp(line, "gallery_days") == 0)
            c->galDays = strcasecmp(v, "off") != 0;
        else if (strcasecmp(line, "replay_sec") == 0) {
            const int r = atoi(v);
            c->replaySec = r == 15 || r == 30 || r == 60 || r == 120 || r == 300 ? r : 30;
        } else if (strcasecmp(line, "main_screen") == 0)
            c->mainBottom = strcasecmp(v, "bottom") == 0;
        else if (strcasecmp(line, "inputs") == 0)
            c->inputs = strcasecmp(v, "off") != 0;
        else if (strcasecmp(line, "mic") == 0)
            c->mic = strcasecmp(v, "on") == 0;
        else if (strcasecmp(line, "mic_volume") == 0) {
            const int r = atoi(v);
            c->micVolume = r == 50 || r == 100 || r == 150 || r == 200 ? r : 100;
        } else if (strcasecmp(line, "game_volume") == 0) {
            const int r = *v >= '0' && *v <= '9' ? atoi(v) : -1;
            c->gameVolume = r == 0 || r == 10 || r == 20 || r == 50 || r == 100 ? r : 20;
        } else if (strcasecmp(line, "mic_filter") == 0)
            c->micFilter = strcasecmp(v, "off") != 0;
        else if (strcasecmp(line, "mp4_inputs") == 0)
            c->mp4Inputs = strcasecmp(v, "on") == 0;
        else if (strcasecmp(line, "prep_profile") == 0)
            c->prepProfile = strcasecmp(v, "on") == 0;
        else if (strcasecmp(line, "guide") == 0)
            c->guideSeen = strcasecmp(v, "done") == 0;
        else if (ledcfg_event(line) >= 0) {
            const int ev = ledcfg_event(line);
            ledSet[ev] = ledcfg_parse(ev, v, &ledRead[ev]);
        }
    }
    /* as the module reads them: an event without its own key follows led= (1.7) */
    ledcfg_defaults(c->ledEv, c->led);
    for (int i = 0; i < LED_EV_COUNT; i++)
        if (ledSet[i])
            c->ledEv[i] = ledRead[i];
    ledcfg_shot_follows(c->ledEv, ledSet);
}

/* key=value\n at out + *o, as much as fits: *o never passes the buffer's end (snprintf returns the
   length it wanted, and a larger *o made the next size wrap around) */
static void put_kv(char *out, size_t cap, size_t *o, const char *key, const char *value)
{
    if (*o >= cap - 1)
        return;
    const int w = snprintf(out + *o, cap - *o, "%s=%s\n", key, value);
    if (w > 0)
        *o += (size_t)w < cap - *o ? (size_t)w : cap - 1 - *o;
}

bool config_set_many(const char *const *keys, const char *const *values, int count)
{
    static char in[MAX_FILE], out[MAX_FILE + 512];
    size_t n = ReadAll(in, sizeof(in));
    if (readFailed)
        return false;   /* never rewrite a truncated or unreadable config */
    if (!n) {
        mkdir("sdmc:/3ds", 0777);
        mkdir(REC_SDMC(REC_PATH_DIR), 0777);
        snprintf(in, sizeof(in), "%s", DEFAULTS);
        n = strlen(in);
    }
    bool done[8] = {false};
    if (count > 8)
        count = 8;
    size_t o = 0;
    const char *p = in;
    while (*p) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) + 1 : strlen(p);
        const char *q = p;
        while (*q == ' ' || *q == '\t')
            q++;
        int k = -1;
        for (int i = 0; i < count && k < 0; i++) {
            const size_t klen = strlen(keys[i]);
            if (strncasecmp(q, keys[i], klen) == 0 && (q[klen] == '=' || q[klen] == ' '))
                k = i;
        }
        if (k >= 0 && !done[k]) {
            put_kv(out, sizeof(out), &o, keys[k], values[k]);
            done[k] = true;
        } else if (k < 0 && o + len < sizeof(out)) {
            memcpy(out + o, p, len);
            o += len;
        }
        p += len;
    }
    for (int i = 0; i < count; i++)
        if (!done[i]) {
            if (o && out[o - 1] != '\n' && o + 1 < sizeof(out))
                out[o++] = '\n';
            put_kv(out, sizeof(out), &o, keys[i], values[i]);
        }
    if (o >= MAX_FILE)
        return false;
    if (cachedLen && o == cachedLen && !memcmp(cached, out, o))
        return true;
    /* Over the old bytes, then cut to the new length: never "w", which empties the file first. On an
       Old 3DS the system (Process9) crashed twice while LED Studio wrote it a few times a second,
       and left the file empty: every setting gone, and launch on startup with them. */
    const u64 t0 = osGetTime();
    FILE *f = fopen(CONFIG_PATH, "r+");
    if (!f && errno == ENOENT)
        f = fopen(CONFIG_PATH, "w");
    if (!f)
        return false;
    bool ok = fwrite(out, 1, o, f) == o && fflush(f) == 0;
    if (ok)   /* (the file may be longer than what was read: MAX_FILE) */
        ok = ftruncate(fileno(f), (off_t)o) == 0;
    if (fclose(f))
        ok = false;
    cachedLen = 0;
    if (ok) {
        memcpy(cached, out, o);
        cached[o] = 0;
        cachedLen = o;
    }
    NoteSlow("write", t0);
    return ok;
}

bool config_set(const char *key, const char *value) { return config_set_many(&key, &value, 1); }
