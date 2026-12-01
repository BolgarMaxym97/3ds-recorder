#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../../sysmod/source/shared.h"
#include "gallery.h"
#include "i18n.h"
#include "lid.h"
#include "player.h"
#include "sdtest.h"
#include "prepare.h"
#include "hotkey_core.h"
#include "qrcodegen.h"
#include "server.h"
#include "shots_core.h"
#include "stats.h"
#include "ui.h"
#include "support.h"
#include "update.h"

/* ------------------------------------------------------------------ layout helpers */

typedef struct {
    float x, y, w, h;
} Rect;

/* blocking actions, run by the worker thread (run_pending) */
enum { ACT_NONE, ACT_START, ACT_STOP, ACT_UNINSTALL };

static bool hit(Rect r, const Input *in)
{
    return in->tapped && in->tap_x >= r.x && in->tap_x < r.x + r.w && in->tap_y >= r.y && in->tap_y < r.y + r.h;
}

static void update_led(App *a, const Input *in);
static void draw_led_top(App *a);
static void draw_led_bottom(App *a);
static void led_flush(App *a);
#define LED_SAVE_FRAMES 45   /* LED Studio saves this long after the last change (led_flush) */
static void open_led(App *a);
static void focus_ring(Rect r, float radius) { ui_frame(r.x - 1, r.y - 1, r.w + 2, r.h + 2, radius + 1, 1.5f, COL_FOCUS); }

/* Home, bottom screen: the three modes as cards (each with a gear to its page; 2.1 added
   Screenshots, the cards got lower), three tiles, the bar of an update to install */
static const Rect HOME_REC = {10, 8, 300, 40}, HOME_REC_GEAR = {234, 15, 26, 26};
static const Rect HOME_REPLAY = {10, 52, 300, 40}, HOME_REPLAY_GEAR = {234, 59, 26, 26};
static const Rect HOME_SHOT = {10, 96, 300, 40}, HOME_SHOT_GEAR = {234, 103, 26, 26};
static const Rect HOME_TILE[3] = {{10, 142, 96, 64}, {112, 142, 96, 64}, {214, 142, 96, 64}};
static const Rect HOME_FOOT = {10, 212, 300, 20};
/* Replay: the two files the module keeps for replay_sec (sysmod ReplayBytesFor: replay_sec x 8.5 MB/s in 16 MB
   steps, at least 128 MB, plus a 512 KB header each) and the recorder's reserve: 30 s, 700 MB, as before */
static const char *replay_len_label(int sec, char *buf, size_t cap);
static u32 replay_need_mb(int sec)
{
    u32 mb = ((u32)sec * 17u / 2u + 15u) / 16u * 16u;
    if (mb < 128u)
        mb = 128u;
    return 2u * mb + 190u;
}
/* Common */
static const Rect BACK_BTN = {12, 10, 22, 22};
/* First run */
static const Rect FR_LATER = {12, 200, 96, 28};
static const Rect FR_START = {116, 200, 192, 28};
/* Settings: the groups (SCR_SETTINGS), each one's rows (SCR_SETGROUP), the language list (SCR_LANG) */
enum { ROW_FPS, ROW_SCREENS, ROW_BOTTOM_FPS, ROW_QUALITY, ROW_SOUND, ROW_HOTKEY, ROW_LED, ROW_AUTOSTART, ROW_CONVERT,
       ROW_LID, ROW_STATS, ROW_UNINSTALL, ROW_MAIN_SCREEN, ROW_REPLAY_LEN, ROW_INPUTS, ROW_MP4_INPUTS, ROW_SDTEST, ROW_UPDATES,
       ROW_REPLAY, ROW_REPLAY_HOTKEY, ROW_SHOTS, ROW_SHOT_HOTKEY, ROW_SHOT_SCREENS, ROW_GAL_DAYS, ROW_REC_FROM_REPLAY, ROW_COUNT };
/* Redesign 2.0: a page per mode (the gear on its Home card opens the same page), LED, App, Language */
enum { GRP_RECORDING, GRP_REPLAY, GRP_SHOTS, GRP_LEDS, GRP_APP, GRP_LANG, GRP_COUNT };
#define GROUP_MAX 9
#define GROUP_VIEW 7   /* rows on the screen at once; a longer page scrolls with the focus */
static const int GROUP_ROWS[GRP_LANG][GROUP_MAX] = {
    [GRP_RECORDING] = {ROW_HOTKEY, ROW_FPS, ROW_SCREENS, ROW_MAIN_SCREEN, ROW_BOTTOM_FPS, ROW_QUALITY, ROW_SOUND, ROW_INPUTS,
                       ROW_AUTOSTART},
    [GRP_REPLAY] = {ROW_REPLAY, ROW_REPLAY_HOTKEY, ROW_REPLAY_LEN, ROW_REC_FROM_REPLAY},
    [GRP_SHOTS] = {ROW_SHOTS, ROW_SHOT_HOTKEY, ROW_SHOT_SCREENS},
    [GRP_LEDS] = {ROW_LED},
    [GRP_APP] = {ROW_UPDATES, ROW_CONVERT, ROW_MP4_INPUTS, ROW_GAL_DAYS, ROW_LID, ROW_STATS, ROW_SDTEST, ROW_UNINSTALL},
};
static const int GROUP_N[GRP_LANG] = {9, 4, 3, 0, 8};   /* (LED: its own screen, LED Studio) */
static Rect grp_card(int i) { return (Rect){10, 33 + i * 34.0f, 300, 31}; }   /* 6 groups: down to y 234 */
/* the first row on the screen of a page longer than GROUP_VIEW: the focus kept in view */
static int group_top(int n, int focus)
{
    const int top = focus - 3;
    return n <= GROUP_VIEW || top < 0 ? 0 : top > n - GROUP_VIEW ? n - GROUP_VIEW : top;
}
/* 6 rows: down to y 210; 7 a little closer: down to y 227 */
static Rect set_row_n(int i, int n) { return n > 6 ? (Rect){10, 34 + i * 28.0f, 300, 25} : (Rect){10, 34 + i * 30.0f, 300, 26}; }
static Rect set_row(int i) { return set_row_n(i, 6); }
static const Rect SET_BACK = {10, 6, 21, 21};
static const Rect SET_MODE = {278, 7, 32, 18};   /* a mode page's own switch, right of its title */
/* the language list: first run (a Continue button under it) or from Settings. Two columns, so
   every language is on screen at once (10 today); more rows than fit scroll, with a bar. */
#define LANG_COLS 2
#define LANG_ROWS_SHOWN 5
#define LANG_ROWS ((LANG_COUNT + LANG_COLS - 1) / LANG_COLS)
static Rect lang_cell(int i, int firstRow, bool first)
{
    const int row = i / LANG_COLS - firstRow, col = i % LANG_COLS;
    return (Rect){10 + col * 153.0f, (first ? 12 : 34) + row * 35.0f, 147, 31};
}
static const Rect LANG_GO = {12, 196, 296, 32};
static int g_langFirst; /* the language list's top row shown */
static Lang g_langSaved; /* lang= in config.ini when the list opened from Settings */

static void lang_scroll_to(int lang)
{
    const int row = lang / LANG_COLS;
    g_langFirst = row > LANG_ROWS_SHOWN - 1 ? row - (LANG_ROWS_SHOWN - 1) : 0;
}

/* the hotkey screen's rows (App.hkStep) */
enum { HK_STEP_REC, HK_STEP_REPLAY, HK_STEP_SHOT, HK_STEPS };
/* Hotkey screen buttons */
static const Rect HK_PRESET_Z = {196, 5, 112, 18};   /* New 3DS: ZL records, ZR saves a clip, in one tap */
static const Rect HK_BTN[3] = {{12, 200, 92, 28}, {114, 200, 92, 28}, {216, 200, 92, 28}};
/* Uninstall dialog */
static const Rect UN_CHECK = {24, 128, 272, 24};
static const Rect UN_BTN[2] = {{24, 168, 132, 28}, {164, 168, 132, 28}};
/* Help topics: 10 fill the list (y 34-238). With more (the support topic) the rows get a little
   tighter so 10 and a half show: the cut row says there is more below. The list scrolls by pixels. */
#define HELP_TOPICS 12
#define HELP_SUPPORT HELP_TOPICS   /* "Support the project": only with links (support.c) */
#define HELP_TOP 34.0f
#define HELP_VIEW (240.0f - HELP_TOP)
static float g_helpScroll;         /* px of the list above the top */
static int help_count(void);
static float help_row_h(void) { return help_count() > HELP_TOPICS ? HELP_VIEW / 10.5f : 20.4f; }
static float help_scroll_max(void)
{
    const float m = help_count() * help_row_h() + 2 - HELP_VIEW;
    return m > 0 ? m : 0;
}
static Rect help_row(int i)
{
    const float h = help_row_h();
    return (Rect){12, HELP_TOP + i * h - g_helpScroll, 296, h - 1.4f};
}
static int help_count(void) { return HELP_TOPICS + (support_count() > 0); }

/* A 3D game at 30 fps fills what the SD card takes: ~5.4 MB/s while writing, both screens or the top
   one alone (Mario Kart 7, O3DS 0.10.x, 2026-11-09; 2.1 MB/s before 0.10, when the bottom screen
   paused whenever the card was behind). Menus and 2D games take much less: the estimate is the
   worst case. */

/* ------------------------------------------------------------------ state */

/* What the app reads from the SD card (recordings, free space, the installed module, Luma's
   option) comes from the info thread: right after the module starts or a recording is saved the
   card is busy for a second or more (the module reserves its next file), and reading it on the
   main thread froze the screens (2026-11-05: a 515 ms frame after Start). The main thread only
   copies the latest snapshot; the module's own state (shared memory) it reads itself. */
typedef struct {
    RecFiles files;
    u32 sdFreeMb;
    ModuleFile moduleFile;
    bool lumaModules;
} SdInfo;

static Thread g_info;
static LightLock g_infoLock;
static LightEvent g_infoWake;
static SdInfo g_infoSnap;
static volatile u32 g_infoSeq;
static volatile bool g_infoQuit;
static u32 g_infoSeen;

/* The module file is compared (2 x 138 KB read) only when asked: it changes only by this app's own
   start / uninstall. Every 2 s that read cost the player frames (O3DS 2026-11-05). */
static volatile bool g_infoModuleWanted;
static volatile bool g_infoHold;    /* the player reads the card: no SD reads meanwhile */

static void info_read(SdInfo *i, bool module)
{
    recorder_files(&i->files);
    i->sdFreeMb = recorder_sd_free_mb();
    if (module)
        i->moduleFile = recorder_module_file();
    i->lumaModules = recorder_luma_modules_on();
}

/* The panel's "last recording" thumbnail: decoded by the info thread when the newest file changes. */
static u16 *g_lastThumb;           /* GAL_LAST_W x GAL_LAST_H, tiled; under g_infoLock */
static char g_lastName[48];        /* which recording it shows (RecFiles.newest); empty: none */
static bool g_lastOk;
static u32 g_lastSeq, g_lastSeen;
static C3D_Tex g_lastTex;
static bool g_lastTexOk;

static void last_thumb(const char *newest, u16 *work)
{
    LightLock_Lock(&g_infoLock);
    const bool same = strcmp(newest, g_lastName) == 0;
    LightLock_Unlock(&g_infoLock);
    if (same || !work)
        return;
    const bool ok = newest[0] && gal_last_thumb(newest, work);
    LightLock_Lock(&g_infoLock);
    snprintf(g_lastName, sizeof(g_lastName), "%s", newest);
    g_lastOk = ok;
    if (ok)
        memcpy(g_lastThumb, work, GAL_LAST_W * GAL_LAST_H * 2);
    g_lastSeq++;
    LightLock_Unlock(&g_infoLock);
}

static void info_main(void *arg)
{
    (void)arg;
    u16 *work = malloc(GAL_LAST_W * GAL_LAST_H * 2);
    while (!g_infoQuit) {
        if (g_infoHold) {
            LightEvent_WaitTimeout(&g_infoWake, 2000ull * 1000 * 1000);
            continue;
        }
        const bool module = g_infoModuleWanted;
        g_infoModuleWanted = false;
        SdInfo i;
        LightLock_Lock(&g_infoLock);
        i.moduleFile = g_infoSnap.moduleFile;
        LightLock_Unlock(&g_infoLock);
        info_read(&i, module);
        LightLock_Lock(&g_infoLock);
        g_infoSnap = i;
        g_infoSeq++;
        LightLock_Unlock(&g_infoLock);
        if (g_lastThumb)
            last_thumb(i.files.newest, work);
        LightEvent_WaitTimeout(&g_infoWake, 2000ull * 1000 * 1000);
    }
    free(work);
}

static void info_apply(App *a, const SdInfo *i)
{
    a->files = i->files;
    a->sdFreeMb = i->sdFreeMb;
    a->moduleFile = i->moduleFile;
    a->lumaModules = i->lumaModules;
}

/* Module state now; with files, also asks the info thread for a fresh SD snapshot. */
static void say(App *a, const char *text);
static void say_important(App *a, const char *text);
static void format_name(char *buf, size_t cap, const char *name);
static void format_size(char *buf, size_t cap, u64 bytes);
static void upload(C3D_Tex *tex, const u16 *px, size_t bytes);
static const char *shot_screens(const GalItem *it, char *buf, size_t cap);
static void apply_setting(App *a, const char *key, const char *value);

/* Launch on startup: what the module made of the setting (it sets the override up, shared.h
   REC_AUTO_*). A start with the console that failed switched it off: said once, and the setting
   follows. After the switch in Settings: the module's answer, or that it comes later. */
static void autostart_tick(App *a)
{
    const bool known = a->st.running && a->st.readable;
    if (known && a->cfg.autostart && a->cfg.guideSeen && a->st.autoState == REC_AUTO_FAILED_START) {
        a->autoWait = 0;
        apply_setting(a, "autostart", "off");   /* the module forgets the failed start with it */
        say_important(a, T(S_MSG_AUTO_FAILED));
        return;
    }
    if (a->autoWait) {
        if (known && a->st.autoState != REC_AUTO_OFF) {
            a->autoWait = 0;
            if (a->st.autoState == REC_AUTO_ON) {
                say(a, T(S_MSG_AUTO_ON));
                return;
            }
            say(a, T(a->st.autoState == REC_AUTO_NO_PATCHING ? S_MSG_AUTO_PATCHING
                     : a->st.autoState == REC_AUTO_ERROR     ? S_MSG_AUTO_SD_ERROR
                                                             : S_MSG_AUTO_UNSUPPORTED));
            apply_setting(a, "autostart", "off");
        } else if (a->frame > a->autoWait) {   /* the recorder is off, or a recording runs: set up after it */
            a->autoWait = 0;
            say(a, T(S_MSG_AUTO_LATER));
        }
        return;
    }
    /* the Luma option was turned off after launch on startup had been set up */
    if (known && a->cfg.autostart && a->cfg.guideSeen && a->st.autoState == REC_AUTO_NO_PATCHING && !a->autoWarned) {
        a->autoWarned = true;
        say(a, T(S_MSG_AUTO_PATCHING));
    }
}

#ifdef UI_TOUR
static bool g_tourFake;   /* the tour shows module states Azahar cannot have (no Luma there) */
static bool g_tourFreeze; /* the tour holds a screen's state as it set it (no buttons are pressed) */
static RecStatus g_tourSt;
#endif

static void refresh(App *a, bool files)
{
    recorder_poll(&a->st);   /* also tells the module the app is on the screen */
#ifdef UI_TOUR
    if (g_tourFake)
        a->st = g_tourSt;
#endif
    autostart_tick(a);
    if (!a->clipsTold && a->cfg.guideSeen && prepare_clips(NULL) > 0) {
        char msg[256];
        a->clipsTold = true;
        snprintf(msg, sizeof(msg), T(S_MSG_CLIPS), prepare_clips(NULL));
        say(a, msg);
    }
    if (a->st.replayOn && (a->st.replayError == REC_REPLAY_NO_SPACE || a->st.replayError == REC_REPLAY_WRITE_ERROR) &&
        !a->replayWarned) {
        a->replayWarned = true;
        if (a->st.replayError == REC_REPLAY_NO_SPACE) {
            char len[16], msg[192];
            replay_len_label(a->cfg.replaySec, len, sizeof(len));
            snprintf(msg, sizeof(msg), T(S_MSG_REPLAY_SPACE), len, (unsigned)replay_need_mb(a->cfg.replaySec));
            say(a, msg);
        } else
            say(a, T(S_MSG_REPLAY_WRITE));
    }
    if (a->st.shots != a->shotsSeen) { /* the screenshot hotkey, while this app is open */
        if (a->st.shots > a->shotsSeen && a->cfg.guideSeen)
            say(a, T(S_MSG_SHOT_SAVED));
        a->shotsSeen = a->st.shots;
    }
    char rec[32];
    if (a->st.running && recorder_take_recovered(rec, sizeof(rec))) {
        char when[48], msg[512];
        format_name(when, sizeof(when), rec);
        snprintf(msg, sizeof(msg), T(S_MSG_RECOVERED), when);
        say_important(a, msg);
        files = true;
    }
    if (files && g_info)
        LightEvent_Signal(&g_infoWake);
    if (g_infoSeq != g_infoSeen) {
        LightLock_Lock(&g_infoLock);
        g_infoSeen = g_infoSeq;
        info_apply(a, &g_infoSnap);
        LightLock_Unlock(&g_infoLock);
    }
}

static void say(App *a, const char *text)
{
    app_log("toast: %s", text); /* every message the user saw, errors included */
    if (a->msgImportant && a->msg[0] && a->frame <= a->msgUntil) { /* waits its turn (e.g. "started" at launch) */
        snprintf(a->msgNext, sizeof(a->msgNext), "%s", text);
        return;
    }
    snprintf(a->msg, sizeof(a->msg), "%s", text);
    a->msgImportant = false;
    a->msgUntil = a->frame + 60 * (4 + (u32)strlen(text) / 100); /* long ones stay longer */
}

/* A message the user must not miss (a recording cut off or stopped by a restart): 10 s at least,
   and the next ordinary one waits behind it (2026-11-07: "started" covered it after 0.7 s). */
static void say_important(App *a, const char *text)
{
    app_log("toast: %s", text);
    snprintf(a->msg, sizeof(a->msg), "%s", text);
    a->msgImportant = true;
    a->msgUntil = a->frame + 60 * 10;
}

static void toast_tick(App *a)
{
    /* the first run's language and guide come first: an important message waits for them */
    if (a->msgImportant && ((a->screen == SCR_LANG && a->langFirst) || a->screen == SCR_GUIDE))
        a->msgUntil = a->frame + 60 * 10;
    if (a->msgNext[0] && a->frame > a->msgUntil) {
        snprintf(a->msg, sizeof(a->msg), "%s", a->msgNext);
        a->msgNext[0] = 0;
        a->msgImportant = false;
        a->msgUntil = a->frame + 60 * (4 + (u32)strlen(a->msg) / 100);
    }
}

static void go(App *a, Screen s, int focus)
{
    static const char *const names[] = {"panel", "firstrun", "help", "settings", "hotkey", "gallery", "player",
                                        "download", "uninstall", "uninstalled", "guide", "lang", "settings group", "sd test", "update", "led", "screenshot"};
    if (s != a->screen || !a->frame)
        app_log("screen: %s", (unsigned)s < sizeof(names) / sizeof(names[0]) ? names[s] : "?");
    a->screen = s;
    a->focus = focus;
}

/* The console turned off / restarted mid-recording (the module left a note): say so once. */
static void tell_system_stop(App *a)
{
    char stopped[48];
    bool game = false;
    if (recorder_take_system_stop(stopped, sizeof(stopped), &game)) {
        char when[48], msg[512];
        format_name(when, sizeof(when), stopped);
        snprintf(msg, sizeof(msg), T(game ? S_MSG_GAME_STOP : S_MSG_SYSTEM_STOP), when);
        app_log("system stop: %s%s", stopped, game ? " (an extended-memory game closed)" : "");
        say_important(a, msg);
    }
}

static void apply_language(App *a);

/* 2.1's first start: config.ini has no screenshot_hotkey yet. Y + SELECT, unless one of the user's
   own hotkeys holds it (or it holds one): then the next free one, said once. Written either way, so
   the module and the app read the same. */
static void shot_hotkey_migrate(App *a)
{
    if (a->cfg.shotHotkeySet)
        return;
    const u32 want = hk_mask(HK_SHOT_DEFAULT);
    const u32 pick = hk_shot_default(hk_mask(a->cfg.hotkey), hk_mask(a->cfg.replayHotkey));
    char cfg[48], label[48], was[48], msg[256];
    hk_text(pick, cfg, sizeof(cfg));
    app_log("setting: screenshot_hotkey=%s (first start with screenshots)", cfg);
    config_set("screenshot_hotkey", cfg);
    config_load(&a->cfg);
    recorder_command(REC_CMD_RELOAD); /* a running module reads it now (an older one is restarted anyway) */
    if (pick != want && a->cfg.guideSeen) {
        hk_label(pick, label, sizeof(label));
        hk_label(want, was, sizeof(was));
        snprintf(msg, sizeof(msg), T(S_MSG_SHOT_MOVED), label, was);
        say_important(a, msg);
    }
}

void app_init(App *a, const char *selfPath)
{
    memset(a, 0, sizeof(*a));
    snprintf(a->selfPath, sizeof(a->selfPath), "%s", selfPath);
    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
    a->new3ds = n3ds;
    config_load(&a->cfg);
    apply_language(a);
    a->lumaVersion = recorder_luma_version();
    SdInfo first; /* the first screen needs it: read once here, then by the info thread */
    info_read(&first, true);
    g_infoSnap = first;
    info_apply(a, &first);
    recorder_status(&a->st);
    a->shotsSeen = a->st.shots;
    shot_hotkey_migrate(a);
    LightLock_Init(&g_infoLock);
    LightEvent_Init(&g_infoWake, RESET_ONESHOT);
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    g_lastThumb = malloc(GAL_LAST_W * GAL_LAST_H * 2);
    g_lastTexOk = C3D_TexInit(&g_lastTex, GAL_LAST_W, GAL_LAST_H, GPU_RGB565);
    if (g_lastTexOk)
        C3D_TexSetFilter(&g_lastTex, GPU_LINEAR, GPU_LINEAR);
    g_info = threadCreate(info_main, NULL, 16 * 1024, prio + 2, -2, false);
    prepare_set_inputs(a->cfg.mp4Inputs);   /* Buttons In Video (the console's MP4s, and the phone page's) */
    prepare_set_profile(a->cfg.prepProfile);
    server_set_inputs(a->cfg.mp4Inputs);
    prepare_start(n3ds, n3ds && a->cfg.mp4Slices, a->cfg.convertAuto); /* recordings become MP4s for the phone in the background */
#ifndef UI_TOUR /* the screen tour runs in Azahar: its logs are no console's */
    stats_start(a->cfg.stats); /* new log lines to the developer, quietly (stats.h) */
    update_start(a->cfg.updates, a->selfPath); /* a newer version? (update.h) */
#endif
    /* The recorder starts with the app. Only when Luma cannot load it does the first-run
       screen come up, to say what to change. */
    /* After an app update the running module is the older one: it is restarted with the new one
       (only when idle: a recording is never cut for it). */
    const bool outdated = a->st.running && a->moduleFile == MODULE_DIFFERENT &&
                          (a->st.state == REC_STATE_IDLE || a->st.state == REC_STATE_REPLAY);
    const bool autoStart = (!a->st.running || outdated) && a->lumaModules;
    if (a->cfg.guideSeen) /* else after the first run's language and guide (in its language) */
        tell_system_stop(a);
    app_log("app: %s, lang %s, guide %s, module %s (state %lu, file %s), Luma modules %s%s, SD free %lu MB, "
            "%lu recordings (%llu MB)%s",
            n3ds ? "New 3DS" : "Old 3DS", LANGS[a->cfg.lang].code, a->cfg.guideSeen ? "seen" : "first run",
            a->st.running ? "running" : "not running", (unsigned long)a->st.state,
            a->moduleFile == MODULE_SAME ? "same" : a->moduleFile == MODULE_DIFFERENT ? "different" : "missing",
            a->lumaModules ? "on" : "OFF", recorder_luma_sd_mode() ? "" : ", Luma STARTED FROM CTRNAND",
            (unsigned long)a->sdFreeMb, (unsigned long)a->files.count,
            (unsigned long long)(a->files.bytes >> 20), outdated ? ", outdated module: restarting it" : "");
    if (autoStart) {
        /* The recorder was not running: the console has been turned on (or restarted) since it last
           did. The replay buffer starts each such session switched off: it is turned on for a play
           session, not left writing to the card for good. An update of a running recorder keeps it. */
        const bool reboot = recorder_take_reboot(30ull * 60 * 1000); /* a game's reboot back to HOME, not a power-on */
        if (!a->st.running && a->cfg.replay && reboot)
            app_log("replay: kept on (the console rebooted for a game's memory, no power-off)");
        else if (!a->st.running && a->cfg.replay) {
            app_log("setting: replay=off (the recorder starts after a power-on)");
            config_set("replay", "off");
            config_load(&a->cfg);
        }
        a->pending = ACT_START;
        a->busy = T(S_STATE_STARTING);
    }
    const Screen next = a->st.running || autoStart ? SCR_PANEL : SCR_FIRSTRUN;
    if (!a->cfg.guideSeen) { /* the very first run: the language, how to use it, then on */
        a->afterGuide = next;
        a->guidePage = 0;
        a->langFirst = !a->cfg.langSet;
        if (a->langFirst) { /* the console's own language in focus (its font loads when it is chosen) */
            a->cfg.lang = i18n_lang_from_system(app_console()->sysLangId);
            i18n_set_lang(a->cfg.lang);
        }
        lang_scroll_to(a->cfg.lang);
        go(a, a->cfg.langSet ? SCR_GUIDE : SCR_LANG, a->cfg.langSet ? 0 : a->cfg.lang);
    } else
        go(a, next, 0);
}

void app_exit(App *a)
{
    led_flush(a);
    if (a->screen == SCR_PHONE)
        server_stop();
    if (a->screen == SCR_PHONE)
        gal_stop();
    if (a->screen == SCR_PLAYER)
        player_stop();
    if (a->screen == SCR_GALLERY || a->screen == SCR_PLAYER)
        gal_stop();
    if (g_info) {
        g_infoQuit = true;
        LightEvent_Signal(&g_infoWake);
        threadJoin(g_info, U64_MAX);
        threadFree(g_info);
        g_info = NULL;
    }
    stats_stop();
    update_stop();
    support_stop();
    prepare_stop(); /* the job keeps its resume point */
}


/* Blocking actions (install + start the module, stop it: up to 15 s while a recording is saved,
   uninstall) run on a worker thread, so the screens keep drawing and the spinner turns. The UI
   only waits for it; it reads no module state meanwhile. */
static Thread g_worker;
static volatile bool g_workDone;
static int g_workAct;
static Result g_workRc;
static const char *g_workStep;
static bool g_workOk;
static const App *g_workApp;

static void worker_main(void *arg)
{
    (void)arg;
    if (g_workAct == ACT_START)
        g_workRc = recorder_install_and_start(&g_workStep);
    else if (g_workAct == ACT_STOP)
        g_workOk = recorder_stop();
    else if (g_workAct == ACT_UNINSTALL) {
        g_workOk = recorder_uninstall(g_workApp->deleteRecordings, g_workApp->selfPath);
    }
    g_workDone = true;
}

/* Returns true while an action is running (the caller then skips input). */
static bool run_pending(App *a)
{
    if (!g_worker) {
        /* uninstall: the conversion and info threads stop first, here on the UI thread (APT's hook
           list is changed by it): their open .part / .jpart files and their log lines (app.log
           made again) kept /3ds/recorder from being removed */
        if (a->pending == ACT_UNINSTALL)
            app_exit(a);
        g_workAct = a->pending;
        g_workApp = a;
        g_workDone = false;
        g_workStep = "";
        s32 prio = 0x30;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        g_worker = threadCreate(worker_main, NULL, 16 * 1024, prio + 1, -2, false);
        app_log("action %d: worker %s (main thread priority %02lX)", g_workAct, g_worker ? "started" : "NOT created",
                (unsigned long)prio);
        if (!g_worker) { /* no thread: run it here, the spinner stops for that time */
            worker_main(NULL);
            g_workDone = true;
        } else
            return true;
    }
    if (!g_workDone)
        return true;
    if (g_worker) {
        threadJoin(g_worker, U64_MAX);
        threadFree(g_worker);
        g_worker = NULL;
    }
    const int act = a->pending;
    a->pending = ACT_NONE;
    a->busy = NULL;
    char buf[512];   /* the longest message (S_MSG_START_NAND_LUMA, Ukrainian) is ~370 bytes */
    app_log("action %d done: rc %08lX, ok %d, step '%s'", act, (unsigned long)g_workRc, g_workOk, g_workStep);
    if (act == ACT_START) {
        g_infoModuleWanted = true; /* the module file may have been installed */
        refresh(a, true);
        if (R_SUCCEEDED(g_workRc)) {
            say(a, T(S_MSG_STARTED));
            if (a->screen == SCR_FIRSTRUN)
                go(a, SCR_PANEL, 0);
        } else if (g_workRc == -3) {
            /* recorder_install_and_start: Luma's "Enable loading external FIRMs and modules" is off.
               The first-run screen says how to turn it on; a toast "(luma, FFFFFFFD)" did not
               (the most frequent start error in the field logs, 45 times by 2026-11-23, issue #4) */
            app_log("start refused: Luma's external modules option is off: first-run screen");
            a->lumaModules = false;
            go(a, SCR_FIRSTRUN, 0);
        } else {
            /* C8804478 (FS: not found) from pm when it launched the module. Luma started from
               CTRNAND looks for the module there, not on the SD card (recorder_luma_sd_mode); else
               seen on Luma 13.3.3 and gone after an update (field logs 2026-11-20/21, issue #4) */
            const bool notFound = g_workRc == (Result)0xC8804478;
            snprintf(buf, sizeof(buf),
                     T(!notFound ? S_MSG_START_FAILED : !recorder_luma_sd_mode() ? S_MSG_START_NAND_LUMA : S_MSG_START_OLD_LUMA),
                     g_workStep, (unsigned long)g_workRc);
            say(a, buf);
        }
    } else if (act == ACT_STOP) {
        say(a, g_workOk ? T(S_MSG_STOPPED) : T(S_MSG_STOP_FAILED));
        refresh(a, true);
    } else if (act == ACT_UNINSTALL) {
        a->uninstallOk = g_workOk;
        go(a, SCR_UNINSTALLED, 0);
    }
    return false;
}

/* the texts and the font of a->cfg.lang (Japanese, Chinese: their own font, loaded here) */
static void apply_language(App *a)
{
    i18n_set_lang(a->cfg.lang);
    const u64 t0 = osGetTime();
    if (!ui_set_script(LANGS[a->cfg.lang].script))
        app_log("font for %s: not loaded", LANGS[a->cfg.lang].code);
    else if (LANGS[a->cfg.lang].script != SCRIPT_LATIN)
        app_log("font for %s: %llu ms", LANGS[a->cfg.lang].code, osGetTime() - t0);
}

static void set_language(App *a, int lang)
{
    if ((unsigned)lang >= LANG_COUNT || a->cfg.lang == (Lang)lang)
        return;
    a->cfg.lang = (Lang)lang;
    apply_language(a);
    config_set("lang", LANGS[lang].code);
}

/* X on the first screens: the next language, without the list */
static void next_language(App *a) { set_language(a, (a->cfg.lang + 1) % LANG_COUNT); }

static void open_languages(App *a, Screen back, int backFocus)
{
    a->langFirst = false;
    g_langSaved = a->cfg.lang;
    lang_scroll_to(a->cfg.lang);
    a->langBack = back;
    a->langBackFocus = backFocus;
    go(a, SCR_LANG, a->cfg.lang);
}

/* ------------------------------------------------------------------ hotkey */

/* The rules and config.ini's form are in hotkey_core.c (tests/host/test_hotkey.c); its button bits
   are the HID ones. ZL / ZR are offered on New 3DS once their input is read (g_zlzr). */
_Static_assert((u32)HK_A == KEY_A && (u32)HK_B == KEY_B && (u32)HK_X == KEY_X && (u32)HK_Y == KEY_Y &&
                   (u32)HK_L == KEY_L && (u32)HK_R == KEY_R && (u32)HK_SELECT == KEY_SELECT && (u32)HK_START == KEY_START &&
                   (u32)HK_UP == KEY_DUP && (u32)HK_DOWN == KEY_DDOWN && (u32)HK_LEFT == KEY_DLEFT &&
                   (u32)HK_RIGHT == KEY_DRIGHT && (u32)HK_ZL == KEY_ZL && (u32)HK_ZR == KEY_ZR,
               "hotkey bits are the HID ones");
static bool g_zlzr;   /* ZL / ZR can be read here (New 3DS, ir:rst): they may be part of a hotkey */
void app_set_zlzr(bool on) { g_zlzr = on; }

static Str hk_problem_text(HkProblem p)
{
    switch (p) {
    case HK_ERR_LR: return S_HK_ERR_LR;
    case HK_ERR_ROSALINA: return S_HK_ERR_ROSALINA;
    case HK_ERR_FACE: return S_HK_ERR_FACE;
    case HK_ERR_OTHER: return S_HK_ERR_OTHER;
    case HK_ERR_COUNT: return S_HK_TOO_MANY;
    default: return S_HK_OK;
    }
}

static float hk_chips_width(u32 m)
{
    float w = 0;
    bool first = true;
    for (int i = 0; i < HK_COUNT; i++)
        if (m & HK_KEYS[i].key) {
            if (!first)
                w += ui_text_width(9, FONT_REG, "+") + 3;
            w += ui_key_chip_width(HK_KEYS[i].label) + 3;
            first = false;
        }
    return w;
}

/* Draws key chips for a mask; returns the width. */
static float hk_chips(float x, float y, u32 m, u32 color)
{
    const float x0 = x;
    bool first = true;
    for (int i = 0; i < HK_COUNT; i++)
        if (m & HK_KEYS[i].key) {
            if (!first)
                x += ui_text(x, y + 1, 9, FONT_REG, color, "+") + 3;
            x += ui_key_chip(x, y, HK_KEYS[i].label) + 3;
            first = false;
        }
    return x - x0;
}

/* A sentence with hotkeys in it ("In a game or HOME press %s"): the text around each %s, and the
   hotkey's buttons in place of it (m1 for the first %s, m2 for the second). Draws only if `draw`;
   returns the width. The buttons are 14 high from y; the text sits on their middle. */
static float hk_line(float x, float y, float px, u32 color, const char *fmt, u32 m1, u32 m2, bool draw)
{
    const float x0 = x, ty = y + (14 - px * 1.3f) / 2;
    char part[160];
    int n = 0;
    for (const char *p = fmt; *p;) {
        const char *s = strstr(p, "%s");
        const size_t len = s ? (size_t)(s - p) : strlen(p);
        if (len) {
            snprintf(part, sizeof(part), "%.*s", (int)(len < sizeof(part) ? len : sizeof(part) - 1), p);
            x += draw ? ui_text(x, ty, px, FONT_REG, color, part) : ui_text_width(px, FONT_REG, part);
        }
        if (!s)
            break;
        const u32 m = n++ ? m2 : m1;
        x += draw ? hk_chips(x, y, m, color) : hk_chips_width(m);
        p = s + 2;
    }
    return x - x0;
}

/* ------------------------------------------------------------------ settings */

static void apply_setting(App *a, const char *key, const char *value)
{
    app_log("setting: %s=%s", key, value);
    config_set(key, value);
    config_load(&a->cfg);
    recorder_command(REC_CMD_RELOAD); /* the module reads it now, or after a running recording */
}

/* several at once: one write of the file, one reload in the module (a LED preset: 5 keys) */
static void apply_settings(App *a, const char *const *keys, const char *const *values, int n)
{
    for (int i = 0; i < n; i++)
        app_log("setting: %s=%s", keys[i], values[i]);
    config_set_many(keys, values, n);
    config_load(&a->cfg);
    recorder_command(REC_CMD_RELOAD);
}

static int led_preset_now(const App *a);
/* Frame rate: 15 / 20 / 30; a New 3DS 45 and 60 too (every frame of a 60 fps game; the module steps
   down by itself when the card cannot keep up). An Old 3DS has neither the processor nor the card. */
static const char *const FPS_LABEL[5] = {"15", "20", "30 fps", "45", "60 fps"};
static const char *const FPS_LABEL_N3DS[5] = {"15", "20", "30", "45", "60 fps"};
static const int FPS_VALUE[5] = {15, 20, 30, 45, 60};

static int fps_count(const App *a) { return a->new3ds ? 5 : 3; }
static int fps_index(const App *a)
{
    for (int i = fps_count(a) - 1; i >= 0; i--)
        if (a->cfg.fps >= FPS_VALUE[i])
            return i;
    return 2;
}

/* Segmented control on the right of a settings row: option rects, right-aligned. */
static void seg_layout(Rect row, const char *const *labels, int n, Rect *out)
{
    float x = row.x + row.w - 3;
    for (int i = n - 1; i >= 0; i--) {
        const float w = ui_text_width(9, FONT_BOLD, labels[i]) + 14;
        x -= w;
        out[i] = (Rect){x, row.y + 3, w, row.h - 6};
        x -= 2;
    }
}

typedef struct {
    const char *labels[5];
    int n, sel, disabled; /* disabled: option index, -1 none */
} Seg;

/* The bottom screen's own rate (bottom_fps, #18): 0 = the same as the frame rate. More values than a
   segmented control holds: the row shows one and ◀ ▶ step through them. */
static const int BOTTOM_FPS[6] = {0, 30, 15, 10, 5, 1};   /* 30: under 45 / 60 (New 3DS) */

static int bottom_fps_index(const App *a)
{
    for (int i = 0; i < 6; i++)
        if (BOTTOM_FPS[i] == a->cfg.bottomFps)
            return i;
    return 0;
}

static const char *bottom_fps_label(const App *a, char *buf, size_t cap)
{
    const int v = a->cfg.bottomFps;
    if (!v || v >= a->cfg.fps)   /* (with Main Screen → Bottom the row is the top screen's) */
        return T(a->cfg.mainBottom ? S_TOP_SAME : S_BOTTOM_SAME);
    snprintf(buf, cap, "%d fps", v);
    return buf;
}

static bool bottom_fps_on(const App *a) { return a->cfg.screens == SCREENS_BOTH; }

/* Replay Length (replay_sec): more values than a segmented control holds, a stepper like Bottom Screen FPS */
static const int REPLAY_SEC[5] = {15, 30, 60, 120, 300};

static int replay_len_index(const App *a)
{
    for (int i = 0; i < 5; i++)
        if (REPLAY_SEC[i] == a->cfg.replaySec)
            return i;
    return 1;
}

/* "30 s", "2 min" */
static const char *replay_len_label(int sec, char *buf, size_t cap)
{
    if (sec >= 60)
        snprintf(buf, cap, T(S_UNIT_MIN), sec / 60);
    else
        snprintf(buf, cap, T(S_UNIT_SEC), sec);
    return buf;
}

static void step_replay_len(App *a, int dir, bool wrap);

static bool row_seg(const App *a, int row, Seg *g)
{
    switch (row) {
    case ROW_FPS:
        if (a->new3ds)
            *g = (Seg){{FPS_LABEL_N3DS[0], FPS_LABEL_N3DS[1], FPS_LABEL_N3DS[2], FPS_LABEL_N3DS[3], FPS_LABEL_N3DS[4]}, 5, fps_index(a), -1};
        else
            *g = (Seg){{FPS_LABEL[0], FPS_LABEL[1], FPS_LABEL[2]}, 3, fps_index(a), -1};
        return true;
    case ROW_SCREENS:
        *g = (Seg){{T(S_BOTH), T(S_TOP), T(S_BOTTOM)}, 3, a->cfg.screens, -1};
        return true;
    case ROW_QUALITY:
        *g = (Seg){{T(S_Q_AUTO), T(S_Q_LOSSLESS), NULL}, 2, a->cfg.lossless ? 1 : 0, -1};
        return true;
    case ROW_LED:
        *g = (Seg){{T(S_LED_PULSE), T(S_LED_SOLID), T(S_LED_OFF)}, 3, a->cfg.led == 2 ? 0 : a->cfg.led == 1 ? 1 : 2, -1};
        return true;
    case ROW_CONVERT:
        *g = (Seg){{T(S_CONVERT_AUTO), T(S_CONVERT_MANUAL), NULL}, 2, a->cfg.convertAuto ? 0 : 1, -1};
        return true;
    case ROW_MAIN_SCREEN:
        *g = (Seg){{T(S_TOP), T(S_BOTTOM), NULL}, 2, a->cfg.mainBottom ? 1 : 0, -1};
        return true;
    case ROW_SHOT_SCREENS:
        *g = (Seg){{T(S_BOTH), T(S_TOP), T(S_BOTTOM)}, 3, a->cfg.shotScreens, -1};
        return true;
    }
    return false;
}

static void choose(App *a, int row, int opt)
{
    switch (row) {
    case ROW_FPS:
        if (FPS_VALUE[opt] != a->cfg.fps) {
            char v[8];
            snprintf(v, sizeof(v), "%d", FPS_VALUE[opt]);
            apply_setting(a, "fps", v);
        }
        break;
    case ROW_SCREENS:
        if (opt != a->cfg.screens) {
            static const char *const V[3] = {"both", "top", "bottom"};
            apply_setting(a, "screens", V[opt]);
        }
        break;
    case ROW_SHOT_SCREENS:
        if (opt != a->cfg.shotScreens) {
            static const char *const V[3] = {"both", "top", "bottom"};
            apply_setting(a, "screenshot_screens", V[opt]);
        }
        break;
    case ROW_QUALITY:
        if ((opt == 1) != a->cfg.lossless)
            apply_setting(a, "quality", opt == 1 ? "lossless" : "auto");
        break;
    case ROW_LED: {
        static const char *const V[3] = {"pulse", "solid", "off"};
        static const int L[3] = {2, 1, 0};
        if (L[opt] != a->cfg.led)
            apply_setting(a, "led", V[opt]);
        break;
    }
    case ROW_CONVERT:
        if ((opt == 0) != a->cfg.convertAuto) {
            apply_setting(a, "convert", opt == 0 ? "auto" : "manual");
            prepare_set_auto(a->cfg.convertAuto);
        }
        break;
    case ROW_MAIN_SCREEN:
        if (!bottom_fps_on(a))
            say(a, T(S_MSG_MAIN_BOTH));
        else if ((opt == 1) != a->cfg.mainBottom)
            apply_setting(a, "main_screen", opt == 1 ? "bottom" : "top");
        break;
    }
}

static void step_replay_len(App *a, int dir, bool wrap)
{
    int i = replay_len_index(a) + dir;
    if (wrap)
        i = (i + 5) % 5;
    if (i < 0 || i > 4)
        return;
    char v[8];
    snprintf(v, sizeof(v), "%d", REPLAY_SEC[i]);
    apply_setting(a, "replay_sec", v);
}

static void set_mp4_inputs(App *a, bool on)
{
    if (on == a->cfg.mp4Inputs)
        return;
    apply_setting(a, "mp4_inputs", on ? "on" : "off");
    prepare_set_inputs(on);
    server_set_inputs(on);
}

static void open_sdtest(App *a);
static void toggle_replay(App *a);
static void toggle_shots(App *a);

/* ◀ ▶ on Bottom Screen FPS (dir -1 / +1; A goes round) */
static void step_bottom_fps(App *a, int dir, bool wrap)
{
    if (!bottom_fps_on(a)) {
        say(a, T(S_MSG_BOTTOM_BOTH));
        return;
    }
    int i = bottom_fps_index(a);
    do { /* a rate at or above the frame rate is the same as Same: stepped over */
        i += dir;
        if (wrap)
            i = (i + 6) % 6;
        if (i < 0 || i > 5)
            return;
    } while (BOTTOM_FPS[i] && BOTTOM_FPS[i] >= a->cfg.fps);
    char v[8];
    snprintf(v, sizeof(v), "%d", BOTTOM_FPS[i]);
    apply_setting(a, "bottom_fps", v);
}

static int g_hkFrom; /* the page the hotkey screen was opened from: HK_STEP_* (Recorder, Replay, Screenshots) */

/* Opens on the two hotkeys: the D-pad picks one (the top screen shows it on the console), A or a
   tap on its row listens for a new combination, B goes back. */
static void open_hotkey(App *a, int step)
{
    a->hkStep = g_hkFrom = step;
    a->hkHeld = a->hkCand = 0;
    a->hkReview = a->hkCapture = false;
    a->hkWaitRelease = false;
    go(a, SCR_HOTKEY, 0);
}

/* Launch On Startup: the module sets it up when it reads the setting; its answer comes through
   the status (autostart_tick). Not switched on without Luma's game patching: nothing would start. */
static void set_autostart(App *a, bool on)
{
    if (on == a->cfg.autostart)
        return;
    if (on && !recorder_luma_patching_on()) {
        say(a, T(S_MSG_AUTO_PATCHING));
        return;
    }
    apply_setting(a, "autostart", on ? "on" : "off");
    a->autoWait = on ? a->frame + 60 * 6 : 0;
    a->autoWarned = false;
    if (!on)
        say(a, T(S_MSG_AUTO_OFF));
}

static void set_stats(App *a, bool on)
{
    if (on == a->cfg.stats)
        return;
    apply_setting(a, "stats", on ? "on" : "off");
    stats_set_enabled(on); /* on again: from the next launch */
}

static void settings_activate(App *a, int row)
{
    Seg g;
    if (row_seg(a, row, &g)) {
        choose(a, row, (g.sel + 1) % g.n);
    } else if (row == ROW_BOTTOM_FPS)
        step_bottom_fps(a, 1, true);
    else if (row == ROW_REPLAY_LEN)
        step_replay_len(a, 1, true);
    else if (row == ROW_INPUTS)
        apply_setting(a, "inputs", a->cfg.inputs ? "off" : "on");
    else if (row == ROW_MP4_INPUTS)
        set_mp4_inputs(a, !a->cfg.mp4Inputs);
    else if (row == ROW_SDTEST)
        open_sdtest(a);
    else if (row == ROW_UPDATES)
        go(a, SCR_UPDATE, 2);
    else if (row == ROW_SOUND)
        apply_setting(a, "audio", a->cfg.audio ? "off" : "on");
    else if (row == ROW_AUTOSTART)
        set_autostart(a, !a->cfg.autostart);
    else if (row == ROW_LID)
        apply_setting(a, "lid_work", a->cfg.lidWork ? "off" : "on");
    else if (row == ROW_STATS)
        set_stats(a, !a->cfg.stats);
    else if (row == ROW_HOTKEY || row == ROW_REPLAY_HOTKEY || row == ROW_SHOT_HOTKEY)
        open_hotkey(a, row == ROW_SHOT_HOTKEY ? HK_STEP_SHOT : row == ROW_REPLAY_HOTKEY ? HK_STEP_REPLAY : HK_STEP_REC);
    else if (row == ROW_REPLAY)
        toggle_replay(a);
    else if (row == ROW_SHOTS)
        toggle_shots(a);
    else if (row == ROW_GAL_DAYS)
        apply_setting(a, "gallery_days", a->cfg.galDays ? "off" : "on");
    else if (row == ROW_REC_FROM_REPLAY)
        apply_setting(a, "rec_from_replay", a->cfg.recFromReplay ? "off" : "on");
    else if (row == ROW_UNINSTALL) {
        a->deleteRecordings = false;
        go(a, SCR_UNINSTALL, 1);
    }
}

/* the row in focus in the open group (ROW_*), -1 on the groups' list */
static int set_focus_row(const App *a)
{
    if (a->screen != SCR_SETGROUP || a->setGroup >= GRP_LANG || a->focus < 0 || a->focus >= GROUP_N[a->setGroup])
        return -1;
    return GROUP_ROWS[a->setGroup][a->focus];
}

/* back into a group at one of its rows (from the hotkey and uninstall screens) */
static void open_group_at(App *a, int group, int row)
{
    a->setGroup = group;
    int f = 0;
    for (int i = 0; i < GROUP_N[group]; i++)
        if (GROUP_ROWS[group][i] == row)
            f = i;
    go(a, SCR_SETGROUP, f);
}

/* ------------------------------------------------------------------ update */

static void open_gallery(App *a, const char *select);
static void open_guide(App *a, Screen after);
static void open_help(App *a, Screen back);

static void panel_activate(App *a, int tile)
{
    if (tile == 0) {
        if (a->st.running && a->st.state == REC_STATE_RECORDING)
            recorder_command(REC_CMD_STOP);
        else if (a->st.running) {
            a->pending = ACT_STOP;
            a->busy = T(S_STATE_STOPPING);
        } else {
            a->pending = ACT_START;
            a->busy = T(S_STATE_STARTING);
        }
    } else if (tile == 1)
        open_gallery(a, NULL);
    else if (tile == 2) /* downloading is in the gallery (Y on a recording) */
        open_help(a, SCR_PANEL);
    else if (tile == 3)
        go(a, SCR_SETTINGS, 0);
}

static void open_help(App *a, Screen back)
{
    a->back = back;
    a->backFocus = a->focus;
    a->helpTopic = 0;
    g_helpScroll = 0;
    support_fetch(); /* the support topic joins the list when its links arrive */
    go(a, SCR_HELP, 0);
}

/* Home focus: 0 the Recorder card (its switch, or Stop while recording), 5 the Replay card (its
   switch), 6 / 7 their gears, 1-3 Gallery / Help / Settings, 8 the update bar, 9 / 10 the
   Screenshots card and its gear. */
enum { FOCUS_REPLAY = 5, FOCUS_REC_GEAR, FOCUS_REPLAY_GEAR, FOCUS_FOOT, FOCUS_SHOT, FOCUS_SHOT_GEAR };
static bool update_shown(void);

/* The gear on a mode's card: that mode's page (Settings → Recorder / Replay). */
static void open_mode_page(App *a, int group)
{
    a->setFromHome = true;
    if (group == GRP_REPLAY)
        open_group_at(a, GRP_REPLAY, ROW_REPLAY);
    else if (group == GRP_SHOTS)
        open_group_at(a, GRP_SHOTS, ROW_SHOTS);
    else
        open_group_at(a, GRP_RECORDING, ROW_HOTKEY);
}

/* Screenshots on / off: what the hotkey then does, said once */
static void toggle_shots(App *a)
{
    apply_setting(a, "screenshots", a->cfg.shots ? "off" : "on");
    if (a->cfg.shots) {
        char hk[48], msg[256];
        hk_label(hk_mask(a->cfg.shotHotkey), hk, sizeof(hk));
        snprintf(msg, sizeof(msg), T(S_MSG_SHOTS_ON), hk);
        say(a, msg);
    } else
        say(a, T(S_MSG_SHOTS_OFF));
}

static void toggle_replay(App *a)
{
    char len[16];
    replay_len_label(a->cfg.replaySec, len, sizeof(len));
    if (!a->cfg.replay && a->sdFreeMb < replay_need_mb(a->cfg.replaySec)) {
        char msg[192];
        snprintf(msg, sizeof(msg), T(S_MSG_REPLAY_SPACE), len, (unsigned)replay_need_mb(a->cfg.replaySec));
        say(a, msg);
        return;
    }
    apply_setting(a, "replay", a->cfg.replay ? "off" : "on");
    a->replayWarned = false;
    if (a->cfg.replay) {
        char hk[48], msg[256];
        hk_label(hk_mask(a->cfg.replayHotkey), hk, sizeof(hk));
        snprintf(msg, sizeof(msg), T(S_MSG_REPLAY_ON), hk, len);
        say(a, msg);
    } else
        say(a, T(S_MSG_REPLAY_OFF));
}

static void update_panel(App *a, const Input *in)
{
    const u32 d = in->down;
    const bool running = a->st.running && a->st.state != REC_STATE_EXITED;
    const bool recording = running && a->st.state == REC_STATE_RECORDING;
    const bool foot = update_shown() && !recording; /* the update bar takes the keys' row */
    int f = a->focus;
    if ((f == FOCUS_REC_GEAR && recording) || (f == FOCUS_FOOT && !foot))
        f = 0;
    if (d & KEY_DUP)
        f = f == FOCUS_REPLAY ? 0 : f == FOCUS_REPLAY_GEAR ? (recording ? 0 : FOCUS_REC_GEAR)
            : f == FOCUS_SHOT ? FOCUS_REPLAY : f == FOCUS_SHOT_GEAR ? FOCUS_REPLAY_GEAR
            : f == 1 || f == 2 ? FOCUS_SHOT : f == 3 ? FOCUS_SHOT_GEAR : f == FOCUS_FOOT ? 2 : f;
    if (d & KEY_DDOWN)
        f = f == 0 ? FOCUS_REPLAY : f == FOCUS_REC_GEAR ? FOCUS_REPLAY_GEAR : f == FOCUS_REPLAY ? FOCUS_SHOT
            : f == FOCUS_REPLAY_GEAR ? FOCUS_SHOT_GEAR : f == FOCUS_SHOT ? 1 : f == FOCUS_SHOT_GEAR ? 3
            : f >= 1 && f <= 3 && foot ? FOCUS_FOOT : f;
    if (d & KEY_DLEFT)
        f = f == FOCUS_REC_GEAR ? 0 : f == FOCUS_REPLAY_GEAR ? FOCUS_REPLAY : f == FOCUS_SHOT_GEAR ? FOCUS_SHOT
            : f == 2 || f == 3 ? f - 1 : f;
    if (d & KEY_DRIGHT)
        f = f == 0 && !recording ? FOCUS_REC_GEAR : f == FOCUS_REPLAY ? FOCUS_REPLAY_GEAR : f == FOCUS_SHOT ? FOCUS_SHOT_GEAR
            : f == 1 || f == 2 ? f + 1 : f;
    a->focus = f;
    int act = -1;
    if (d & KEY_A)
        act = f;
    /* touch: the gears first (they are inside the cards) */
    if (!recording && hit(HOME_REC_GEAR, in))
        act = FOCUS_REC_GEAR;
    else if (hit(HOME_REPLAY_GEAR, in))
        act = FOCUS_REPLAY_GEAR;
    else if (hit(HOME_SHOT_GEAR, in))
        act = FOCUS_SHOT_GEAR;
    else if (hit(HOME_REC, in))
        act = 0;
    else if (hit(HOME_REPLAY, in))
        act = FOCUS_REPLAY;
    else if (hit(HOME_SHOT, in))
        act = FOCUS_SHOT;
    else if (foot && hit(HOME_FOOT, in))
        act = FOCUS_FOOT;
    for (int i = 0; i < 3; i++)
        if (hit(HOME_TILE[i], in))
            act = i + 1;
    if (act >= 0 && act != (int)(d & KEY_A ? f : -2))
        a->focus = act;
    if (act == FOCUS_REPLAY) {
        if (!recording) /* the replay pauses while a recording runs */
            toggle_replay(a);
    } else if (act == FOCUS_SHOT)
        toggle_shots(a);
    else if (act == FOCUS_REC_GEAR)
        open_mode_page(a, GRP_RECORDING);
    else if (act == FOCUS_REPLAY_GEAR)
        open_mode_page(a, GRP_REPLAY);
    else if (act == FOCUS_SHOT_GEAR)
        open_mode_page(a, GRP_SHOTS);
    else if (act == FOCUS_FOOT)
        open_group_at(a, GRP_APP, ROW_UPDATES);
    else if (act >= 0 && act <= 3)
        panel_activate(a, act);
    if ((d & KEY_Y) && a->files.newest[0]) { /* the last recording: straight into the player */
        open_gallery(a, a->files.newest);
        a->galAutoPlay = true;
    }
    if (d & KEY_SELECT)
        open_help(a, SCR_PANEL);
    if (d & KEY_START)
        a->quit = true;
}

static void update_firstrun(App *a, const Input *in)
{
    const u32 d = in->down;
    const bool canStart = a->lumaModules;
    if (d & KEY_DLEFT)
        a->focus = 0;
    if (d & KEY_DRIGHT && canStart)
        a->focus = 1;
    if (!canStart)
        a->focus = 0;
    int act = -1;
    if (d & KEY_A)
        act = a->focus;
    if (d & KEY_B)
        act = 0;
    if (hit(FR_LATER, in))
        act = 0;
    if (hit(FR_START, in) && canStart)
        act = 1;
    if (d & KEY_START)
        a->quit = true;
    if (d & KEY_X)
        next_language(a);
    if (act == 0)
        go(a, SCR_PANEL, 0);
    else if (act == 1) {
        a->pending = ACT_START;
        a->busy = T(S_STATE_STARTING);
    }
}

static void help_scroll_clamp(void)
{
    if (g_helpScroll > help_scroll_max())
        g_helpScroll = help_scroll_max();
    if (g_helpScroll < 0)
        g_helpScroll = 0;
}

/* the focused topic wholly on screen */
static void help_scroll_to(int topic)
{
    const Rect r = help_row(topic);
    if (r.y < HELP_TOP)
        g_helpScroll -= HELP_TOP - r.y;
    if (r.y + r.h > 240 - 2)
        g_helpScroll += r.y + r.h - (240 - 2);
    help_scroll_clamp();
}

static void update_help(App *a, const Input *in)
{
    static bool dragging;
    static int dragY;
    static float dragFrom;
    const u32 d = in->down;
    const int n = help_count();
    if (d & KEY_DUP && a->helpTopic > 0)
        a->helpTopic--;
    if (d & KEY_DDOWN && a->helpTopic < n - 1)
        a->helpTopic++;
    if (d & (KEY_DUP | KEY_DDOWN))
        help_scroll_to(a->helpTopic);
    /* a finger dragged over the list scrolls it */
    if (in->touching && !dragging) {
        dragging = true;
        dragY = in->touch_y;
        dragFrom = g_helpScroll;
    } else if (in->touching) {
        g_helpScroll = dragFrom - (in->touch_y - dragY);
    } else {
        dragging = false;
    }
    help_scroll_clamp();
    for (int i = 0; i < n; i++) {
        const Rect r = help_row(i);
        if (r.y >= HELP_TOP - r.h / 2 && hit(r, in))
            a->helpTopic = i;
    }
    if ((d & (KEY_B | KEY_SELECT)) || hit(BACK_BTN, in))
        go(a, a->back, a->backFocus);
    if (d & KEY_Y)
        open_guide(a, SCR_HELP);
}

/* ------------------------------------------------------------------ language list */


static void update_lang(App *a, const Input *in)
{
    const u32 d = in->down;
    const bool first = a->langFirst;
    int f = a->focus;
    if ((d & KEY_DUP) && f >= LANG_COLS)
        f -= LANG_COLS;
    if ((d & KEY_DDOWN) && f + LANG_COLS < LANG_COUNT)
        f += LANG_COLS;
    if ((d & KEY_DLEFT) && f % LANG_COLS)
        f--;
    if ((d & KEY_DRIGHT) && f % LANG_COLS < LANG_COLS - 1 && f + 1 < LANG_COUNT)
        f++;
    if (f / LANG_COLS < g_langFirst)
        g_langFirst = f / LANG_COLS;
    if (f / LANG_COLS > g_langFirst + LANG_ROWS_SHOWN - 1)
        g_langFirst = f / LANG_COLS - (LANG_ROWS_SHOWN - 1);
    for (int i = g_langFirst * LANG_COLS; i < LANG_COUNT && i < (g_langFirst + LANG_ROWS_SHOWN) * LANG_COLS; i++)
        if (hit(lang_cell(i, g_langFirst, first), in))
            f = i;
    if (f != a->focus) { /* the screens switch at once, so the choice shows itself; saved on leaving */
        a->focus = f;
        a->cfg.lang = (Lang)f;
        i18n_set_lang(a->cfg.lang);
    }
    if (first) {
        if ((d & KEY_A) || hit(LANG_GO, in)) {
            a->cfg.langSet = true;
            config_set("lang", LANGS[a->cfg.lang].code);
            apply_language(a);
            go(a, SCR_GUIDE, 0);
        }
        return;
    }
    if ((d & (KEY_A | KEY_B)) || hit(SET_BACK, in)) {
        if (a->cfg.lang != g_langSaved)
            config_set("lang", LANGS[a->cfg.lang].code);
        apply_language(a);
        go(a, a->langBack, a->langBackFocus);
    }
}

/* ------------------------------------------------------------------ guide (first run) */

#define GUIDE_PAGES 4
static const Rect GD_SKIP = {12, 198, 110, 30};
static const Rect GD_NEXT = {130, 198, 178, 30};

static void open_guide(App *a, Screen after)
{
    a->afterGuide = after;
    a->guidePage = 0;
    go(a, SCR_GUIDE, 0);
}

static void guide_done(App *a)
{
    if (!a->cfg.guideSeen) {
        a->cfg.guideSeen = true;
        config_set("guide", "done");
        tell_system_stop(a); /* held back until the language was chosen */
    }
    go(a, a->afterGuide, 0);
}

static void update_guide(App *a, const Input *in)
{
    const u32 d = in->down;
    if ((d & (KEY_A | KEY_DRIGHT)) || hit(GD_NEXT, in)) {
        if (a->guidePage + 1 < GUIDE_PAGES)
            a->guidePage++;
        else if (!(d & KEY_DRIGHT))
            guide_done(a);
    }
    if ((d & KEY_DLEFT) && a->guidePage > 0)
        a->guidePage--;
    for (int i = 0; i < GUIDE_PAGES; i++)
        if (hit((Rect){12, 26 + i * 42.0f, 296, 36}, in))
            a->guidePage = i;
    if ((d & KEY_B) || hit(GD_SKIP, in))
        guide_done(a);
    if (d & KEY_X)
        next_language(a);
}

static void update_settings(App *a, const Input *in)
{
    const u32 d = in->down;
    if (d & KEY_DUP && a->focus > 0)
        a->focus--;
    if (d & KEY_DDOWN && a->focus < GRP_COUNT - 1)
        a->focus++;
    int open = (d & KEY_A) ? a->focus : -1;
    for (int i = 0; i < GRP_COUNT; i++)
        if (hit(grp_card(i), in))
            open = a->focus = i;
    if (open >= 0)
        a->setFromHome = false;
    if (open == GRP_LANG)
        open_languages(a, SCR_SETTINGS, GRP_LANG);
    else if (open == GRP_LEDS)
        open_led(a);
    else if (open >= 0) {
        a->setGroup = open;
        go(a, SCR_SETGROUP, 0);
    }
    if ((d & KEY_B) || hit(SET_BACK, in))
        go(a, SCR_PANEL, 3);
}

static void update_setgroup(App *a, const Input *in)
{
    const u32 d = in->down;
    const int n = GROUP_N[a->setGroup];
    if (d & KEY_DUP && a->focus > 0)
        a->focus--;
    if (d & KEY_DDOWN && a->focus < n - 1)
        a->focus++;
    const int row = GROUP_ROWS[a->setGroup][a->focus];
    const int dir = (d & KEY_DRIGHT) ? 1 : (d & KEY_DLEFT) ? -1 : 0;
    Seg g;
    if (dir && row_seg(a, row, &g)) {
        const int o = g.sel + dir;
        if (o >= 0 && o < g.n)
            choose(a, row, o);
    } else if (dir && row == ROW_BOTTOM_FPS)
        step_bottom_fps(a, dir, false);
    else if (dir && row == ROW_REPLAY_LEN)
        step_replay_len(a, dir, false);
    else if (dir) {
        const bool on = dir > 0;
        if (row == ROW_SOUND && on != a->cfg.audio)
            apply_setting(a, "audio", on ? "on" : "off");
        else if (row == ROW_INPUTS && on != a->cfg.inputs)
            apply_setting(a, "inputs", on ? "on" : "off");
        else if (row == ROW_MP4_INPUTS)
            set_mp4_inputs(a, on);
        else if (row == ROW_AUTOSTART)
            set_autostart(a, on);
        else if (row == ROW_LID && on != a->cfg.lidWork)
            apply_setting(a, "lid_work", on ? "on" : "off");
        else if (row == ROW_STATS)
            set_stats(a, on);
        else if (row == ROW_REPLAY && on != a->cfg.replay)
            toggle_replay(a);
        else if (row == ROW_SHOTS && on != a->cfg.shots)
            toggle_shots(a);
        else if (row == ROW_GAL_DAYS && on != a->cfg.galDays)
            apply_setting(a, "gallery_days", on ? "on" : "off");
        else if (row == ROW_REC_FROM_REPLAY && on != a->cfg.recFromReplay)
            apply_setting(a, "rec_from_replay", on ? "on" : "off");
    }
    if (d & KEY_A)
        settings_activate(a, row);
    const int top = group_top(n, a->focus), shown = n < GROUP_VIEW ? n : GROUP_VIEW;
    for (int i = top; i < top + shown && in->tapped; i++) {
        const int r = GROUP_ROWS[a->setGroup][i];
        const Rect rr = set_row_n(i - top, shown);
        if (row_seg(a, r, &g)) {
            Rect opt[5] = {{0}};
            seg_layout(rr, g.labels, g.n, opt);
            for (int k = 0; k < g.n; k++)
                if (hit(opt[k], in)) {
                    a->focus = i;
                    choose(a, r, k);
                }
        } else if ((r == ROW_BOTTOM_FPS || r == ROW_REPLAY_LEN) && hit(rr, in)) { /* ◀ on the left of the value, ▶ on the right */
            a->focus = i;
            const float vx = rr.x + rr.w - 40; /* the middle of the value */
            const int dir = in->tap_x >= rr.x + rr.w - 90 && in->tap_x < vx ? -1 : 1;
            if (r == ROW_BOTTOM_FPS)
                step_bottom_fps(a, dir, in->tap_x < rr.x + rr.w - 90);
            else
                step_replay_len(a, dir, in->tap_x < rr.x + rr.w - 90);
        } else if (hit(rr, in)) {
            a->focus = i;
            settings_activate(a, r);
        }
    }
    if (hit(SET_MODE, in)) { /* the page's switch: the recorder, or Replay (it has a row too) */
        if (a->setGroup == GRP_RECORDING && !(a->st.running && a->st.state == REC_STATE_RECORDING))
            panel_activate(a, 0);
    }
    if ((d & KEY_B) || hit(SET_BACK, in)) {
        if (a->setFromHome) /* back to the card whose gear opened it */
            go(a, SCR_PANEL, a->setGroup == GRP_REPLAY ? FOCUS_REPLAY_GEAR : a->setGroup == GRP_SHOTS ? FOCUS_SHOT_GEAR : FOCUS_REC_GEAR);
        else
            go(a, SCR_SETTINGS, a->setGroup);
    }
}

/* The hotkey screen's three hotkeys (HK_STEP_*): recording, replay, screenshot (2.1). They rank
   in that order: one may not hold a higher one's buttons (hk_step_problem); a lower one in the way
   of a new higher one moves aside to its next default (hotkey_next). */
static const char *const HK_CFG_KEY[HK_STEPS] = {"hotkey", "replay_hotkey", "screenshot_hotkey"};

/* each hotkey's look: its colour, background, icon, chip style, title */
static const struct {
    u32 color, bg, soft;
    Icon icon;
    BtnStyle btn;
    Str title;
} HK_LOOK[HK_STEPS] = {
    {COL_REC, COL_REC_BG, COL_ERR, ICON_REC, BTN_REC, S_HK_REC_TITLE},
    {COL_REPLAY, COL_REPLAY_BG, COL_REPLAY_SOFT, ICON_REPLAY, BTN_REPLAY, S_HK_CLIP_TITLE},
    {COL_SHOT, COL_SHOT_BG, COL_SHOT_SOFT, ICON_CAMERA, BTN_SHOT, S_HK_SHOT_TITLE},
};

static u32 hk_of(const App *a, int step)
{
    return hk_mask(step == HK_STEP_REC ? a->cfg.hotkey : step == HK_STEP_REPLAY ? a->cfg.replayHotkey : a->cfg.shotHotkey);
}

static HkProblem hk_step_problem(const App *a, u32 m)
{
    const u32 higher[2] = {hk_of(a, HK_STEP_REC), hk_of(a, HK_STEP_REPLAY)};
    return hk_check_all(m, higher, a->hkStep < 2 ? a->hkStep : 2);
}

/* the default a hotkey goes back to (Reset), clear of the others */
static u32 hk_step_default(const App *a, int step)
{
    if (step == HK_STEP_REC)
        return hk_mask(HK_DEFAULT);
    if (step == HK_STEP_REPLAY)
        return hk_replay_default(hk_of(a, HK_STEP_REC), hk_of(a, HK_STEP_SHOT));
    return hk_shot_default(hk_of(a, HK_STEP_REC), hk_of(a, HK_STEP_REPLAY));
}

static void hotkey_set(App *a, u32 m, bool tell)
{
    static const Str SAVED[HK_STEPS] = {S_HK_SAVED, S_HK_SAVED2, S_HK_SAVED3};
    char cfg[48], label[64], msg[160];
    hk_text(m, cfg, sizeof(cfg));
    hk_label(m, label, sizeof(label));
    apply_setting(a, HK_CFG_KEY[a->hkStep], cfg);
    if (tell) {
        snprintf(msg, sizeof(msg), T(SAVED[a->hkStep]), label);
        say(a, msg);
    }
}

/* The hotkey is saved or kept: back to its row. Each hotkey is set on its own page (Recorder,
   Replay, Screenshots); a lower one that now shares its buttons with a higher one moves to its
   next default, as the second step did before. */
static void hotkey_next(App *a)
{
    const int step = a->hkStep;
    if (hk_overlap(hk_of(a, HK_STEP_REPLAY), hk_of(a, HK_STEP_REC))) {
        a->hkStep = HK_STEP_REPLAY;
        hotkey_set(a, hk_step_default(a, HK_STEP_REPLAY), true);
    }
    if (hk_overlap(hk_of(a, HK_STEP_SHOT), hk_of(a, HK_STEP_REC)) || hk_overlap(hk_of(a, HK_STEP_SHOT), hk_of(a, HK_STEP_REPLAY))) {
        a->hkStep = HK_STEP_SHOT;
        hotkey_set(a, hk_step_default(a, HK_STEP_SHOT), true);
    }
    a->hkStep = step;
    a->hkCapture = a->hkReview = false;
    a->hkHeld = a->hkCand = 0;
    a->hkWaitRelease = true; /* the buttons of the combination are still down: not the D-pad's */
}

static void hotkey_leave(App *a)
{
    if (g_hkFrom == HK_STEP_SHOT)
        open_group_at(a, GRP_SHOTS, ROW_SHOT_HOTKEY);
    else if (g_hkFrom == HK_STEP_REPLAY)
        open_group_at(a, GRP_REPLAY, ROW_REPLAY_HOTKEY);
    else
        open_group_at(a, GRP_RECORDING, ROW_HOTKEY);
}

static Rect hk_row(int k) { return (Rect){12, 26 + k * 30.0f, 296, 27}; }

static void hotkey_listen(App *a, int step)
{
    a->hkStep = step;
    a->hkCapture = true;
    a->hkReview = false;
    a->hkHeld = a->hkCand = 0;
    a->hkWaitRelease = true; /* the A that started it is still down */
}

static void hotkey_save(App *a, u32 m)
{
    hotkey_set(a, m, true);
    hotkey_next(a);
}

/* Capture: the held buttons are the candidate; 1 s steady with 2-3 buttons sets it. Every button
   can be part of a hotkey, so until they are released nothing else reacts; START cancels (it
   cannot be in a hotkey). Review: A saves, B captures again. The touch buttons always work. */
static void update_hotkey(App *a, const Input *in)
{
#ifdef UI_TOUR
    if (g_tourFreeze)
        return;
#endif
    const u32 held = in->held & hk_allowed(g_zlzr);
    for (int k = 0; k < HK_STEPS; k++)
        if (hit(hk_row(k), in) && (!a->hkCapture || k != a->hkStep)) {
            hotkey_listen(a, k);
            return;
        }
    if (!a->hkCapture) {   /* choosing: the D-pad, A listens, B back */
        const u32 d = in->down;
        if (a->hkWaitRelease) {
            if (!(in->held & hk_allowed(g_zlzr)))
                a->hkWaitRelease = false;
            return;
        }
        if ((d & KEY_DUP) && a->hkStep > 0)
            a->hkStep--;
        if ((d & KEY_DDOWN) && a->hkStep < HK_STEPS - 1)
            a->hkStep++;
        if ((d & KEY_A) || hit(HK_BTN[2], in)) {
            hotkey_listen(a, a->hkStep);
            return;
        }
        if ((d & KEY_B) || (d & KEY_START) || hit(HK_BTN[1], in)) {
            hotkey_leave(a);
            return;
        }
    } else if ((in->down & KEY_START) || hit(HK_BTN[1], in)) {   /* keep this one */
        hotkey_next(a);
        return;
    }
    if (g_zlzr && hit(HK_PRESET_Z, in)) { /* the preset of issue #37 */
        const int step = a->hkStep;
        a->hkStep = 0;
        hotkey_set(a, HK_ZL, false);
        a->hkStep = 1;
        hotkey_set(a, HK_ZR, false);
        a->hkStep = step;
        say(a, T(S_HK_ZLZR_SAVED));
        hotkey_next(a);
        return;
    }
    if (hit(HK_BTN[0], in)) {
        hotkey_save(a, hk_step_default(a, a->hkStep));
        return;
    }
    if (!a->hkCapture)
        return;
    if (hit(HK_BTN[2], in) && a->hkReview && hk_step_problem(a, a->hkCand) == HK_OK) {
        hotkey_save(a, a->hkCand);
        return;
    }
    if (a->hkWaitRelease) {
        if (!held)
            a->hkWaitRelease = false;
        return;
    }
    if (a->hkReview) {
        if ((in->down & KEY_A) && hk_step_problem(a, a->hkCand) == HK_OK)
            hotkey_save(a, a->hkCand);
        else if (in->down & KEY_B) {
            a->hkReview = false;
            a->hkCand = a->hkHeld = 0;
            a->hkWaitRelease = true;
        }
        return;
    }
    if (held != a->hkHeld) {
        a->hkHeld = held;
        a->hkSince = a->frame;
    }
    const int n = hk_count(held);
    if (n >= ((held & HK_ZLZR) ? 1 : 2) && n <= 3 && a->frame - a->hkSince >= 60) {
        a->hkCand = held;
        a->hkReview = true;
        a->hkWaitRelease = true;
    }
}

/* ------------------------------------------------------------------ SD card test */

static const Rect SDT_BTN[2] = {{12, 200, 144, 28}, {164, 200, 144, 28}};   /* Back, Start / Test again */
static const Rect SDT_FIX = {12, 160, 296, 30};   /* what the result suggests (sdtest_fix) */
static Str sdtest_fix(const App *a);
static SdTestResult g_sdt;

static void sdtest_hold(bool on)   /* the other readers of the card wait meanwhile */
{
    gal_hold(on);
    g_infoHold = on;
    prepare_hold(PREP_HOLD_SDTEST, on);
}

static void open_sdtest(App *a)
{
    memset(&g_sdt, 0, sizeof(g_sdt));
    go(a, SCR_SDTEST, 1);
}

static void update_sdtest(App *a, const Input *in)
{
    const u32 d = in->down;
    if (g_sdt.state == SDT_RUNNING) {
#ifdef UI_TOUR
        return;   /* the tour's pretend states stay as they are */
#endif
        g_sdt = sdtest_poll();
        if (g_sdt.state != SDT_RUNNING)
            sdtest_hold(false);
        return;   /* nothing else until the test is done (it writes to the card) */
    }
    const bool fixable = sdtest_fix(a) != S_COUNT;
    if (a->focus == 2 && !fixable)
        a->focus = 1;
    if (d & KEY_DLEFT && a->focus != 2)
        a->focus = 0;
    if (d & KEY_DRIGHT && a->focus != 2)
        a->focus = 1;
    if (d & KEY_DUP && fixable)
        a->focus = 2;
    if (d & KEY_DDOWN && a->focus == 2)
        a->focus = 1;
    int act = -1;
    if (d & KEY_A)
        act = a->focus;
    if (hit(SDT_BTN[0], in) || (d & KEY_B))
        act = 0;
    if (hit(SDT_BTN[1], in))
        act = 1;
    if (fixable && hit(SDT_FIX, in))
        act = 2;
    if (act == 2) { /* the suggested setting, then the row it is in */
        if (sdtest_fix(a) == S_SDT_FIX_BOTTOM) {
            apply_setting(a, "bottom_fps", "10");
            open_group_at(a, GRP_RECORDING, ROW_BOTTOM_FPS);
        } else {
            apply_setting(a, "fps", "20");
            open_group_at(a, GRP_RECORDING, ROW_FPS);
        }
        return;
    }
    if (act == 0)
        open_group_at(a, GRP_APP, ROW_SDTEST);
    else if (act == 1) {
        if (a->st.running && a->st.state == REC_STATE_RECORDING) {
            say(a, T(S_SDT_BUSY));
            return;
        }
        sdtest_hold(true);
        if (sdtest_start())
            g_sdt.state = SDT_RUNNING, g_sdt.permille = 0;
        else
            sdtest_hold(false);
    }
}

/* ------------------------------------------------------------------ updates (update.h) */

#define UPD_RELEASES_URL "https://github.com/BolgarMaxym97/3ds-recorder/releases"
static const Rect UPD_BTN[2] = {{12, 200, 144, 28}, {164, 200, 144, 28}};   /* Later, the main action */
enum { UF_AUTO, UF_LATER, UF_MAIN };   /* the focus on the update screen */
typedef enum { UB_NONE, UB_UPDATE, UB_CHECK, UB_CANCEL, UB_RESTART, UB_CLOSE } UpdButton;

/* a newer version to offer: the dot on the panel's Settings, the App group and its row */
static bool update_shown(void)
{
    const UpdPhase p = update_phase();
    return p == UPD_AVAILABLE || p == UPD_FAILED || p == UPD_DOWNLOADING || p == UPD_INSTALLING;
}

/* why the update cannot start now; S_COUNT when it can */
static Str update_block(const App *a)
{
    if (a->st.running && a->st.state == REC_STATE_RECORDING)
        return S_UPD_BLOCK_REC;   /* the new app restarts the recorder */
    if (lid_battery_low())
        return S_UPD_BLOCK_BATTERY;
    return S_COUNT;
}

static UpdButton update_main_button(void)
{
    switch (update_phase()) {
    case UPD_AVAILABLE:
    case UPD_FAILED: return UB_UPDATE;
    case UPD_DOWNLOADING: return UB_CANCEL;
    case UPD_INSTALLING: return UB_NONE;
    case UPD_DONE: return envIsHomebrew() ? UB_CLOSE : UB_RESTART;
    default: return update_check() == UPD_CHK_RUNNING ? UB_NONE : UB_CHECK;
    }
}

static bool update_later_shown(void) { return update_phase() == UPD_AVAILABLE || update_phase() == UPD_FAILED; }

static void update_auto(App *a, bool on)
{
    if (on == a->cfg.updates)
        return;
    apply_setting(a, "updates", on ? "on" : "off");
    update_set_enabled(on);
}

static void update_press(App *a, UpdButton b)
{
    switch (b) {
    case UB_UPDATE: {
        const Str why = update_block(a);
        if (why != S_COUNT) {
            say(a, T(why));
            return;
        }
        update_begin();
        break;
    }
    case UB_CHECK: update_check_now(); break;
    case UB_CANCEL: update_cancel(); break;
    case UB_RESTART:   /* into the new version: libctru starts this title again when the app ends */
        app_log("update: restart into %s", update_info()->version);
        aptSetChainloaderToSelf();
        a->quit = true;
        break;
    case UB_CLOSE: a->quit = true; break;
    default: break;
    }
}

static void update_update(App *a, const Input *in)
{
    const u32 d = in->down;
    const UpdButton main = update_main_button();
    const bool later = update_later_shown();
    if (d & KEY_DUP)
        a->focus = UF_AUTO;
    if (d & KEY_DDOWN && a->focus == UF_AUTO)
        a->focus = UF_MAIN;
    if (d & KEY_DLEFT && a->focus == UF_MAIN && later)
        a->focus = UF_LATER;
    if (d & KEY_DRIGHT && a->focus == UF_LATER)
        a->focus = UF_MAIN;
    if (a->focus == UF_LATER && !later)
        a->focus = UF_MAIN;
    bool back = (d & KEY_B) || hit(SET_BACK, in);
    if ((d & KEY_A) && a->focus == UF_AUTO)
        update_auto(a, !a->cfg.updates);
    else if ((d & KEY_A) && a->focus == UF_LATER)
        back = true;
    else if ((d & KEY_A) && a->focus == UF_MAIN)
        update_press(a, main);
    if (hit(set_row(0), in)) {
        a->focus = UF_AUTO;
        update_auto(a, !a->cfg.updates);
    }
    if (later && hit(UPD_BTN[0], in))
        back = true;
    if (main != UB_NONE && hit(UPD_BTN[1], in)) {
        a->focus = UF_MAIN;
        update_press(a, main);
    }
    if (back && !update_busy())   /* the download is shown to its end (Cancel stops it) */
        open_group_at(a, GRP_APP, ROW_UPDATES);
}

static void update_uninstall(App *a, const Input *in)
{
    const u32 d = in->down;
    if (d & KEY_DUP)
        a->focus = 0;
    if (d & KEY_DDOWN && a->focus == 0)
        a->focus = 1;
    if (d & KEY_DLEFT && a->focus == 2)
        a->focus = 1;
    if (d & KEY_DRIGHT && a->focus == 1)
        a->focus = 2;
    int act = -1;
    if (d & KEY_A)
        act = a->focus;
    if (hit(UN_CHECK, in))
        act = 0;
    if (hit(UN_BTN[0], in))
        act = 1;
    if (hit(UN_BTN[1], in))
        act = 2;
    if (d & KEY_B)
        act = 1;
    if (act == 0) {
        a->focus = 0;
        a->deleteRecordings = !a->deleteRecordings;
    } else if (act == 1)
        open_group_at(a, GRP_APP, ROW_UNINSTALL);
    else if (act == 2) {
        a->pending = ACT_UNINSTALL;
        a->busy = T(S_UN_WORKING);
    }
}

/* ------------------------------------------------------------------ gallery */

#define GAL_ROWS 5
static const Rect DEL_BTN[2] = {{30, 150, 124, 30}, {166, 150, 124, 30}}; /* cancel, delete */

static C3D_Tex g_galTex[2];                 /* the selected recording: top, bottom */
static C3D_Tex g_thumbTex[GAL_ROWS];
static const u16 *g_thumbSrc[GAL_ROWS];     /* which thumbnail each row's texture holds */
static bool g_galTexOk;

static void open_player(App *a, const GalItem *it);
static void open_shot(App *a);
static void open_phone_shot(App *a, const GalItem *it);
static void open_phone(App *a, const char *name);

static void open_gallery(App *a, const char *select)
{
    a->galDeleting = false; /* a deletion left running when the gallery closed has ended with it */
    g_galTexOk = C3D_TexInit(&g_galTex[0], GAL_TEX_W, GAL_TEX_H, GPU_RGB565) &&
                 C3D_TexInit(&g_galTex[1], GAL_TEX_W, GAL_TEX_H, GPU_RGB565);
    for (int i = 0; i < GAL_ROWS && g_galTexOk; i++) {
        g_galTexOk = C3D_TexInit(&g_thumbTex[i], GAL_THUMB_W, GAL_THUMB_H, GPU_RGB565);
        g_thumbSrc[i] = NULL;
    }
    for (int i = 0; i < 2; i++)
        C3D_TexSetFilter(&g_galTex[i], GPU_LINEAR, GPU_LINEAR);
    a->galSel = a->galTop = 0;
    a->galVersion = a->galPreviewVersion = 0;
    a->galConfirm = false;
    snprintf(a->galOpen, sizeof(a->galOpen), "%s", select ? select : "");
    a->galAutoPlay = false;
    a->galClipsDone = prepare_clips_done();
    a->galShotsSeen = a->st.shots;
    gal_start();
    go(a, SCR_GALLERY, 0);
}

static void close_gallery(App *a)
{
    gal_stop();
    for (int i = 0; i < 2; i++)
        C3D_TexDelete(&g_galTex[i]);
    for (int i = 0; i < GAL_ROWS; i++)
        C3D_TexDelete(&g_thumbTex[i]);
    g_galTexOk = false;
    refresh(a, true);
    go(a, SCR_PANEL, 1);
}

/* Returns true when the delete was confirmed. */
static bool update_gallery_confirm(App *a, const Input *in)
{
    const u32 d = in->down;
    if (d & (KEY_DLEFT | KEY_DRIGHT))
        a->galConfirmFocus ^= 1;
    bool del = (d & KEY_A) && a->galConfirmFocus == 1;
    bool cancel = (d & KEY_B) || ((d & KEY_A) && a->galConfirmFocus == 0) || hit(DEL_BTN[0], in);
    del = del || hit(DEL_BTN[1], in);
    if (del || cancel)
        a->galConfirm = false;
    return del;
}

/* The Gallery's filter (◀ ▶, or a tap on its chips): all, the recordings, the Replay clips, the
   screenshots (ours and Rosalina's, 2.1). The rows show the items it lets through; a->galSel stays an
   index into the whole list. Items not read yet count as recordings. */
enum { GF_ALL, GF_REC, GF_CLIPS, GF_SHOTS, GF_COUNT };
static int *g_vis, g_visCap;
static const Rect GAL_FILTER[GF_COUNT] = {{136, 11, 50, 20}, {188, 11, 39, 20}, {229, 11, 39, 20}, {270, 11, 39, 20}};

static bool gal_pass(const GalItem *it, int filter)
{
    if (filter == GF_ALL)
        return true;
    if (gal_is_shot(it))
        return filter == GF_SHOTS;
    const bool clip = it->info && it->clip;
    return filter == GF_CLIPS ? clip : filter == GF_REC && !clip;
}

/* The list's rows (2.1): the shown items under a heading for each day (gallery_days=on), or the
   items alone. a->galTop is the first row on the screen; a day whose heading has scrolled away
   keeps it pinned at the top. */
#define GAL_LIST_Y 36
#define GAL_HEAD_H 16
#define GAL_ITEM_H 40   /* a 36 px card and the gap under it */
static GalRow *g_rows;
static int g_rowsCap, g_nrows, *g_days;

typedef struct {
    int row;        /* into g_rows */
    bool heading;
    Rect r;
} GalSlot;
#define GAL_SLOTS 9

/* g_rows for the nv shown items (g_vis, under gal_lock) */
static int gal_rows(const App *a, const GalList *l, int nv)
{
    if (2 * nv > g_rowsCap) {
        GalRow *r = realloc(g_rows, (size_t)(2 * nv) * sizeof(GalRow));
        int *d = realloc(g_days, (size_t)nv * sizeof(int));
        if (r)
            g_rows = r;
        if (d)
            g_days = d;
        if (!r || !d)
            return g_nrows = 0;
        g_rowsCap = 2 * nv;
    }
    for (int i = 0; i < nv; i++)
        g_days[i] = shot_day(l->items[g_vis[i]].stamp);
    return g_nrows = gal_rows_build(g_days, nv, a->cfg.galDays, g_rows);
}

/* the row of shown item `pos` */
static int gal_row_of(int pos)
{
    for (int i = 0; i < g_nrows; i++)
        if (!g_rows[i].heading && g_rows[i].item == pos)
            return i;
    return 0;
}

/* What is on the screen from a->galTop down: headings and item cards. Returns how many. */
static int gal_slots(const App *a, GalSlot *out)
{
    int k = 0;
    float y = GAL_LIST_Y;
    const int top = a->galTop < g_nrows ? a->galTop : 0;
    if (top < g_nrows && !g_rows[top].heading && a->cfg.galDays) /* its day's heading, pinned */
        for (int h = top - 1; h >= 0; h--)
            if (g_rows[h].heading) {
                out[k++] = (GalSlot){h, true, {10, y, 300, GAL_HEAD_H}};
                y += GAL_HEAD_H;
                break;
            }
    for (int i = top; i < g_nrows && k < GAL_SLOTS; i++) {
        const bool head = g_rows[i].heading;
        /* a heading only with its first card under it */
        if (y + (head ? GAL_HEAD_H + GAL_ITEM_H - 4 : GAL_ITEM_H - 4) > SCREEN_H)
            break;
        out[k++] = (GalSlot){i, head, {10, y, 300, head ? GAL_HEAD_H : GAL_ITEM_H - 4}};
        y += head ? GAL_HEAD_H : GAL_ITEM_H;
    }
    return k;
}

/* a->galTop moved so shown item `pos` is on the screen (its heading too when it is the day's first) */
static void gal_scroll_to(App *a, int pos)
{
    const int r = gal_row_of(pos);
    if (r <= a->galTop || a->galTop >= g_nrows)
        a->galTop = r > 0 && g_rows[r - 1].heading ? r - 1 : r;
    GalSlot sl[GAL_SLOTS];
    for (int guard = 0; guard < g_nrows; guard++) {
        const int n = gal_slots(a, sl);
        bool seen = false;
        for (int i = 0; i < n && !seen; i++)
            seen = sl[i].row == r;
        if (seen)
            break;
        a->galTop++;
    }
}

/* today's yyyymmdd on the console's clock */
static int today_day(void)
{
    char st[16];
    shot_stamp_from_unix(osGetTime() / 1000u - 2208988800ull, st, sizeof(st)); /* 1900 -> 1970 */
    return shot_day(st);
}

/* a day's heading: Today, Yesterday, or its date; and how many */
static void day_heading(int day, int count, char *buf, size_t cap)
{
    if (!day) { /* an older Luma's name, the card gave no time */
        snprintf(buf, cap, "%s · %d", T(S_GAL_NO_DATE), count);
        return;
    }
    const long ago = shot_day_number(today_day()) - shot_day_number(day);
    char date[32];
    const char *name = ago == 0 ? T(S_GAL_TODAY) : ago == 1 ? T(S_GAL_YESTERDAY)
                                                  : i18n_date(day / 10000, day / 100 % 100, day % 100, ago > 300, date, sizeof(date));
    snprintf(buf, cap, "%s · %d", name, count);
}

/* fills g_vis with the indices the filter shows; returns how many (under gal_lock) */
static int gal_vis(const GalList *l, int filter)
{
    if (l->count > g_visCap) {
        int *v = realloc(g_vis, (size_t)l->count * sizeof(int));
        if (!v)
            return 0;
        g_vis = v;
        g_visCap = l->count;
    }
    int n = 0;
    for (int i = 0; i < l->count; i++)
        if (gal_pass(&l->items[i], filter))
            g_vis[n++] = i;
    return n;
}

static int gal_count(const GalList *l, int filter)
{
    int n = 0;
    for (int i = 0; i < l->count; i++)
        n += gal_pass(&l->items[i], filter);
    return n;
}

static int vis_pos(int nv, int sel)
{
    for (int i = 0; i < nv; i++)
        if (g_vis[i] == sel)
            return i;
    return 0;
}

static void update_gallery(App *a, const Input *in)
{
    bool ok;
    if (gal_take_deleted(&ok)) {
        a->galDeleting = false;
        say(a, T(ok ? S_DELETED : S_DEL_FAILED));
        refresh(a, true);
    }
    /* a replay clip became a recording: the list is read again, the selection stays on its recording */
    if ((prepare_clips_done() != a->galClipsDone || a->st.shots != a->galShotsSeen) && !a->galConfirm && !a->galDeleting) {
        a->galClipsDone = prepare_clips_done();
        a->galShotsSeen = a->st.shots;
        gal_lock();
        const GalList *old = gal_list();
        if (old->loaded && a->galSel < old->count)
            snprintf(a->galOpen, sizeof(a->galOpen), "%s", old->items[a->galSel].name);
        gal_unlock();
        gal_stop();
        for (int i = 0; i < GAL_ROWS; i++)
            g_thumbSrc[i] = NULL;
        a->galVersion = a->galPreviewVersion = 0;
        gal_start();
        refresh(a, true);
    }
    gal_lock();
    const GalList *l = gal_list();
    if (l->version != a->galVersion) {
        a->galVersion = l->version;
        for (int i = 0; l->loaded && a->galOpen[0] && i < l->count; i++)
            if (strcmp(l->items[i].name, a->galOpen) == 0)
                a->galSel = i;
        if (l->loaded)
            a->galOpen[0] = 0;
    }
    const int n = l->count;
    if (a->galSel >= n)
        a->galSel = n ? n - 1 : 0;
    const GalItem *it = n ? &l->items[a->galSel] : NULL;
    const u32 d = in->down;
    char del[32] = "", want[32] = "";
    if (a->galConfirm && it) {
        if (update_gallery_confirm(a, in))
            snprintf(del, sizeof(del), "%s", it->name);
    } else {
        a->galConfirm = false;
        int filter = a->galFilter;
        if (d & KEY_DLEFT)
            filter = (filter + GF_COUNT - 1) % GF_COUNT;
        if (d & KEY_DRIGHT)
            filter = (filter + 1) % GF_COUNT;
        for (int f = 0; f < GF_COUNT; f++)
            if (hit(GAL_FILTER[f], in))
                filter = f;
        int nv = gal_vis(l, filter);
        int pos = vis_pos(nv, a->galSel);
        if (filter != a->galFilter) { /* the selection stays where it is, if the filter shows it */
            a->galFilter = filter;
            a->galTop = 0;
        }
        gal_rows(a, l, nv);
        if (d & KEY_DUP)
            pos--;
        if (d & KEY_DDOWN)
            pos++;
        if (d & KEY_L)
            pos -= GAL_ROWS - 1;
        if (d & KEY_R)
            pos += GAL_ROWS - 1;
        bool play = (d & KEY_A) != 0;
        GalSlot sl[GAL_SLOTS];
        const int ns = gal_slots(a, sl);
        for (int i = 0; i < ns; i++)
            if (!sl[i].heading && hit(sl[i].r, in)) {
                const int p = g_rows[sl[i].row].item;
                play = play || g_vis[p] == a->galSel; /* a second tap opens it */
                pos = p;
            }
        pos = pos < 0 ? 0 : pos >= nv ? (nv ? nv - 1 : 0) : pos;
        a->galSel = nv ? g_vis[pos] : 0;
        it = nv ? &l->items[a->galSel] : NULL;
        if (it && it->info && a->galAutoPlay && !a->galOpen[0]) { /* Y on the panel: the last recording only */
            a->galAutoPlay = false;
            play = it->readable && !gal_is_shot(it);
        }
        if (play && it && it->info && it->readable) {
            GalItem copy = *it;
            gal_unlock();
            if (gal_is_shot(&copy))
                open_shot(a);
            else
                open_player(a, &copy);
            return;
        }
        if ((d & KEY_X) && it && !a->galDeleting) { /* one deletion at a time: it can take seconds */
            a->galConfirm = true;
            a->galConfirmFocus = 0;
        }
        if ((d & KEY_Y) && it && it->info && it->readable) {
            GalItem copy = *it;
            gal_unlock();
            if (gal_is_shot(&copy))
                open_phone_shot(a, &copy);
            else
                open_phone(a, copy.name);
            return;
        }
        if ((d & KEY_B) || hit(BACK_BTN, in)) {
            gal_unlock();
            close_gallery(a);
            return;
        }
    }
    const int nv = gal_vis(l, a->galFilter), pos = vis_pos(nv, a->galSel);
    gal_rows(a, l, nv);
    if (nv)
        gal_scroll_to(a, pos);
    if (n && nv && a->galSel < n)   /* (a filter that shows nothing: no preview of a hidden one) */
        snprintf(want, sizeof(want), "%s", l->items[a->galSel].name);
    gal_unlock();
    /* both take the gallery lock themselves */
    if (want[0])
        gal_want_preview(want);
    if (del[0]) {
        app_log("delete: %s", del);
        a->galDeleting = true;
        say(a, T(S_DELETING)); /* stopping its conversion first can take a few seconds */
        gal_delete(del);
    }
}

/* ------------------------------------------------------------------ player */

#define PL_SHOW_FRAMES (60 * 3)            /* controls stay up 3 s after the last input */
static const Rect PL_BAR = {16, 154, 288, 16};     /* the progress bar's touch area */
static const Rect PL_SOUND = {14, 182, 40, 28};
static const Rect PL_RW = {94, 180, 32, 32}, PL_PLAY = {141, 177, 38, 38}, PL_FF = {194, 180, 32, 32};
static C3D_Tex g_plTex[2];
static bool g_plTexOk;
static bool g_plInputs;   /* X in the player: the buttons pressed shown (kept for the session) */

/* The buttons pressed in the player (codec/source/inputs.c's corner panel, drawn with the UI's shapes):
   the panel in the top screen's bottom-left corner, a touch as a ring on the bottom screen. */
/* the overlay as the videos draw it (codec/source/inputs.c): a held button white with a dark
   letter, one not held outlined with a light one */
static void pl_button(float x, float y, float w, float h, bool held)
{
    if (held)
        ui_rrect(x, y, w, h, h / 2, COL_WHITE);
    else
        ui_frame(x, y, w, h, h / 2, 1.2f, COL_SOFT);
}

static void pl_letter(float cx, float cy, const char *l, bool held)
{
    ui_text_center(cx, cy - 4.2f, 6.5f, FONT_BOLD, held ? COL_BG : COL_SOFT, l);
}

static void draw_inputs_top(const InputState *st)
{
    const float x0 = 6, y0 = 240 - 6 - INPUT_PANEL_H;
    const unsigned k = st->keys;
    ui_rrect(x0, y0, INPUT_PANEL_W, INPUT_PANEL_H, 8, RGBA(0x0E, 0x10, 0x14, 0x9E));
    pl_button(x0 + 6, y0 + 3, 26, 8, k & R3D_KEY_L);
    pl_button(x0 + 84, y0 + 3, 26, 8, k & R3D_KEY_R);
    pl_letter(x0 + 19, y0 + 7, "L", k & R3D_KEY_L);
    pl_letter(x0 + 97, y0 + 7, "R", k & R3D_KEY_R);
    ui_frame(x0 + 11, y0 + 17, 16, 16, 8, 1.2f, COL_SOFT);   /* the stick */
    ui_circle(x0 + 19 + st->cx * 5.0f / 127, y0 + 25 - st->cy * 5.0f / 127, 3.2f,
              st->cx * st->cx + st->cy * st->cy > 24 * 24 ? COL_WHITE : COL_SOFT);
    const float dx = x0 + 19, dy = y0 + 47, u = 6;   /* the D-pad */
    ui_rrect(dx - u * 1.5f, dy - u / 2, u * 3, u, 1.5f, COL_SURFACE2);
    ui_rrect(dx - u / 2, dy - u * 1.5f, u, u * 3, 1.5f, COL_SURFACE2);
    if (k & R3D_KEY_UP)
        ui_rrect(dx - u / 2, dy - u * 1.5f, u, u, 1, COL_WHITE);
    if (k & R3D_KEY_DOWN)
        ui_rrect(dx - u / 2, dy + u / 2, u, u, 1, COL_WHITE);
    if (k & R3D_KEY_LEFT)
        ui_rrect(dx - u * 1.5f, dy - u / 2, u, u, 1, COL_WHITE);
    if (k & R3D_KEY_RIGHT)
        ui_rrect(dx + u / 2, dy - u / 2, u, u, 1, COL_WHITE);
    pl_button(x0 + 45, y0 + 46, 12, 4.4f, k & R3D_KEY_SELECT);
    pl_button(x0 + 59, y0 + 46, 12, 4.4f, k & R3D_KEY_START);
    const float ax = x0 + 97, ay = y0 + 31, d = 9, r = 4.5f;   /* X top, Y left, A right, B bottom */
    const struct { float x, y; unsigned key; const char *l; } abxy[4] = {
        {ax, ay - d, R3D_KEY_X, "X"}, {ax - d, ay, R3D_KEY_Y, "Y"}, {ax + d, ay, R3D_KEY_A, "A"}, {ax, ay + d, R3D_KEY_B, "B"}};
    for (int i = 0; i < 4; i++) {
        const bool held = (k & abxy[i].key) != 0;
        if (held)
            ui_circle(abxy[i].x, abxy[i].y, r, COL_WHITE);
        else
            ui_frame(abxy[i].x - r, abxy[i].y - r, 2 * r, 2 * r, r, 1.2f, COL_SOFT);
        pl_letter(abxy[i].x, abxy[i].y, abxy[i].l, held);
    }
}

static void draw_inputs_bottom(const InputState *st)
{
    if (st->tx == R3D_TOUCH_NONE)
        return;
    const float x = st->tx * 2 + 1.0f, y = st->ty + 0.5f;
    ui_frame(x - 8.5f, y - 8.5f, 17, 17, 8.5f, 3, RGBA(0x0E, 0x10, 0x14, 0x8C));
    ui_frame(x - 7, y - 7, 14, 14, 7, 2, COL_WHITE);
    ui_circle(x, y, 2, COL_WHITE);
}

/* ------------------------------------------------------------------ screenshot viewer (2.1) */

/* The selected screenshot at full size: the top screen on the top one, the bottom on the bottom,
   nothing drawn over them once the keys have faded (2 s). It shows the Gallery's preview (the same
   textures, gallery.c decodes both screens); ◀ ▶ or a tap on a side: the next screenshot of the list. */
#define SHOT_HINT_FRAMES 120

static void open_shot(App *a)
{
    a->shotHintUntil = a->frame + SHOT_HINT_FRAMES;
    go(a, SCR_SHOT, 0);
}

/* the next screenshot in the shown list, `dir` 1 or -1; false: none that way */
static bool shot_step(App *a, int dir)
{
    gal_lock();
    const GalList *l = gal_list();
    const int nv = gal_vis(l, a->galFilter);
    char want[32] = "";
    for (int p = vis_pos(nv, a->galSel) + dir; p >= 0 && p < nv && !want[0]; p += dir)
        if (gal_is_shot(&l->items[g_vis[p]]) && l->items[g_vis[p]].readable) {
            a->galSel = g_vis[p];
            snprintf(want, sizeof(want), "%s", l->items[a->galSel].name);
        }
    gal_unlock();
    if (want[0])
        gal_want_preview(want); /* (it takes the gallery's lock itself) */
    return want[0] != 0;
}

static void update_shot(App *a, const Input *in)
{
    const u32 d = in->down;
    if (d || in->tapped)
        a->shotHintUntil = a->frame + SHOT_HINT_FRAMES;
    int dir = (d & (KEY_DRIGHT | KEY_R)) ? 1 : (d & (KEY_DLEFT | KEY_L)) ? -1 : 0;
    if (in->tapped && in->tap_y < 200) /* a side of the bottom screen */
        dir = in->tap_x < 100 ? -1 : in->tap_x >= 220 ? 1 : 0;
    if (dir)
        shot_step(a, dir);
    gal_lock();
    const GalList *l = gal_list();
    GalItem it = {0};
    const bool have = l->loaded && a->galSel < l->count;
    if (have)
        it = l->items[a->galSel];
    gal_unlock();
    if ((d & KEY_B) || !have) {
        go(a, SCR_GALLERY, 0);
        return;
    }
    if (d & KEY_Y) {
        open_phone_shot(a, &it);
        a->phoneFromShot = true;
        return;
    }
    if ((d & KEY_X) && !a->galDeleting) { /* asked in the Gallery, on this one */
        go(a, SCR_GALLERY, 0);
        a->galConfirm = true;
        a->galConfirmFocus = 0;
    }
}

/* the keys, a slim bar at the foot of the bottom screen while they show */
static void shot_keys(App *a, int pos, int n)
{
    if (a->frame >= a->shotHintUntil)
        return;
    char buf[24];
    ui_rect(0, 214, BOTTOM_W, 26, RGBA(0x0A, 0x0C, 0x10, 0xD8));
    float x = 8;
    ui_icon(ICON_BACK, x + 5, 227, 9, COL_SOFT);
    ui_icon(ICON_NEXT, x + 17, 227, 9, COL_SOFT);
    snprintf(buf, sizeof(buf), "%d / %d", pos, n);
    x += 26 + ui_text(x + 26, 221, 8.5f, FONT_BOLD, COL_TEXT, buf) + 10;
    x += ui_key_hint(x, 220, "Y", T(S_PH_HINT)) + 8;
    x += ui_key_hint(x, 220, "X", T(S_DELETE)) + 8;
    ui_key_hint(x, 220, "B", T(S_BACK));
}

/* a screen the screenshot does not have: what it is instead */
static void shot_info_card(App *a, const GalItem *it, float cx, float w)
{
    char buf[96], size[24], scr[48];
    const float x = cx - w / 2;
    ui_card(x, 60, w, 96, 10, COL_SURFACE);
    ui_rrect(x + 12, 72, 26, 26, 7, it->kind == GAL_SHOT ? COL_SHOT_BG : COL_SURFACE2);
    ui_icon(ICON_CAMERA, x + 25, 85, 13, it->kind == GAL_SHOT ? COL_SHOT : COL_SOFT);
    format_name(buf, sizeof(buf), it->stamp);
    ui_text_fit(x + 46, 74, w - 56, 10.5f, FONT_BOLD, COL_TEXT, buf);
    ui_text_fit(x + 46, 89, w - 56, 8.5f, FONT_REG, COL_MUTED, T(it->kind == GAL_SHOT ? S_TILE_RECORDER : S_GAL_ROSALINA));
    format_size(size, sizeof(size), it->bytes);
    snprintf(buf, sizeof(buf), "%s · %s", shot_screens(it, scr, sizeof(scr)), size);
    ui_text_fit(x + 12, 112, w - 24, 9, FONT_REG, COL_SOFT, buf);
    (void)a;
}

static void draw_shot_screen(App *a, int screen)
{
    ui_rect(0, 0, screen ? BOTTOM_W : TOP_W, SCREEN_H, RGBA(0, 0, 0, 0xFF));
    gal_lock();
    const GalList *l = gal_list();
    const GalPreview *p = gal_preview();
    if (!l->loaded || a->galSel >= l->count) {
        gal_unlock();
        return;
    }
    const GalItem it = l->items[a->galSel];
    if (screen == 0 && g_galTexOk && p->version != a->galPreviewVersion) {
        a->galPreviewVersion = p->version;
        upload(&g_galTex[0], p->top, GAL_TEX_W * GAL_TEX_H * 2);
        upload(&g_galTex[1], p->bottom, GAL_TEX_W * GAL_TEX_H * 2);
    }
    const bool mine = g_galTexOk && strcmp(p->name, it.name) == 0;
    const bool hasTop = mine && p->ok && !it.bottomOnly, hasBottom = mine && p->hasBottom;
    const int nv = gal_vis(l, a->galFilter);
    int pos = 0, n = 0;
    for (int i = 0; i < nv; i++)
        if (gal_is_shot(&l->items[g_vis[i]])) {
            n++;
            if (g_vis[i] == a->galSel)
                pos = n;
        }
    gal_unlock();
    if (screen == 0) {
        if (hasTop)
            ui_tex(&g_galTex[0], 400, 240, 0, 0, 1);
        else if (!mine)
            ui_spinner(200, 120, 14, COL_FAINT);
        else
            shot_info_card(a, &it, 200, 300);
        return;
    }
    if (hasBottom)
        ui_tex(&g_galTex[1], 320, 240, 0, 0, 1);
    else if (mine) {
        shot_info_card(a, &it, 160, 280);
        a->shotHintUntil = a->frame + SHOT_HINT_FRAMES; /* nothing to cover: the keys stay */
    }
    shot_keys(a, pos, n);
}

static void open_player(App *a, const GalItem *it)
{
    gal_hold(true);
    g_infoHold = true;
    prepare_hold(PREP_HOLD_PLAYER, true); /* the player needs the CPU and the card */
    g_plTexOk = C3D_TexInit(&g_plTex[0], PLAYER_TEX_W, PLAYER_TEX_H, GPU_RGB565) &&
                C3D_TexInit(&g_plTex[1], PLAYER_TEX_W, PLAYER_TEX_H, GPU_RGB565);
    app_log("play: %s (%llu KB, %lu ms, info %d)", it->name, (unsigned long long)(it->bytes >> 10),
            (unsigned long)it->durationMs, it->info);
    if (!g_plTexOk || !player_start(it->name, it->info ? it->durationMs : 0)) {
        if (g_plTexOk) {
            C3D_TexDelete(&g_plTex[0]);
            C3D_TexDelete(&g_plTex[1]);
        }
        g_plTexOk = false;
        gal_hold(false);
        g_infoHold = false;
        prepare_hold(PREP_HOLD_PLAYER, false);
        say(a, T(S_PLAY_FAILED));
        return;
    }
    /* the file has sound and the DSP cannot play it: most often no DSP firmware dump (DSP1); said
       once a session (12 players without sound in the field logs, 2026-11-19) */
    static bool noDspSaid;
    if (player_file_audio() && !player_has_audio() && !noDspSaid) {
        noDspSaid = true;
        say(a, T(S_MSG_NO_DSP));
    }
    for (int i = 0; i < 2; i++)
        C3D_TexSetFilter(&g_plTex[i], GPU_LINEAR, GPU_LINEAR);
    a->playerShowUntil = a->frame + PL_SHOW_FRAMES;
    go(a, SCR_PLAYER, 0);
}

static void close_player(App *a)
{
    player_stop();
    C3D_TexDelete(&g_plTex[0]);
    C3D_TexDelete(&g_plTex[1]);
    g_plTexOk = false;
    gal_hold(false);
    g_infoHold = false;
    prepare_hold(PREP_HOLD_PLAYER, false);
    go(a, SCR_GALLERY, 0);
}

static void update_player(App *a, const Input *in)
{
    const u32 d = in->down;
    if (d || in->tapped)
        a->playerShowUntil = a->frame + PL_SHOW_FRAMES;
    const s64 t = player_time_ms();
    if ((d & KEY_A) || hit(PL_PLAY, in))
        player_toggle_pause();
    if ((d & KEY_DLEFT) || hit(PL_RW, in))
        player_seek(t - 10000);
    if ((d & KEY_DRIGHT) || hit(PL_FF, in))
        player_seek(t + 10000);
    if ((d & KEY_Y) || hit(PL_SOUND, in))
        player_set_mute(!player_muted());
    if (d & KEY_X && player_has_inputs())   /* the buttons pressed, over the video */
        g_plInputs = !g_plInputs;
    if (hit(PL_BAR, in) && player_duration_ms())
        player_seek((s64)(in->tap_x - PL_BAR.x) * player_duration_ms() / PL_BAR.w);
    if (d & KEY_B)
        close_player(a);
}

/* ------------------------------------------------------------------ to phone */

static const Rect PH_STOP = {100, 200, 120, 30};
static u8 g_qr[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
static bool g_qrOk;
static u64 g_prepSeenAt;   /* the preparation's progress at the first look, for the time left */
static int g_prepSeen;

static void phone_start(App *a)
{
    const char *shot[2] = {a->phoneShot[0], a->phoneShot[1]};
    const ServerState st = server_start(a->phoneName, a->phoneShot[0][0] ? shot : NULL, LANGS[a->cfg.lang].code, APP_VERSION, a->new3ds);
    g_qrOk = false;
    ServerStats ss;
    server_stats(&ss);
    static const char *const states[] = {"off", "no Wi-Fi", "failed", "running"};
    app_log("download: %s, server %s %s, prepare %d", a->phoneName, (unsigned)st < 4 ? states[st] : "?",
            ss.address,   /* not ss.url: its key stays out of app.log (it goes to the statistics) */
            (int)prepare_state(a->phoneName, NULL));
    if (st == SRV_RUNNING) {
        u8 tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
        g_qrOk = qrcodegen_encodeText(ss.url, tmp, g_qr, qrcodegen_Ecc_MEDIUM, 1, 6, qrcodegen_Mask_AUTO, true);
    }
}

/* From the gallery: offer this recording (the gallery stays open underneath). */
static void open_phone(App *a, const char *name)
{
    a->phoneShot[0][0] = a->phoneShot[1][0] = 0;
    snprintf(a->phoneName, sizeof(a->phoneName), "%.31s", name);
    prepare_first(name); /* the MP4 for the phone: this recording next */
    g_prepSeen = -1;
    gal_hold(true); /* the SD card is the server's meanwhile */
    go(a, SCR_PHONE, 0);
    phone_start(a);
}

/* From the gallery or the viewer: a screenshot (its files: Rosalina's two, ours one). */
static void open_phone_shot(App *a, const GalItem *it)
{
    snprintf(a->phoneName, sizeof(a->phoneName), "%.31s", it->name);
    for (int sc = 0; sc < 2; sc++)
        if (!((sc == 0 || it->kind != GAL_SHOT) && gal_shot_path(it, sc, a->phoneShot[sc], sizeof(a->phoneShot[sc]))))
            a->phoneShot[sc][0] = 0;
    if (!a->phoneShot[0][0]) { /* Rosalina's bottom screen alone */
        snprintf(a->phoneShot[0], sizeof(a->phoneShot[0]), "%s", a->phoneShot[1]);
        a->phoneShot[1][0] = 0;
    }
    a->phoneFromShot = false;
    gal_hold(true);
    go(a, SCR_PHONE, 0);
    phone_start(a);
}

static void close_phone(App *a)
{
    prepare_hold(PREP_HOLD_SEND, false);
    server_stop();
    gal_hold(false);
    go(a, a->phoneFromShot ? SCR_SHOT : SCR_GALLERY, 0);
    a->phoneFromShot = false;
    if (a->screen == SCR_SHOT)
        a->shotHintUntil = a->frame + SHOT_HINT_FRAMES;
}

/* With the lid closed the Wi-Fi may have gone and come back: the server's socket can be dead
   while it still says "running" (the phone waited in vain, O3DS 2026-11-28). The key stays, so the
   page on the phone goes on by itself. */
void app_lid_opened(App *a)
{
    if (a->screen != SCR_PHONE)
        return;
    app_log("download: the lid opened, the server starts again");
    server_stop();
    phone_start(a);
}

static void update_phone(App *a, const Input *in)
{
    ServerStats ss;
    server_stats(&ss);
    /* while the MP4 goes to the phone, other recordings wait: the Wi-Fi needs the CPU */
    const bool sending = ss.connections > 0 && prepare_state(a->phoneName, NULL) == PS_READY;
    prepare_hold(PREP_HOLD_SEND, sending);
    /* not running (no Wi-Fi yet after the lid, a failed start): tried again every 3 s, and on A */
    static u32 retryAt;
    if (ss.state == SRV_RUNNING)
        retryAt = 0;
    else if (!retryAt)
        retryAt = a->frame + 300;
    if (ss.state != SRV_RUNNING && ((in->down & KEY_A) || a->frame >= retryAt)) {
        retryAt = a->frame + 300;
        server_stop();
        phone_start(a);
    }
    if ((in->down & KEY_B) || hit(BACK_BTN, in) || (ss.state == SRV_RUNNING && hit(PH_STOP, in)))
        close_phone(a);
}

/* The hotkeys hold SELECT (R + SELECT, X + SELECT, Y + SELECT by default): pressed while this app is
   open they reach it too. While SELECT is held the other buttons do nothing here, and SELECT itself
   acts when it is let go without another button in between (the hotkey screen gets every button). */
static Input chord_filter(const App *a, const Input *in)
{
    static bool chord;
    Input f = *in;
    if (a->screen == SCR_HOTKEY)
        return f;
    const u32 others = in->down & ~(u32)KEY_SELECT & (KEY_A | KEY_B | KEY_X | KEY_Y | KEY_L | KEY_R | KEY_ZL | KEY_ZR |
                                                       KEY_START | KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT);
    static bool wasHeld;
    const bool held = in->held & KEY_SELECT;
    if (held && !wasHeld)
        chord = false;
    if (held && (others || (in->held & ~(u32)KEY_SELECT & (KEY_A | KEY_B | KEY_X | KEY_Y | KEY_L | KEY_R | KEY_ZL | KEY_ZR))))
        chord = true;
    f.down &= ~(u32)KEY_SELECT;
    if (held)
        f.down &= ~others;
    else if (wasHeld && !chord)
        f.down |= KEY_SELECT; /* SELECT alone, on release */
    wasHeld = held;
    return f;
}

void app_update(App *a, const Input *raw)
{
    const Input filtered = chord_filter(a, raw);
    const Input *in = &filtered;
    a->frame++;
    toast_tick(a);
    if (a->pending) { /* the worker runs; screens keep drawing with the spinner */
        run_pending(a);
        return;
    }
    if (a->frame % 20 == 0)
        refresh(a, a->frame % 120 == 0);
    switch (a->screen) {
    case SCR_PANEL: update_panel(a, in); break;
    case SCR_FIRSTRUN: update_firstrun(a, in); break;
    case SCR_HELP: update_help(a, in); break;
    case SCR_GUIDE: update_guide(a, in); break;
    case SCR_LANG: update_lang(a, in); break;
    case SCR_SETTINGS: update_settings(a, in); break;
    case SCR_SETGROUP: update_setgroup(a, in); break;
    case SCR_HOTKEY: update_hotkey(a, in); break;
    case SCR_GALLERY: update_gallery(a, in); break;
    case SCR_PLAYER: update_player(a, in); break;
    case SCR_SHOT: update_shot(a, in); break;
    case SCR_PHONE: update_phone(a, in); break;
    case SCR_UNINSTALL: update_uninstall(a, in); break;
    case SCR_SDTEST: update_sdtest(a, in); break;
    case SCR_LED: update_led(a, in); break;
    case SCR_UPDATE: update_update(a, in); break;
    case SCR_UNINSTALLED:
        if ((in->down & (KEY_A | KEY_B | KEY_START)) || in->tapped)
            a->quit = true;
        break;
    }
    /* LED Studio's changes: a moment after the last one, or once it is left */
    if (a->ledDirtyFrame && (a->screen != SCR_LED || a->quit || a->frame - a->ledDirtyFrame >= LED_SAVE_FRAMES))
        led_flush(a);
}

/* ------------------------------------------------------------------ drawing helpers */

static void stat_card(float x, float y, float w, const char *label, const char *value, const char *sub)
{
    ui_card(x, y, w, 50, 8, COL_SURFACE);
    ui_text(x + 8, y + 6, 9, FONT_REG, COL_MUTED, label);
    ui_text(x + 8, y + 17, 13, FONT_BOLD, COL_TEXT, value);
    if (sub)
        ui_text(x + 8, y + 34, 9, FONT_REG, COL_MUTED, sub);
}

static void button(Rect r, const char *label, int style, bool focused) /* 0 secondary, 1 primary, 2 danger, 3 disabled */
{
    const u32 bg = style == 1 ? COL_TEXT : style == 2 ? COL_DANGER : COL_SURFACE;
    const u32 fg = style == 1 || style == 2 ? COL_BG : style == 3 ? COL_FAINT : COL_TEXT;
    ui_rrect(r.x, r.y, r.w, r.h, 7, bg);
    ui_text_center(r.x + r.w / 2, r.y + r.h / 2 - 7, 10, FONT_BOLD, fg, label);
    if (focused)
        focus_ring(r, 7);
}

static void check_row(float y, bool ok, bool bad, const char *label, const char *value)
{
    /* done: green; to fix: amber, framed; on its way (will be installed): neutral */
    ui_card(14, y, 372, 26, 7, bad ? COL_WARN_BG : ok ? COL_OK_BG : COL_SURFACE);
    if (bad)
        ui_frame(14, y, 372, 26, 7, 1.2f, COL_WARN_FILL);
    ui_icon(ok ? ICON_CHECK : bad ? ICON_WARN : ICON_INFO, 28, y + 13, 13, ok ? COL_OK : bad ? COL_WARN_FILL : COL_INFO);
    ui_text(42, y + 6, 10, FONT_REG, COL_TEXT, label);
    ui_text_right(378, y + 7, 9, FONT_BOLD, bad ? COL_WARN : ok ? COL_OK : COL_MUTED, value);
}

static void navbar(const char *title)
{
    ui_rrect(BACK_BTN.x, BACK_BTN.y, BACK_BTN.w, BACK_BTN.h, 6, COL_SURFACE);
    ui_icon(ICON_BACK, BACK_BTN.x + 11, BACK_BTN.y + 11, 13, COL_TEXT);
    ui_text(42, 13, 11, FONT_BOLD, COL_TEXT, title);
}

static void format_gb(char *buf, size_t cap, u32 mb)
{
    if (mb >= 1024)
        snprintf(buf, cap, "%lu%c%lu %s", (unsigned long)(mb / 1024), i18n_decimal(), (unsigned long)(mb % 1024 * 10 / 1024), T(S_GB));
    else
        snprintf(buf, cap, "%lu %s", (unsigned long)mb, T(S_MB));
}

/* yyyymmdd_hhmmss -> "Nov 3, 2026 · 17:26" / "03.11.2026 · 17:26" (i18n_date) */
static void format_name(char *buf, size_t cap, const char *name)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    char date[24];
    if (strncmp(name, "00000000_", 9) == 0) /* an older Luma screenshot the card gave no time for */
        snprintf(buf, cap, "%s", T(S_GAL_NO_DATE));
    else if (sscanf(name, "%4d%2d%2d_%2d%2d", &y, &mo, &d, &h, &mi) != 5 || mo < 1 || mo > 12)
        snprintf(buf, cap, "%s", name);
    else
        snprintf(buf, cap, "%s · %02d:%02d", i18n_date(y, mo, d, true, date, sizeof(date)), h, mi);
}

/* the top screen alone still fills the card in 3D; the bottom one alone takes about half of it */
/* A 3D game's worst case: every frame C420 (a byte a pixel), the sound beside (PCM, 7.7 MB a minute).
   2D games and menus take much less (XR32 keeps only what changed). */
static u32 mb_per_min(const App *a)
{
    const u32 fps = (u32)a->cfg.fps, bot = a->cfg.bottomFps > 0 && (u32)a->cfg.bottomFps < fps ? (u32)a->cfg.bottomFps : fps;
    u64 perSec = 0;
    if (a->cfg.screens != SCREENS_BOTTOM)
        perSec += 400u * 240u * fps;
    if (a->cfg.screens == SCREENS_BOTH)
        perSec += 320u * 240u * bot;
    else if (a->cfg.screens == SCREENS_BOTTOM)
        perSec += 320u * 240u * fps;
    if (a->cfg.lossless) /* XR32: two bytes a pixel when all of it changes */
        perSec *= 2u;
    return (u32)(perSec * 60u / (1024u * 1024u)) + (a->cfg.audio ? 8u : 0u);
}

static u32 minutes_left(const App *a)
{
    const u32 perMin = mb_per_min(a);
    return perMin ? a->sdFreeMb / perMin : 0;
}

/* ------------------------------------------------------------------ top screen */

/* The newest recording's thumbnail, uploaded here (after C3D_FrameBegin) when it changed. */
static bool draw_last_thumb(const char *newest, float x, float y, float scale)
{
    if (!g_lastTexOk || !g_lastThumb)
        return false;
    LightLock_Lock(&g_infoLock);
    const bool ok = g_lastOk && strcmp(g_lastName, newest) == 0;
    if (ok && g_lastSeq != g_lastSeen) {
        memcpy(g_lastTex.data, g_lastThumb, GAL_LAST_W * GAL_LAST_H * 2);
        C3D_TexFlush(&g_lastTex);
        g_lastSeen = g_lastSeq;
    }
    LightLock_Unlock(&g_infoLock);
    if (!ok)
        return false;
    ui_tex(&g_lastTex, 100, 60, x, y, scale);
    ui_frame(x, y, 100 * scale, 60 * scale, 2, 1, COL_FAINT);
    return true;
}

/* "Saving clip 42% · 2 more" while replay clips are made into recordings, else "Joining recordings
   42% · 1 more" while recordings paused by the recorder are joined (prepare.c); false: none. */
static bool clips_text_pm(char *buf, size_t cap, int *permille, bool *clips)
{
    int pm = -1;
    int n = prepare_clips(&pm);
    const bool joins = n <= 0;
    if (clips)
        *clips = !joins;
    if (joins)
        n = prepare_joins(&pm);
    if (n <= 0)
        return false;
    char one[64];
    if (pm >= 0)
        snprintf(one, sizeof(one), T(joins ? S_JOIN_PCT : S_CLIP_PCT), pm / 10);
    else
        snprintf(one, sizeof(one), "%s", T(joins ? S_JOIN_WAIT : S_CLIP_WAIT));
    if (n > 1)
        snprintf(buf, cap, T(S_CLIP_MORE), one, n - 1);
    else
        snprintf(buf, cap, "%s", one);
    if (permille)
        *permille = pm;
    return true;
}

static bool clips_text(char *buf, size_t cap) { return clips_text_pm(buf, cap, NULL, NULL); }

static void format_mb1(char *buf, size_t cap, u32 bytes);

/* Home, top screen (Redesign 2.0): one status (no pill repeating it), the background work as a
   strip, the chips, then the recent captures (or, while recording, what is recorded). */
static void draw_panel_top(App *a)
{
    char buf[160], v[48], s[48];
    const bool running = a->st.running && a->st.state != REC_STATE_EXITED;
    const bool recording = running && a->st.state == REC_STATE_RECORDING;
    const u32 recKey = hk_mask(a->cfg.hotkey), clipKey = hk_mask(a->cfg.replayHotkey);
    float y;

    /* the status */
    if (recording) {
        ui_circle(18, 16, 3.5f, COL_REC);
        ui_text(26, 10, 9, FONT_BOLD, COL_REC, T(S_HOME_REC));
        snprintf(buf, sizeof(buf), "%02lu:%02lu", (unsigned long)(a->st.recSeconds / 60), (unsigned long)(a->st.recSeconds % 60));
        ui_text(13, 21, 28, FONT_BOLD, COL_TEXT, buf);
        const float w = hk_line(0, 0, 9, COL_MUTED, T(S_HOME_STOP), recKey, 0, false);
        hk_line(386 - w, 30, 9, COL_MUTED, T(S_HOME_STOP), recKey, 0, true);
        y = 60;
    } else {
        /* the card in focus tells its state: Replay's with its gear, the recorder's otherwise */
        const bool ready = a->st.state == REC_STATE_IDLE || a->st.state == REC_STATE_REPLAY;
        const bool replayCard = a->focus == FOCUS_REPLAY || a->focus == FOCUS_REPLAY_GEAR;
        char len[16];
        replay_len_label(a->cfg.replaySec, len, sizeof(len));
        if (replayCard) {
            ui_icon(ICON_REPLAY, 19, 19, 12, a->cfg.replay ? COL_REPLAY : COL_MUTED);
            if (a->cfg.replay)
                snprintf(buf, sizeof(buf), T(S_HOME_REPLAY), len);
            else
                snprintf(buf, sizeof(buf), "%s", T(S_HOME_REPLAY_OFF));
        } else if (!running) {
            ui_circle(19, 19, 3.5f, COL_MUTED);
            ui_circle(19, 19, 2.2f, COL_BG);
            snprintf(buf, sizeof(buf), "%s", T(S_STATE_OFF));
        } else {
            const bool err = a->st.state == REC_STATE_ERROR;
            ui_circle(19, 19, 3.5f, err ? COL_ERR : ready ? COL_OK_FILL : COL_WARN_FILL);
            snprintf(buf, sizeof(buf), "%s",
                     T(a->st.state == REC_STATE_STARTING ? S_STATE_STARTING
                       : a->st.state == REC_STATE_SAVING ? S_STATE_SAVING
                       : err                             ? S_STATE_ERROR
                                                         : S_STATE_READY));
        }
        ui_text_fit(30, 11, 356, 13, FONT_BOLD, COL_TEXT, buf);
        if (replayCard) {
            if (!a->cfg.replay)
                hk_line(14, 34, 9, COL_MUTED, T(S_HOME_REPLAY_OFF_HINT), clipKey, 0, true);
            else if (!running)
                ui_text_fit(14, 35, 372, 9, FONT_REG, COL_MUTED, T(S_REPLAY_STARTS));
            else
                hk_line(14, 34, 9, COL_MUTED, T(S_HOME_REPLAY_HINT), clipKey, recKey, true);
        } else if (!running)
            ui_text_fit(14, 35, 372, 9, FONT_REG, COL_MUTED, T(S_HOME_OFF_HINT));
        else if (ready)
            hk_line(14, 34, 9, COL_MUTED, T(S_NO_RECORDINGS_HINT), recKey, 0, true);
        y = 56;
    }

    /* the background work: replay clips being saved, paused recordings being joined */
    int pm = -1;
    bool clips = false;
    if (clips_text_pm(buf, sizeof(buf), &pm, &clips)) {
        ui_rrect(14, y, 372, 22, 6, clips ? COL_REPLAY_BG : COL_SURFACE);
        ui_text_fit(22, y + 3, 356, 8.5f, FONT_BOLD, COL_TEXT, buf);
        if (pm >= 0)
            ui_progress(22, y + 15, 356, 3, pm / 1000.0f, clips ? COL_REPLAY : COL_TEXT, COL_SURFACE2);
        y += 28;
    } else if (!recording && update_shown()) { /* a newer version, until a recording starts */
        ui_card(14, y, 372, 30, 8, COL_SURFACE);
        ui_rrect(20, y + 4, 22, 22, 6, COL_OK_BG);
        ui_icon(ICON_UPDATE, 31, y + 15, 13, COL_OK);
        snprintf(buf, sizeof(buf), T(S_UPD_NEW), update_info()->version);
        ui_text_fit(50, y + 3, 330, 10, FONT_BOLD, COL_TEXT, buf);
        format_mb1(v, sizeof(v), update_size());
        snprintf(buf, sizeof(buf), T(S_UPD_HAVE), APP_VERSION, v);
        ui_text_fit(50, y + 17, 330, 8, FONT_REG, COL_MUTED, buf);
        y += 36;
    }

    /* the chips */
    const float w = (372 - 3 * 7) / 4.0f;
    format_gb(v, sizeof(v), a->sdFreeMb);
    snprintf(s, sizeof(s), T(S_MINUTES), (unsigned)minutes_left(a));
    if (recording) {
        char fr[24], sk[32], mb[24], left[24];
        snprintf(fr, sizeof(fr), "%lu", (unsigned long)(a->st.framesTop + a->st.framesBot));
        snprintf(sk, sizeof(sk), T(S_SKIPPED), (unsigned)a->st.dropped);
        snprintf(mb, sizeof(mb), "%lu %s", (unsigned long)(a->st.recKb / 1024), T(S_MB));
        /* what this file still holds at the rate so far (a file ends at 4 GB, the next one goes on) */
        const u32 kbs = a->st.recSeconds ? a->st.recKb / a->st.recSeconds : 0;
        const u32 fileKb = 4u * 1024 * 1024, leftKb = a->st.recKb < fileKb ? fileKb - a->st.recKb : 0;
        snprintf(left, sizeof(left), T(S_MINUTES), (unsigned)(kbs ? leftKb / kbs / 60 : 0));
        stat_card(14, y, w, T(S_FRAMES), fr, sk);
        stat_card(14 + (w + 7), y, w, T(S_FILE), mb, NULL);
        stat_card(14 + 2 * (w + 7), y, w, T(S_HOME_THIS_FILE), left, T(S_HOME_UP_TO));
        stat_card(14 + 3 * (w + 7), y, w, T(S_SD_FREE), v, s);
    } else {
        char fps[16];
        snprintf(fps, sizeof(fps), "%d fps", a->cfg.fps);
        stat_card(14, y, w, T(S_PROFILE), T(S_PROFILE_STD), a->cfg.lossless ? "XR32" : T(S_CODEC_AUTO));
        stat_card(14 + (w + 7), y, w, T(S_FPS), fps, T(S_TARGET));
        stat_card(14 + 2 * (w + 7), y, w, T(S_SCREENS), T(a->cfg.screens == SCREENS_BOTH ? S_BOTH : a->cfg.screens == SCREENS_TOP ? S_TOP : S_BOTTOM),
                  T(a->cfg.audio ? S_SOUND_ON : S_SOUND_OFF));
        stat_card(14 + 3 * (w + 7), y, w, T(S_SD_FREE), v, s);
    }
    y += 56;

    /* the card under them */
    const float h = 230 - y;
    ui_card(14, y, 372, h, 8, COL_SURFACE);
    if (recording) {
        ui_icon(ICON_REC, 30, y + 16, 12, COL_REC);
        ui_text(44, y + 9, 10, FONT_BOLD, COL_TEXT, T(S_WHOLE_CONSOLE));
        ui_text_wrap_lines(44, y + 25, 330, 9, FONT_REG, COL_SOFT, T(S_WHOLE_CONSOLE_BODY), (int)((h - 30) / 11.7f));
        return;
    }
    ui_icon(ICON_CLOCK, 27, y + 13, 10, COL_MUTED);
    ui_text(36, y + 7, 8, FONT_BOLD, COL_MUTED, T(S_HOME_RECENT));   /* the canvas' eyebrow, kept in sentence case for the languages */
    if (!a->files.newest[0]) {
        ui_text(24, y + 26, 11, FONT_BOLD, COL_TEXT, T(S_NO_RECORDINGS));
        hk_line(24, y + 44, 9, COL_MUTED, T(running ? S_NO_RECORDINGS_HINT : S_HOME_EMPTY_OFF), recKey, 0, true);
        return;
    }
    char cnt[40];
    snprintf(buf, sizeof(buf), "%s", i18n_recordings(a->files.count, cnt, sizeof(cnt)));
    ui_text_right(378, y + 7, 8, FONT_REG, COL_MUTED, buf);
    const float ty = y + 23, th = h - 30 < 60 ? h - 30 : 60, tw = th * 100 / 60;
    if (!draw_last_thumb(a->files.newest, 24, ty, th / 60)) {
        ui_rrect(24, ty, tw, th, 5, COL_SURFACE2);
        ui_icon(ICON_PLAY, 24 + tw / 2, ty + th / 2, 18, COL_FAINT);
    }
    const float ix = 24 + tw + 12;
    format_name(buf, sizeof(buf), a->files.newest);
    ui_text_fit(ix, ty, 378 - ix, 11, FONT_BOLD, COL_TEXT, buf);
    snprintf(buf, sizeof(buf), "%llu %s", (unsigned long long)(a->files.newestBytes >> 20), T(S_MB));
    ui_text(ix, ty + 17, 9, FONT_REG, COL_MUTED, buf);
    int ppm = -1; /* its MP4 for the phone */
    const PrepareState ps = prepare_state(a->files.newest, &ppm);
    if (ps == PS_READY)
        ui_badge(ix, ty + 32, T(S_GAL_PREP_READY), COL_OK, COL_OK_BG);
    else if (ps == PS_WORKING || (ps == PS_QUEUED && ppm > 0 && a->cfg.convertAuto)) { /* manual: a paused job waits for a Download */
        snprintf(buf, sizeof(buf), T(S_GAL_PREP_PCT), ppm / 10);
        ui_badge(ix, ty + 32, buf, COL_WARN, COL_WARN_BG);
    }
    ui_key_hint(378 - ui_key_hint_width("Y", T(S_PLAY)), y + h - 21, "Y", T(S_PLAY));
}

static void draw_firstrun_top(App *a)
{
    char val[64], gb[24];
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, T(S_FR_EYEBROW));
    ui_text(14, 25, 17, FONT_BOLD, COL_TEXT, T(S_FR_ALMOST));
    const u32 v = a->lumaVersion;
    if (v)
        snprintf(val, sizeof(val), T(S_FR_LUMA_OK), (unsigned long)(v >> 16), (unsigned long)((v >> 8) & 0xFF));
    check_row(58, v != 0, v == 0, T(S_FR_LUMA), v ? val : T(S_FR_LUMA_UNKNOWN));
    check_row(89, a->lumaModules, !a->lumaModules, T(S_FR_OPTION), T(a->lumaModules ? S_FR_ON : S_FR_OFF));
    check_row(120, a->moduleFile == MODULE_SAME, false, T(S_FR_MODULE),
              T(a->moduleFile == MODULE_SAME ? S_FR_MODULE_OK
                : a->moduleFile == MODULE_DIFFERENT ? S_FR_MODULE_UPDATE
                                                    : S_FR_MODULE_MISSING));
    check_row(151, a->st.running, !a->st.running, T(S_FR_RUNNING), a->st.running ? T(S_FR_ON) : T(S_FR_RUNNING_NO));
    format_gb(gb, sizeof(gb), a->sdFreeMb);
    snprintf(val, sizeof(val), T(S_FR_SD_FREE), gb);
    check_row(182, a->sdFreeMb > 256, a->sdFreeMb <= 256, T(S_FR_SD), val);
}

static const Str HELP_TITLE[HELP_TOPICS] = {S_H1, S_H2, S_H3, S_H4, S_H5, S_H6, S_H7, S_H8, S_H9, S_H10, S_H11, S_H12};
static const Str HELP_BODY[HELP_TOPICS] = {S_H1_BODY, S_H2_BODY, S_H3_BODY, S_H4_BODY, S_H5_BODY, S_H6_BODY, S_H7_BODY, S_H8_BODY, S_H9_BODY, S_H10_BODY, S_H11_BODY, S_H12_BODY};
#define HELP_COMPUTER 10   /* "On a computer": the converter's address as a code to scan */

/* The author's Telegram channel (news, questions), opposite "Y How to use". */
static void help_channel(void)
{
    ui_text_right(386, 219.5f, 9, FONT_BOLD, COL_SOFT, "Telegram · t.me/side_quest_ua");
}

/* The support topic's codes, made once when the links arrive (support.c) */
static u8 g_supQr[SUPPORT_MAX][qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
static int g_supQrOk[SUPPORT_MAX]; /* 0 not made, 1 made, -1 too long */

/* `s` cut with "…" to `w` px */
static const char *fit_text(const char *s, float w, float px, FontWeight weight)
{
    static char buf[128];
    snprintf(buf, sizeof(buf), "%s", s);
    if (ui_text_width(px, weight, buf) <= w)
        return buf;
    for (size_t n = strlen(buf); n > 1; n--) {
        snprintf(buf + n - 1, sizeof(buf) - (n - 1), "…");
        if (ui_text_width(px, weight, buf) <= w)
            break;
    }
    return buf;
}

static void draw_support_top(void)
{
    const float th = ui_text_wrap(14, 50, 372, 10, FONT_REG, COL_SOFT, T(S_H_SUPPORT_BODY));
    const int n = support_count();
    /* the cards between the text and the footer (labels under them, 30 px) */
    const float y = 50 + th + 8, room = 214 - 30 - y, gap = 28;
    float box = n == 1 ? 120 : n == 2 ? 112 : 100;
    if (box > room)
        box = room;
    const float total = n * box + (n - 1) * gap;
    for (int i = 0; i < n; i++) {
        const SupportLink *l = support_link(i);
        const float bx = 200 - total / 2 + i * (box + gap);
        if (!g_supQrOk[i]) {
            u8 tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
            g_supQrOk[i] = qrcodegen_encodeText(l->url, tmp, g_supQr[i], qrcodegen_Ecc_MEDIUM, 1, 6, qrcodegen_Mask_AUTO, true) ? 1 : -1;
        }
        ui_rrect(bx, y, box, box, 10, COL_WHITE);
        if (g_supQrOk[i] > 0) { /* dark modules, a quiet zone of at least 2 */
            const int q = qrcodegen_getSize(g_supQr[i]);
            const float m = (float)(int)((box - 12) / q), qx = bx + (box - m * q) / 2, qy = y + (box - m * q) / 2;
            for (int yy = 0; yy < q; yy++)
                for (int xx = 0; xx < q; xx++)
                    if (qrcodegen_getModule(g_supQr[i], xx, yy))
                        ui_rect(qx + xx * m, qy + yy * m, m, m, COL_BG);
        }
        const float cx = bx + box / 2, w = box + gap - 6;
        ui_text_center(cx, y + box + 4, 10, FONT_BOLD, COL_TEXT, fit_text(l->label, w, 10, FONT_BOLD));
        const char *url = strncmp(l->url, "https://", 8) ? l->url : l->url + 8;
        ui_text_center(cx, y + box + 17, 8, FONT_REG, COL_MUTED, fit_text(url, w, 8, FONT_REG));
    }
}

/* The converter for a computer (web/, GitHub Pages): a .r3d from the SD card into an MP4 in the
   browser. Shown as a code to scan where a recording leaves the console without Wi-Fi. */
#define CONVERTER_URL "https://bolgarmaxym97.github.io/3ds-recorder/"

/* A QR code of `url` in a white box `box` wide (made once for each address, kept for the next). */
static void draw_url_qr(const char *url, float x, float y, float box)
{
    static char made[96];
    static u8 qr[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
    static int ok;
    if (strcmp(made, url) != 0) {
        u8 tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
        snprintf(made, sizeof(made), "%s", url);
        ok = qrcodegen_encodeText(url, tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 5, qrcodegen_Mask_AUTO, true) ? 1 : -1;
    }
    if (ok < 0)
        return;
    ui_rrect(x, y, box, box, 8, COL_WHITE);
    const int n = qrcodegen_getSize(qr);
    const float mod = (float)(int)((box - 10) / n), qx = x + (box - mod * n) / 2, qy = y + (box - mod * n) / 2;
    for (int yy = 0; yy < n; yy++)
        for (int xx = 0; xx < n; xx++)
            if (qrcodegen_getModule(qr, xx, yy))
                ui_rect(qx + xx * mod, qy + yy * mod, mod, mod, COL_BG);
}

static void draw_help_top(App *a)
{
    char buf[48];
    snprintf(buf, sizeof(buf), T(S_HELP_OF), a->helpTopic + 1, help_count());
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, buf);
    if (a->helpTopic == HELP_SUPPORT) {
        ui_text(14, 25, 15, FONT_BOLD, COL_TEXT, T(S_H_SUPPORT));
        draw_support_top();
        ui_key_hint(14, 218, "Y", T(S_GUIDE_OPEN));
        help_channel();
        return;
    }
    ui_text(14, 25, 15, FONT_BOLD, COL_TEXT, T(HELP_TITLE[a->helpTopic]));
    if (a->helpTopic == 1) { /* the LED: coloured lamps next to the lines */
        /* the lamps in the colours LED Studio has (1.7's by default); an event switched off: empty */
        u32 lamp[LED_EV_COUNT];   /* the lines' order: the events' (ledcfg.h), the screenshot's last */
        for (int i = 0; i < LED_EV_COUNT; i++) {
            const LedEvent *o = &a->cfg.ledEv[i];
            lamp[i] = o->on ? RGBA(o->r, o->g, o->b, 0xFF) : COL_SURFACE2;
        }
        const char *p = T(S_H2_BODY);
        float y = 50;
        for (int i = 0; i < LED_EV_COUNT + 1 && *p; i++) {
            const char *e = strchr(p, '\n');
            char line[200];
            size_t n = e ? (size_t)(e - p) : strlen(p);
            if (n >= sizeof(line))
                n = sizeof(line) - 1;
            memcpy(line, p, n);
            line[n] = 0;
            if (i < LED_EV_COUNT)
                ui_circle(22, y + 7, 5, lamp[i]);
            else
                ui_circle(22, y + 7, 5, COL_SURFACE2);
            y += ui_text_wrap(36, y, 350, 10, FONT_REG, COL_SOFT, line) + 6;
            p = e ? e + 1 : p + n;
        }
        ui_key_hint(14, 218, "Y", T(S_GUIDE_OPEN));
        help_channel();
        return;
    }
    if (a->helpTopic == HELP_COMPUTER) {
        ui_text_wrap_lines(14, 54, 262, 10, FONT_REG, COL_SOFT, T(S_H11_BODY), 12);
        draw_url_qr(CONVERTER_URL, 290, 54, 96);
        ui_text_center(338, 156, 8, FONT_REG, COL_MUTED, "bolgarmaxym97.github.io");
        ui_text_center(338, 167, 8, FONT_REG, COL_MUTED, "/3ds-recorder");
        ui_key_hint(14, 218, "Y", T(S_GUIDE_OPEN));
        help_channel();
        return;
    }
    /* the hotkeys as they are set now: "how to record" the recording one (twice), Replay its clip
       one, Screenshots theirs, "Hotkeys and limits" all three (recording, clip, screenshot) */
    char rec[48], clip[48], shot[48], body[2048];
    hk_label(hk_mask(a->cfg.hotkey), rec, sizeof(rec));
    hk_label(hk_mask(a->cfg.replayHotkey), clip, sizeof(clip));
    hk_label(hk_mask(a->cfg.shotHotkey), shot, sizeof(shot));
    const Str topic = HELP_BODY[a->helpTopic];
    if (topic == S_H5_BODY)
        snprintf(body, sizeof(body), T(topic), rec, clip, shot);
    else {
        const char *hk = topic == S_H8_BODY ? clip : topic == S_H12_BODY ? shot : rec;
        snprintf(body, sizeof(body), T(topic), hk, hk);
    }
    /* a long topic (a long language) gets a smaller size rather than running into the footer */
    float px = 10;
    while (px > 8.5f && ui_text_wrap_height(372, px, FONT_REG, body) > 212 - 54)
        px -= 0.5f;
    ui_text_wrap(14, 54, 372, px, FONT_REG, COL_SOFT, body);
    ui_key_hint(14, 218, "Y", T(S_GUIDE_OPEN));
    help_channel();
}

/* "Мова · Language": the way back for someone who picked a language they cannot read */
static const char *language_label(void)
{
    static char buf[64];
    if (i18n_lang() == LANG_EN)
        return T(S_LANGUAGE);
    snprintf(buf, sizeof(buf), "%s · Language", T(S_LANGUAGE));
    return buf;
}

static void draw_lang_top(App *a)
{
    (void)a;
    ui_circle(200, 62, 22, COL_SURFACE);
    ui_circle(200, 62, 7, COL_ACCENT);
    ui_text_center(200, 98, 9, FONT_REG, COL_MUTED, "3DS Recorder");
    ui_text_center(200, 136, 19, FONT_BOLD, COL_TEXT, T(S_LANG_CHOOSE)); /* in the language in focus */
}

static void draw_lang_bottom(App *a)
{
    const bool first = a->langFirst;
    if (!first) {
        ui_rrect(SET_BACK.x, SET_BACK.y, SET_BACK.w, SET_BACK.h, 6, COL_SURFACE);
        ui_icon(ICON_BACK, SET_BACK.x + 10.5f, SET_BACK.y + 10.5f, 12, COL_TEXT);
        ui_text(38, 8, 11, FONT_BOLD, COL_TEXT, language_label());
    }
    for (int i = g_langFirst * LANG_COLS; i < LANG_COUNT && i < (g_langFirst + LANG_ROWS_SHOWN) * LANG_COLS; i++) {
        const Rect r = lang_cell(i, g_langFirst, first);
        const bool sel = a->cfg.lang == (Lang)i;
        ui_card(r.x, r.y, r.w, r.h, 8, sel ? COL_SURFACE2 : COL_SURFACE);
        ui_flag_sized(r.x + 9, r.y + (r.h - 24 * 13 / 21.0f) / 2, 24, i);
        ui_text_fit(r.x + 41, r.y + 9, r.w - 41 - (sel ? 24 : 8), 10.5f, FONT_BOLD, COL_TEXT, LANGS[i].name);
        if (sel)
            ui_icon(ICON_CHECK, r.x + r.w - 14, r.y + r.h / 2, 12, COL_ACCENT);
        if (a->focus == i)
            focus_ring(r, 8);
    }
    if (LANG_ROWS > LANG_ROWS_SHOWN) { /* more languages than fit: a scroll bar on the right */
        const Rect top = lang_cell(0, 0, first);
        const float h = LANG_ROWS_SHOWN * 35.0f - 4, thumb = h * LANG_ROWS_SHOWN / LANG_ROWS;
        ui_rrect(313, top.y, 3, h, 1.5f, COL_SURFACE);
        const int range = LANG_ROWS - LANG_ROWS_SHOWN > 0 ? LANG_ROWS - LANG_ROWS_SHOWN : 1;
        ui_rrect(313, top.y + (h - thumb) * g_langFirst / range, 3, thumb, 1.5f, COL_SOFT);
    }
    if (first)
        button(LANG_GO, T(S_LANG_CONTINUE), 1, false);
}

static const Str GUIDE_TITLE[GUIDE_PAGES] = {S_G1_TITLE, S_G2_TITLE, S_G3_TITLE, S_G4_TITLE};

static u32 led_now(const LedEvent *e, u32 frame);
static const Str LED_EV_NAME[LED_EV_COUNT] = {S_LED_EV_READY, S_LED_EV_REC, S_LED_EV_REPLAY, S_LED_EV_SAVED, S_LED_EV_ERROR, S_LED_EV_SHOT};
static const Str GUIDE_SHORT[GUIDE_PAGES] = {S_G1_SHORT, S_G2_SHORT, S_G3_SHORT, S_G4_SHORT};

/* a small game picture (the top screen of the console), for the guide's pages */
static void guide_game(float x, float y, float w, float h)
{
    ui_rrect(x, y, w, h, 6, COL_BG);
    ui_rrect(x + 4, y + 4, w - 8, h - 8, 4, COL_SURFACE2);
    const float gh = h * 0.2f, gy = y + h - 4 - gh, r = h * 0.28f; /* the ground, hills behind it */
    ui_circle(x + w * 0.3f, gy + gh - r, r, COL_TRACK);
    ui_circle(x + w * 0.72f, gy + gh - r * 0.8f, r * 0.8f, COL_TRACK);
    ui_rect(x + 4, gy, w - 8, gh, RGBA(0x2F, 0x5D, 0x3A, 0xFF));
    ui_rrect(x + w * 0.45f, gy - h * 0.15f, h * 0.13f, h * 0.15f, 2, COL_ACCENT);
    ui_circle(x + w - h * 0.24f, y + h * 0.2f, h * 0.075f, RGBA(0xFF, 0xD2, 0x7A, 0xFF));
}

static void guide_pill(float x, float y, u32 bg, u32 fg, const char *label, bool dot)
{
    const float w = ui_text_width(8, FONT_BOLD, label) + (dot ? 20 : 12);
    ui_rrect(x, y, w, 15, 7, bg);
    if (dot)
        ui_circle(x + 8, y + 7.5f, 3, fg);
    ui_text(x + (dot ? 14 : 6), y + 2.5f, 8, FONT_BOLD, fg, label);
}

/* How to use: a picture, the title and one sentence; the whole texts are in Help */
static void draw_guide_top(App *a)
{
    char buf[64];
    const int pg = a->guidePage;
    snprintf(buf, sizeof(buf), T(S_GUIDE_OF), pg + 1, GUIDE_PAGES);
    ui_text_fit(14, 12, 372, 8, FONT_BOLD, COL_DIM, buf);
    ui_card(14, 28, 372, 132, 10, COL_SURFACE);
    const u32 m = hk_mask(a->cfg.hotkey);
    /* the picture */
    if (pg == 3) { /* HOME Menu: its icons */
        ui_rrect(30, 40, 180, 108, 6, COL_BG);
        for (int i = 0; i < 6; i++)
            ui_rrect(44 + (i % 3) * 52.0f, 56 + (i / 3) * 42.0f, 44, 34, 6, i == 0 ? COL_SURFACE2 : COL_TRACK);
    } else if (pg == 2) { /* the Gallery: recordings */
        ui_rrect(30, 40, 180, 108, 6, COL_BG);
        for (int i = 0; i < 4; i++) {
            const float tx = 40 + (i % 2) * 82.0f, ty = 48 + (i / 2) * 48.0f;
            guide_game(tx, ty, 78, 44);
        }
        ui_frame(38, 46, 82, 48, 6, 1.5f, COL_FOCUS);
    } else {
        guide_game(30, 40, 180, 108);
        if (pg == 0)
            guide_pill(40, 48, COL_REC_BG, COL_REC, "REC", true);
        else {
            ui_rrect(40, 48, 30, 15, 7, COL_OK_BG);
            ui_icon(ICON_CHECK, 55, 55.5f, 10, COL_OK);
        }
    }
    /* what to press, and the LED */
    const float cx = 298;
    if (pg == 2) {
        ui_key_hint(236, 62, "A", T(S_PLAY));
        ui_key_hint(236, 92, "Y", T(S_PH_HINT));
    } else {
        if (pg < 2) {
            const float w = hk_chips_width(m);
            hk_chips(cx - w / 2, 50, m, COL_TEXT);
        }
        const int ev = pg == 0 ? LED_EV_REC : pg == 1 ? LED_EV_SAVED : LED_EV_READY;
        const LedEvent *e = &a->cfg.ledEv[ev];
        ui_circle(cx, 98, 17, COL_BG);
        ui_circle(cx, 98, 11, e->on ? led_now(e, a->frame) : COL_SURFACE2);
        snprintf(buf, sizeof(buf), "LED · %s", T(LED_EV_NAME[ev]));
        ui_text_center(cx, 122, 8, FONT_BOLD, COL_MUTED, buf);
    }
    /* the title and one sentence */
    ui_text_fit(14, 170, 372, 15, FONT_BOLD, COL_TEXT, T(GUIDE_TITLE[pg]));
    ui_text_wrap_lines(14, 194, 372, 9.5f, FONT_REG, COL_SOFT, T(GUIDE_SHORT[pg]), 3);
}

/* the four pages as a list: done, this one, the ones left */
static void draw_guide_bottom(App *a)
{
    const int pg = a->guidePage;
    ui_text(14, 10, 8, FONT_BOLD, COL_DIM, T(S_GUIDE_OPEN));
    for (int i = 0; i < GUIDE_PAGES; i++) {
        const Rect r = {12, 26 + i * 42.0f, 296, 36};
        ui_card(r.x, r.y, r.w, r.h, 8, i == pg ? COL_SURFACE2 : COL_SURFACE);
        if (i < pg) {
            ui_circle(r.x + 20, r.y + 18, 10, COL_OK_BG);
            ui_icon(ICON_CHECK, r.x + 20, r.y + 18, 11, COL_OK);
        } else {
            const char n[2] = {(char)('1' + i), 0};
            ui_circle(r.x + 20, r.y + 18, 10, i == pg ? COL_TEXT : COL_TRACK);
            ui_text_center(r.x + 20, r.y + 11.5f, 9, FONT_BOLD, i == pg ? COL_BG : COL_MUTED, n);
        }
        ui_text_fit(r.x + 38, r.y + 11, r.w - 46, 10, i == pg ? FONT_BOLD : FONT_REG, i <= pg ? COL_TEXT : COL_MUTED, T(GUIDE_TITLE[i]));
        if (i == pg)
            ui_frame(r.x, r.y, r.w, r.h, 8, 1.2f, COL_FOCUS);
    }
    button(GD_SKIP, T(S_GUIDE_SKIP), 0, false);
    button(GD_NEXT, T(pg + 1 < GUIDE_PAGES ? S_GUIDE_NEXT : S_GUIDE_DONE), 1, true);
}


/* Settings → Screenshots, top screen: the picture a screenshot holds, its size, how many fit */
static void draw_shots_top(App *a)
{
    char v[48];
    const int sc = a->cfg.shotScreens % 3;
    const bool both = sc == SCREENS_BOTH;
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, T(S_FRAME_IN_FILE));
    ui_frame(14, 28, 104, both ? 122 : 64, 6, 1, COL_FAINT);
    if (sc != SCREENS_BOTTOM) {
        ui_rrect(19, 33, 94, 54, 4, COL_SHOT_BG);
        ui_text_center(66, 53, 8, FONT_BOLD, COL_SHOT_SOFT, T(S_TOP_BOX));
    }
    if (sc != SCREENS_TOP) {
        const float y = both ? 91 : 33;
        ui_rrect(28, y, 76, 54, 4, COL_SHOT_BG);
        ui_text_center(66, y + 20, 8, FONT_BOLD, COL_SHOT_SOFT, T(S_BOTTOM_BOX));
    }
    const u32 w = sc == SCREENS_BOTTOM ? 320 : 400, h = both ? 480 : 240, kb = (54 + w * 3 * h + 1023) / 1024;
    snprintf(v, sizeof(v), "BMP · %lu × %lu", (unsigned long)w, (unsigned long)h);
    ui_text_center(66, both ? 156 : 98, 9, FONT_BOLD, COL_TEXT, v);
    ui_text(132, 13, 15, FONT_BOLD, COL_TEXT, T(S_SHOTS));
    const float cw = (254 - 6) / 2.0f;
    char size[24], fits[24];
    snprintf(size, sizeof(size), "%lu %s", (unsigned long)kb, T(S_KB));
    snprintf(fits, sizeof(fits), "≈ %lu", (unsigned long)((u64)a->sdFreeMb * 1024 / kb));
    stat_card(132, 40, cw, T(S_SIZE), size, NULL);
    stat_card(138 + cw, 40, cw, T(S_FITS), fits, NULL);
    const int row = set_focus_row(a);
    const char *note = T(row == ROW_SHOT_HOTKEY ? S_HK_RULES : S_SHOTS_NOTE);
    const float nh = ui_text_wrap_height(234, 9, FONT_REG, note) + 14;
    ui_card(132, 96, 254, nh < 136 ? nh : 136, 8, COL_SURFACE);
    ui_text_wrap_lines(142, 103, 234, 9, FONT_REG, COL_SOFT, note, 9);
}

static void draw_settings_top(App *a)
{
    char v[48], note[640], s1[32], s2[32], s3[32];
    if (a->screen == SCR_SETGROUP && a->setGroup == GRP_SHOTS) {
        draw_shots_top(a);
        return;
    }
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, T(S_FRAME_IN_FILE));
    const bool both = a->cfg.screens == SCREENS_BOTH;
    ui_frame(14, 28, 104, both ? 122 : 64, 6, 1, COL_FAINT);
    if (a->cfg.screens != SCREENS_BOTTOM) {
        ui_rrect(19, 33, 94, 54, 4, COL_INFO_BG);
        ui_text_center(66, 53, 8, FONT_BOLD, COL_SOFT, T(S_TOP_BOX));
    }
    if (a->cfg.screens != SCREENS_TOP) {
        const float y = both ? 91 : 33;
        ui_rrect(28, y, 76, 54, 4, COL_INFO_BG);
        ui_text_center(66, y + 20, 8, FONT_BOLD, COL_SOFT, T(S_BOTTOM_BOX));
    }
    snprintf(v, sizeof(v), "%d fps · %s", a->cfg.fps, T(a->cfg.audio ? S_SOUND_ON : S_SOUND_OFF));
    ui_text_center(66, both ? 156 : 98, 9, FONT_BOLD, COL_TEXT, v);
    ui_text(132, 13, 15, FONT_BOLD, COL_TEXT, T(S_FILE_TITLE));
    const u32 perMin = mb_per_min(a);
    const float w = (254 - 6) / 2.0f;
    snprintf(s1, sizeof(s1), "≈ %lu%c%lu %s", (unsigned long)(perMin / 60), i18n_decimal(), (unsigned long)(perMin % 60 * 10 / 60), T(S_MBS));
    snprintf(s2, sizeof(s2), "≈ %lu %s", (unsigned long)perMin, T(S_MB));
    snprintf(s3, sizeof(s3), T(S_MINUTES), (unsigned)(perMin ? a->sdFreeMb / perMin : 0));
    const int row = set_focus_row(a);
    if (row == ROW_AUTOSTART)   /* what the row does, while it is in focus */
        snprintf(note, sizeof(note), "%s", T(S_AUTOSTART_NOTE));
    else if (row == ROW_LID)
        snprintf(note, sizeof(note), "%s", T(S_LID_WORK_NOTE));
    else if (row == ROW_STATS)
        snprintf(note, sizeof(note), T(S_STATS_NOTE), stats_id());
    else if (row == ROW_CONVERT)
        snprintf(note, sizeof(note), "%s", T(S_CONVERT_NOTE));
    else if (row == ROW_BOTTOM_FPS)
        snprintf(note, sizeof(note), "%s", T(S_BOTTOM_FPS_NOTE));
    else if (row == ROW_FPS && a->new3ds)
        snprintf(note, sizeof(note), "%s", T(S_FPS_N3DS_NOTE));
    else if (row == ROW_MAIN_SCREEN)
        snprintf(note, sizeof(note), "%s", T(S_MAIN_SCREEN_NOTE));
    else if (row == ROW_REPLAY_LEN)
        snprintf(note, sizeof(note), "%s", T(S_REPLAY_LEN_NOTE));
    else if (row == ROW_INPUTS)
        snprintf(note, sizeof(note), "%s", T(S_INPUTS_NOTE));
    else if (row == ROW_MP4_INPUTS)
        snprintf(note, sizeof(note), "%s", T(S_MP4_INPUTS_NOTE));
    else if (row == ROW_SDTEST)
        snprintf(note, sizeof(note), "%s", T(S_SDTEST_NOTE));
    else if (row == ROW_UPDATES)
        snprintf(note, sizeof(note), "%s", T(S_UPD_NOTE));
    else if (row == ROW_HOTKEY || row == ROW_REPLAY_HOTKEY)
        snprintf(note, sizeof(note), "%s", T(S_HK_RULES));
    else if (row == ROW_REPLAY)
        snprintf(note, sizeof(note), "%s", T(S_REPLAY_NOTE));
    else if (row == ROW_REC_FROM_REPLAY)
        snprintf(note, sizeof(note), "%s", T(S_REC_FROM_REPLAY_NOTE));
    else if (row == ROW_LED)
        snprintf(note, sizeof(note), "%s", T(S_H2_BODY));
    else
        snprintf(note, sizeof(note), T(S_SETTINGS_NOTE), (unsigned)(perMin ? 4096 / perMin : 0));
    /* right under the stat cards (the toast takes the bottom of the screen); a note too long for that
       goes in their place: they are about the recording, the note about the row in focus */
    if (row == ROW_CONVERT) { /* the converter on a computer, as a code to scan */
        ui_card(132, 40, 254, 192, 8, COL_SURFACE);
        ui_text_wrap_lines(142, 47, 134, 9, FONT_REG, COL_SOFT, note, 14);
        draw_url_qr(CONVERTER_URL, 286, 48, 92);
        ui_text_center(332, 146, 8, FONT_REG, COL_MUTED, "bolgarmaxym97.github.io");
        ui_text_center(332, 157, 8, FONT_REG, COL_MUTED, "/3ds-recorder");
        return;
    }
    const float h = ui_text_wrap_height(234, 9, FONT_REG, note) + 14;
    const bool tall = h > SCREEN_H - 8 - 154;
    if (!tall) {
        stat_card(132, 40, w, T(S_CODEC), T(a->cfg.lossless ? S_CODEC_VAL : S_CODEC_AUTO), NULL);
        stat_card(138 + w, 40, w, T(S_STREAM), s1, NULL);
        stat_card(132, 96, w, T(S_PER_MIN), s2, NULL);
        stat_card(138 + w, 96, w, T(S_FITS), s3, NULL);
    }
    const float y = tall ? 40 : 154, max_h = SCREEN_H - 8 - y;
    const int lines = (int)((max_h - 14) / (9 * 1.3f));
    ui_card(132, y, 254, h < max_h ? h : max_h, 8, COL_SURFACE);
    ui_text_wrap_lines(142, y + 7, 234, 9, FONT_REG, COL_SOFT, note, lines);
}

/* A 3DS, its lower half from the front, the buttons in `lit` drawn in `color` (New 3DS: ZL / ZR,
   the C-stick and START / SELECT on the right). 260 x 132 at (x, y). */
static void draw_console(float x, float y, bool n3ds, u32 lit, u32 color)
{
    const u32 body = COL_SURFACE, part = COL_SURFACE2, line = COL_TRACK, ink = COL_BG;
    #define LIT(k) ((lit & (k)) ? color : part)
    /* shoulders behind the body */
    ui_rrect(x + 14, y, 40, 16, 6, LIT(HK_L));
    ui_rrect(x + 206, y, 40, 16, 6, LIT(HK_R));
    ui_text_center(x + 34, y + 1, 8, FONT_BOLD, (lit & HK_L) ? ink : COL_MUTED, "L");
    ui_text_center(x + 226, y + 1, 8, FONT_BOLD, (lit & HK_R) ? ink : COL_MUTED, "R");
    if (n3ds) {
        ui_rrect(x + 58, y + 2, 26, 12, 4, LIT(HK_ZL));
        ui_rrect(x + 176, y + 2, 26, 12, 4, LIT(HK_ZR));
        ui_text_center(x + 71, y + 3, 7, FONT_BOLD, (lit & HK_ZL) ? ink : COL_MUTED, "ZL");
        ui_text_center(x + 189, y + 3, 7, FONT_BOLD, (lit & HK_ZR) ? ink : COL_MUTED, "ZR");
    }
    ui_rrect(x + 9, y + 9, 242, 124, 14, line);
    ui_rrect(x + 10, y + 10, 240, 122, 13, body);
    ui_rrect(x + 79, y + 20, 102, 80, 3, line);
    ui_rrect(x + 80, y + 21, 100, 78, 2, COL_BG);
    /* Circle Pad, D-pad */
    ui_circle(x + 45, y + 42, 14, line);
    ui_circle(x + 45, y + 42, 12.5f, part);
    ui_rect(x + 39, y + 72, 12, 30, part);
    ui_rect(x + 30, y + 81, 30, 12, part);
    if (lit & HK_UP)
        ui_rect(x + 39, y + 72, 12, 10, color);
    if (lit & HK_DOWN)
        ui_rect(x + 39, y + 92, 12, 10, color);
    if (lit & HK_LEFT)
        ui_rect(x + 30, y + 81, 10, 12, color);
    if (lit & HK_RIGHT)
        ui_rect(x + 50, y + 81, 10, 12, color);
    /* A B X Y (a little smaller on New 3DS, the C-stick above them) */
    const float bx = x + 215, by = y + 50, d = n3ds ? 14 : 15, r = n3ds ? 7 : 8;
    const struct { u32 k; float dx, dy; const char *l; } F[4] = {
        {HK_X, 0, -1, "X"}, {HK_A, 1, 0, "A"}, {HK_B, 0, 1, "B"}, {HK_Y, -1, 0, "Y"}};
    for (int i = 0; i < 4; i++) {
        ui_circle(bx + F[i].dx * d, by + F[i].dy * d, r, LIT(F[i].k));
        ui_text_center(bx + F[i].dx * d, by + F[i].dy * d - 5, 8, FONT_BOLD, (lit & F[i].k) ? ink : COL_MUTED, F[i].l);
    }
    if (n3ds) {
        ui_circle(x + 197, y + 26, 4, part);
        ui_circle(x + 222, y + 88, 4.5f, LIT(HK_START));
        ui_circle(x + 222, y + 103, 4.5f, LIT(HK_SELECT));
        ui_text(x + 230, y + 98, 7, FONT_BOLD, (lit & HK_SELECT) ? color : COL_MUTED, "SELECT");
        ui_rrect(x + 118, y + 108, 24, 8, 4, part);
    } else {
        ui_rrect(x + 88, y + 108, 24, 8, 4, LIT(HK_SELECT));
        ui_rrect(x + 118, y + 108, 24, 8, 4, part);
        ui_rrect(x + 148, y + 108, 24, 8, 4, part);
        ui_text_center(x + 100, y + 118, 7, FONT_BOLD, (lit & HK_SELECT) ? color : COL_MUTED, "SELECT");
        ui_text_center(x + 130, y + 118, 7, FONT_REG, COL_FAINT, "HOME");
        ui_text_center(x + 160, y + 118, 7, FONT_REG, COL_FAINT, "START");
    }
    #undef LIT
}

static void draw_hotkey_top(App *a)
{
    const bool cap = a->hkCapture;
    const int step = a->hkStep;
    const u32 m = !cap ? hk_of(a, step) : a->hkReview ? a->hkCand : a->hkHeld;
    const HkProblem problem = a->hkReview ? hk_step_problem(a, a->hkCand) : HK_OK;
    const bool bad = a->hkReview && problem != HK_OK;
    const u32 color = bad ? COL_WARN_FILL : HK_LOOK[step].color;
    draw_console(70, 8, a->new3ds, m, color);
    /* the combination: the mode, its name, then the buttons in their shapes ("?" for one more) */
    const char *title = T(HK_LOOK[step].title);
    const char *labels[3] = {NULL, NULL, NULL};
    int n = 0;
    for (int i = 0; i < HK_COUNT && n < 3; i++)
        if (m & HK_KEYS[i].key)
            labels[n++] = HK_KEYS[i].label;
    const BtnStyle st = bad ? BTN_WARN : HK_LOOK[step].btn;
    float w = 18 + 6 + ui_text_width(10, FONT_BOLD, title) + 8;
    const int shown = n < 3 && cap && !a->hkReview ? n + 1 : n;
    for (int i = 0; i < shown; i++)
        w += (i ? 12 : 0) + (labels[i] ? ui_btn_width(labels[i]) : 14);
    float x = 200 - w / 2;
    const float y = 152;
    ui_rrect(x, y, 18, 14, 4, HK_LOOK[step].color);
    ui_icon(HK_LOOK[step].icon, x + 9, y + 7, 10, COL_BG);
    x += 24;
    x += ui_text(x, y + 1, 10, FONT_BOLD, COL_TEXT, title) + 8;
    for (int i = 0; i < shown; i++) {
        if (i)
            x += ui_text(x + 2, y + 1, 10, FONT_BOLD, COL_MUTED, "+") + 4;
        if (labels[i])
            x += ui_btn(x, y, labels[i], st);
        else {
            ui_frame(x, y, 14, 14, 7, 1, COL_FAINT);
            x += 14;
        }
    }
    /* choosing: how to change it; holding: the bar fills in 1 s; then what the rules say */
    if (!cap)
        ui_text_center(200, 182, 9, FONT_REG, COL_MUTED, T(S_HK_KEYS_BROWSE));
    else if (!a->hkReview) {
        const int cnt = hk_count(a->hkHeld);
        float frac = cnt >= ((a->hkHeld & HK_ZLZR) ? 1 : 2) && cnt <= 3 ? (a->frame - a->hkSince) / 60.0f : 0;
        ui_progress(110, 178, 180, 4, frac > 1 ? 1 : frac, COL_TEXT, COL_SURFACE2);
        ui_text_center(200, 188, 8.5f, FONT_REG, cnt > 3 ? COL_WARN : COL_MUTED,
                       T(cnt > 3 ? S_HK_TOO_MANY : g_zlzr ? S_HK_HOLD_HINT_Z : S_HK_HOLD_HINT));
    } else {
        const char *msg = T(hk_problem_text(problem));
        const float mw = ui_text_width(9, FONT_BOLD, msg) + 30, mx = 200 - (mw > 372 ? 372 : mw) / 2;
        ui_rrect(mx, 176, mw > 372 ? 372 : mw, 22, 6, bad ? COL_WARN_BG : COL_OK_BG);
        ui_icon(bad ? ICON_BLOCK : ICON_CHECK, mx + 12, 187, 11, bad ? COL_WARN_FILL : COL_OK);
        ui_text_fit(mx + 22, 181, 344, 9, FONT_BOLD, bad ? COL_WARN : COL_OK, msg);
    }
}

/* what an uninstall does to one thing: a red cross when it goes, a green check when it stays */
static void removal_row(float y, bool goes, const char *label, const char *value)
{
    ui_card(14, y, 372, 26, 7, goes ? COL_SURFACE : COL_OK_BG);
    ui_icon(goes ? ICON_CROSS : ICON_CHECK, 28, y + 13, 12, goes ? COL_ERR : COL_OK);
    ui_text(42, y + 6, 10, FONT_REG, COL_TEXT, label);
    ui_text_right(378, y + 7, 9, goes ? FONT_REG : FONT_BOLD, goes ? COL_MUTED : COL_OK, value);
}

static void draw_uninstall_top(App *a)
{
    char cnt[64], n[32], gb[24];
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, T(S_UN_EYEBROW));
    ui_text(14, 25, 17, FONT_BOLD, COL_TEXT, T(S_UN_TITLE));
    removal_row(60, true, T(S_UN_MODULE), T(S_UN_MODULE_SUB));
    removal_row(91, true, T(S_UN_SETTINGS), "config.ini, recorder.log");
    removal_row(122, true, T(S_UN_APP), envIsHomebrew() ? "3ds-recorder.3dsx" : T(S_UN_APP_CIA));
    format_gb(gb, sizeof(gb), (u32)(a->files.bytes >> 20));
    snprintf(cnt, sizeof(cnt), "%s · %s", i18n_recordings(a->files.count, n, sizeof(n)), gb);
    removal_row(153, a->deleteRecordings, T(S_UN_RECORDINGS), a->deleteRecordings ? cnt : T(S_UN_RECORDINGS_KEEP));
}

static void draw_sdtest_top(App *a)
{
    (void)a;
    char buf[96], num[16];
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, T(S_GRP_APP));
    ui_text(14, 25, 17, FONT_BOLD, COL_TEXT, T(S_SDTEST));
    const SdTestResult *r = &g_sdt;
    if (r->state == SDT_IDLE) {
        ui_text_wrap(14, 58, 372, 10, FONT_REG, COL_SOFT, T(S_SDT_INTRO));
        return;
    }
    if (r->state == SDT_RUNNING) {
        snprintf(buf, sizeof(buf), T(S_SDT_RUNNING), r->permille / 10);
        ui_text(14, 70, 11, FONT_BOLD, COL_TEXT, buf);
        ui_rrect(14, 92, 372, 8, 4, COL_SURFACE2);
        ui_rrect(14, 92, 372 * r->permille / 1000.0f, 8, 4, COL_ACCENT);
        ui_text_wrap(14, 112, 372, 9, FONT_REG, COL_MUTED, T(S_SDT_INTRO));
        return;
    }
    if (r->state == SDT_FAILED) {
        snprintf(buf, sizeof(buf), T(S_SDT_FAIL), (unsigned long)r->rc);
        ui_text_wrap(14, 70, 372, 10, FONT_REG, COL_ERR, buf);
        return;
    }
    snprintf(num, sizeof(num), "%lu%c%lu", (unsigned long)(r->kbPerSec / 1024), i18n_decimal(),
             (unsigned long)(r->kbPerSec % 1024 * 10 / 1024));
    snprintf(buf, sizeof(buf), T(S_SDT_SPEED), num);
    ui_text(14, 62, 28, FONT_BOLD, COL_TEXT, buf);
    const int grade = sdtest_grade(r->kbPerSec);
    const u32 col = grade == 2 ? COL_OK : grade == 1 ? COL_WARN : COL_ERR;
    const u32 bg = grade == 2 ? COL_OK_BG : grade == 1 ? COL_WARN_BG : COL_ERR_BG;
    const char *verdict = T(grade == 2 ? S_SDT_GOOD : grade == 1 ? S_SDT_OK : S_SDT_SLOW);
    /* a scale of three zones (slow · enough with fewer bottom frames · both screens at 30 fps), the
       card's speed marked on it; 12 MB/s at the right end */
    const float sx = 14, sw = 372, sy = 100, k = sw / 12288.0f;
    ui_rrect(sx, sy, 4096 * k, 8, 4, COL_ERR_BG);
    ui_rect(sx + 4096 * k, sy, 2048 * k, 8, COL_WARN_BG);
    ui_rrect(sx + 6144 * k, sy, sw - 6144 * k, 8, 4, COL_OK_BG);
    const float mx = sx + (r->kbPerSec > 12288 ? 12288 : r->kbPerSec) * k;
    ui_rrect(mx - 2, sy - 4, 4, 16, 2, COL_TEXT);
    const float th = ui_text_wrap_height(330, 10, FONT_REG, verdict), ch = th + 20;
    ui_card(14, 122, 372, ch, 8, bg);
    ui_icon(grade == 2 ? ICON_CHECK : ICON_WARN, 30, 122 + ch / 2, 14, grade == 1 ? COL_WARN_FILL : col);
    ui_text_wrap(46, 132, 330, 10, FONT_REG, col, verdict);
    snprintf(buf, sizeof(buf), T(S_SDT_SLOWEST), (unsigned)r->slowestMs);
    ui_text(14, 122 + ch + 10, 9, FONT_REG, COL_MUTED, buf);
}

/* "8.4 MB" */
static void format_mb1(char *buf, size_t cap, u32 bytes)
{
    const u32 tenths = (u32)(((u64)bytes * 10 + 512 * 1024) / (1024 * 1024));
    snprintf(buf, cap, "%lu%c%lu %s", (unsigned long)(tenths / 10), i18n_decimal(), (unsigned long)(tenths % 10), T(S_MB));
}

/* "What's new" in the language on, in English when its font lacks a character of it (notes are
   written after this app's fonts were made) */
static int update_lines(const App *a, char lines[][UPD_NOTE_LEN])
{
    int n = update_notes(LANGS[a->cfg.lang].code, lines, UPD_NOTES_MAX);
    for (int i = 0; i < n; i++)
        if (!ui_has_glyphs(lines[i]))
            return update_notes("en", lines, UPD_NOTES_MAX);
    return n;
}

static u8 g_updQr[qrcodegen_BUFFER_LEN_FOR_VERSION(4)];
static int g_updQrOk;   /* 0 not made yet, 1 made, -1 failed */

static void draw_update_top(App *a)
{
    static char lines[UPD_NOTES_MAX][UPD_NOTE_LEN];
    char buf[160], size[24];
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, "3DS Recorder " APP_VERSION);
    const UpdPhase p = update_phase();
    const UpdManifest *m = update_info();
    if (p == UPD_NONE) {
        const UpdCheck c = update_check();
        const Str title = c == UPD_CHK_RUNNING ? S_UPD_CHECKING : c == UPD_CHK_LATEST ? S_UPD_LATEST
                          : c == UPD_CHK_NO_WIFI ? S_UPD_NO_WIFI : c == UPD_CHK_FAILED ? S_UPD_CHECK_FAILED
                                                                                        : S_UPD_NOT_CHECKED;
        float x = 14;
        if (c == UPD_CHK_LATEST) {
            ui_icon(ICON_CHECK, 24, 35, 18, COL_OK);
            x = 40;
        } else if (c == UPD_CHK_NO_WIFI || c == UPD_CHK_FAILED) {
            ui_icon(ICON_WARN, 24, 35, 18, COL_WARN);
            x = 40;
        }
        const float h = ui_text_wrap(x, 25, 386 - x, 17, FONT_BOLD, COL_TEXT, T(title));
        ui_text_wrap(14, 25 + h + 12, 372, 10, FONT_REG, COL_SOFT, T(S_UPD_NOTE));
        return;
    }
    if (p == UPD_DONE) {
        snprintf(buf, sizeof(buf), T(S_UPD_DONE), m->version);
        ui_icon(ICON_CHECK, 24, 35, 18, COL_OK);
        ui_text(40, 25, 17, FONT_BOLD, COL_TEXT, buf);
        ui_text_wrap(14, 58, 372, 10, FONT_REG, COL_SOFT, T(envIsHomebrew() ? S_UPD_DONE_3DSX : S_UPD_DONE_CIA));
        return;
    }
    snprintf(buf, sizeof(buf), T(S_UPD_NEW), m->version);
    ui_text(14, 25, 17, FONT_BOLD, COL_TEXT, buf);
    format_mb1(size, sizeof(size), update_size());
    snprintf(buf, sizeof(buf), T(S_UPD_HAVE), APP_VERSION, size);
    ui_text(14, 50, 9.5f, FONT_REG, COL_MUTED, buf);
    if (p == UPD_FAILED) {   /* what went wrong, and the way by hand: the releases page */
        const UpdError e = update_error();
        if (e == UPD_ERR_SPACE) {
            char need[24];
            format_mb1(need, sizeof(need), update_size() + 8u * 1024 * 1024);
            snprintf(buf, sizeof(buf), T(S_UPD_ERR_SPACE), need);
        } else if (e == UPD_ERR_INSTALL)
            snprintf(buf, sizeof(buf), T(S_UPD_ERR_INSTALL), (unsigned long)update_result());
        else
            snprintf(buf, sizeof(buf), "%s", T(e == UPD_ERR_CHECK ? S_UPD_ERR_CHECK : e == UPD_ERR_SERVER ? S_UPD_ERR_SERVER : S_UPD_ERR_NET));
        const float th = ui_text_wrap_height(334, 10, FONT_REG, buf), ch = th + 18;
        ui_card(14, 72, 372, ch, 8, COL_ERR_BG);
        ui_icon(ICON_WARN, 30, 72 + ch / 2, 14, COL_ERR);
        ui_text_wrap(46, 81, 334, 10, FONT_REG, COL_ERR, buf);
        if (!g_updQrOk) {
            u8 tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(4)];
            g_updQrOk = qrcodegen_encodeText(UPD_RELEASES_URL, tmp, g_updQr, qrcodegen_Ecc_MEDIUM, 1, 4, qrcodegen_Mask_AUTO, true) ? 1 : -1;
        }
        const float box = 96, by = 72 + ch + 10;
        if (g_updQrOk > 0 && by + box <= SCREEN_H - 6) {
            ui_rrect(14, by, box, box, 8, COL_WHITE);
            const int n = qrcodegen_getSize(g_updQr);
            const float mod = (float)(int)((box - 10) / n), q = 14 + (box - mod * n) / 2, qy = by + (box - mod * n) / 2;
            for (int y = 0; y < n; y++)
                for (int x = 0; x < n; x++)
                    if (qrcodegen_getModule(g_updQr, x, y))
                        ui_rect(q + x * mod, qy + y * mod, mod, mod, COL_BG);
            ui_text_wrap(122, by + 4, 264, 9.5f, FONT_REG, COL_SOFT, T(S_UPD_MANUAL));
            ui_text_wrap(122, by + box - 22, 264, 9, FONT_REG, COL_MUTED, "github.com/BolgarMaxym97/3ds-recorder/releases");
        }
        return;
    }
    const int n = update_lines(a, lines);
    if (!n)
        return;
    ui_text(14, 74, 10, FONT_BOLD, COL_TEXT, T(S_UPD_WHATS_NEW));
    float y = 94;
    for (int i = 0; i < n && y < SCREEN_H - 20; i++) {
        ui_circle(19, y + 7, 2, COL_OK_FILL);
        const int left = (int)((SCREEN_H - 8 - y) / (9.5f * 1.3f));
        y += ui_text_wrap_lines(28, y, 358, 9.5f, FONT_REG, COL_SOFT, lines[i], left < 1 ? 1 : left) + 5;
    }
}

static void draw_uninstalled_top(App *a)
{
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, "3DS Recorder");
    ui_text(14, 25, 17, FONT_BOLD, a->uninstallOk ? COL_TEXT : COL_WARN, T(a->uninstallOk ? S_UN_DONE : S_UN_PARTIAL));
    ui_text_wrap(14, 58, 372, 10, FONT_REG, COL_SOFT, T(a->uninstallOk ? S_UN_DONE_BODY : S_UN_PARTIAL_BODY));
}

/* yyyymmdd_hhmmss -> "03.11 · 17:26" / "Nov 3 · 17:26" (the gallery list) */
static void format_short(char *buf, size_t cap, const char *name)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    char date[24];
    if (strncmp(name, "00000000_", 9) == 0)
        snprintf(buf, cap, "%s", T(S_GAL_NO_DATE));
    else if (sscanf(name, "%4d%2d%2d_%2d%2d", &y, &mo, &d, &h, &mi) != 5 || mo < 1 || mo > 12)
        snprintf(buf, cap, "%s", name);
    else
        snprintf(buf, cap, "%s · %02d:%02d", i18n_date(y, mo, d, false, date, sizeof(date)), h, mi);
}

/* 125000 ms -> "02:05", over an hour "1:02:05"; "≈ " when estimated */
static void format_duration(char *buf, size_t cap, const GalItem *it)
{
    const u32 t = it->durationMs / 1000;
    const char *about = it->ended ? "" : "≈ ";
    if (t >= 3600)
        snprintf(buf, cap, "%s%lu:%02lu:%02lu", about, (unsigned long)(t / 3600), (unsigned long)(t / 60 % 60),
                 (unsigned long)(t % 60));
    else
        snprintf(buf, cap, "%s%02lu:%02lu", about, (unsigned long)(t / 60), (unsigned long)(t % 60));
}

/* Copies a decoded preview into its texture: only after C3D_FrameBegin, when the GPU is done
   with the last frame's use of it. */
static void upload(C3D_Tex *tex, const u16 *px, size_t bytes)
{
    memcpy(tex->data, px, bytes);
    C3D_TexFlush(tex);
}

static void frame_box(float x, float y, float w, float h, C3D_Tex *tex, float srcW, bool ready, bool failed)
{
    if (ready) {
        ui_tex(tex, srcW, 240, x, y, w / srcW);
        ui_frame(x, y, w, h, 2, 1, COL_FAINT);
        return;
    }
    ui_rrect(x, y, w, h, 4, COL_SURFACE2);
    if (!failed)
        ui_spinner(x + w / 2, y + h / 2, 8, COL_FAINT);
}

static void draw_gallery_top(App *a)
{
    char buf[96], v[48];
    gal_lock();
    const GalList *l = gal_list();
    const GalPreview *p = gal_preview();
    if (g_galTexOk && p->version != a->galPreviewVersion) {
        a->galPreviewVersion = p->version;
        upload(&g_galTex[0], p->top, GAL_TEX_W * GAL_TEX_H * 2);
        upload(&g_galTex[1], p->bottom, GAL_TEX_W * GAL_TEX_H * 2);
    }
    if (!l->loaded || !l->count) {
        ui_text(14, 13, 15, FONT_BOLD, COL_TEXT, T(S_TILE_GALLERY));
        if (!l->loaded)
            ui_text(14, 40, 10, FONT_REG, COL_MUTED, T(S_GAL_LOADING));
        else {
            char hk[48], hint[96];
            hk_label(hk_mask(a->cfg.hotkey), hk, sizeof(hk));
            snprintf(hint, sizeof(hint), T(S_NO_RECORDINGS_HINT), hk);
            ui_text(14, 40, 11, FONT_BOLD, COL_TEXT, T(S_NO_RECORDINGS));
            ui_text(14, 58, 9, FONT_REG, COL_MUTED, hint);
        }
        gal_unlock();
        return;
    }
    const GalItem *it = &l->items[a->galSel];
    const bool mine = strcmp(p->name, it->name) == 0 && g_galTexOk;
    const bool failed = mine && !p->ok;
    if (it->info && it->bottomOnly)   /* the bottom screen in the top one's place */
        frame_box(27, 14, 120, 90, &g_galTex[1], 320, mine && p->hasBottom, failed || (mine && !p->hasBottom));
    else {
        frame_box(12, 14, 150, 90, &g_galTex[0], 400, mine && p->ok, failed);
        if (!it->info || it->both)
            frame_box(27, 112, 120, 90, &g_galTex[1], 320, mine && p->hasBottom, failed || (mine && !p->hasBottom));
    }
    if (failed)
        ui_text_center(87, 54, 9, FONT_REG, COL_MUTED, T(S_UNREADABLE));

    const float x = 176, w = (388 - x - 6) / 2;
    {   /* "Recording 2 of 6 · 445 MB in all" (the filter's), or the clips being saved */
        const int nv = gal_vis(l, a->galFilter);
        char nth[64], tot[48];
        snprintf(nth, sizeof(nth), T(a->galFilter == GF_ALL ? S_GAL_NTH_ALL : a->galFilter == GF_SHOTS ? S_GAL_NTH_SHOT : S_GAL_NTH),
                 vis_pos(nv, a->galSel) + 1, nv);
        format_gb(v, sizeof(v), (u32)(l->bytes >> 20));
        snprintf(tot, sizeof(tot), T(S_GAL_TOTAL), v);
        char line[192];
        if (!clips_text(line, sizeof(line)))
            snprintf(line, sizeof(line), "%s · %s", nth, tot);
        ui_text_fit(x, 13, 388 - x, 9, FONT_REG, COL_MUTED, line);
    }
    format_name(buf, sizeof(buf), it->stamp);
    ui_text(x, 26, 13, FONT_BOLD, COL_TEXT, buf);
    ui_text(x, 45, 8, FONT_REG, COL_FAINT, it->kind == GAL_REC || it->kind == GAL_SHOT ? it->name : LUMA_SHOTS_FS);
    format_gb(v, sizeof(v), (u32)(it->bytes >> 20));
    if (gal_is_shot(it)) { /* a screenshot: whose, how big, which screens */
        char size[24], scr[48];
        format_size(size, sizeof(size), it->bytes);
        stat_card(x, 62, w, T(S_SHOT_SOURCE), T(it->kind == GAL_SHOT ? S_TILE_RECORDER : S_GAL_ROSALINA), NULL);
        stat_card(x + w + 6, 62, w, T(S_SIZE), size, NULL);
        stat_card(x, 118, w * 2 + 6, T(S_SCREENS), it->info && it->readable ? shot_screens(it, scr, sizeof(scr)) : "—", NULL);
        if (it->info && !it->readable)
            ui_text_wrap(x, 176, 212, 9, FONT_REG, COL_WARN, T(S_UNREADABLE));
        float hx = x;
        hx += ui_key_hint(hx, 216, "A", T(S_SHOT_VIEW)) + 10;
        hx += ui_key_hint(hx, 216, "Y", T(S_PH_HINT)) + 10;
        ui_key_hint(hx, 216, "X", T(S_DELETE));
        gal_unlock();
        return;
    }
    if (it->info && it->readable) {
        char dur[24], prof[32], drop[16];
        format_duration(dur, sizeof(dur), it);
        snprintf(prof, sizeof(prof), "%s · %u", T(it->clip ? S_GAL_CLIP : S_PROFILE_STD), (unsigned)it->fps);
        if (it->ended)
            snprintf(drop, sizeof(drop), "%lu", (unsigned long)it->dropped);
        else
            snprintf(drop, sizeof(drop), "—");
        stat_card(x, 62, w, T(S_DURATION), dur, NULL);
        stat_card(x + w + 6, 62, w, T(S_SIZE), v, NULL);
        stat_card(x, 118, w, T(S_PROFILE), prof, NULL);
        stat_card(x + w + 6, 118, w, T(S_DROPPED), drop, NULL);
        snprintf(buf, sizeof(buf), "%s · %s%s%s", T(it->audio ? S_WITH_SOUND : S_NO_SOUND),
                 T(it->both ? S_BOTH_SCREENS : it->bottomOnly ? S_BOTTOM_SCREEN : S_TOP_SCREEN), it->inputs ? " · " : "",
                 it->inputs ? T(S_WITH_BUTTONS) : "");
        ui_text(x, 176, 9, FONT_REG, COL_SOFT, buf);
        if (!it->ended) { /* cut off (power, a crash): hard to miss */
            ui_card(x, 188, 212, 25, 6, COL_WARN_BG);
            ui_icon(ICON_WARN, x + 12, 200.5f, 12, COL_WARN_FILL);
            ui_text_wrap(x + 24, 191, 184, 8.5f, FONT_BOLD, COL_WARN, T(S_NOT_CLOSED));
        } else if (it->durationMs > 10 * 60 * 1000 || (!a->cfg.convertAuto && prepare_state(it->name, NULL) != PS_READY)) {
            /* a long one, or one left as .r3d: the converter on a computer is quicker */
            ui_card(x, 188, 212, 25, 6, COL_INFO_BG);
            ui_icon(ICON_INFO, x + 12, 200.5f, 11, COL_INFO);
            ui_text_wrap_lines(x + 24, 190, 184, 8, FONT_REG, COL_INFO, T(S_GAL_FASTER), 2);
        }
    } else if (it->info) {
        stat_card(x, 62, w, T(S_SIZE), v, NULL);
        ui_text_wrap(x, 120, 212, 9, FONT_REG, COL_WARN, T(S_UNREADABLE));
    } else {
        stat_card(x, 62, w, T(S_SIZE), v, NULL);
        ui_spinner(x + w + 6 + w / 2, 87, 8, COL_FAINT);
    }
    float hx = x;
    hx += ui_key_hint(hx, 216, "A", T(S_PLAY)) + 10;
    hx += ui_key_hint(hx, 216, "Y", T(S_PH_HINT)) + 10;
    ui_key_hint(hx, 216, "X", T(S_DELETE));
    gal_unlock();
}

static void format_clock(char *buf, size_t cap, u32 ms)
{
    const u32 t = ms / 1000;
    if (t >= 3600)
        snprintf(buf, cap, "%lu:%02lu:%02lu", (unsigned long)(t / 3600), (unsigned long)(t / 60 % 60), (unsigned long)(t % 60));
    else
        snprintf(buf, cap, "%02lu:%02lu", (unsigned long)(t / 60), (unsigned long)(t % 60));
}

static bool player_controls(const App *a)
{
    return player_paused() || player_ended() || a->frame < a->playerShowUntil;
}

static void draw_player_top(App *a)
{
    const int shown = g_plTexOk ? player_present(&g_plTex[0], &g_plTex[1]) : 0;
    ui_rect(0, 0, TOP_W, SCREEN_H, RGBA(0, 0, 0, 0xFF));
    if (shown & 1)
        ui_tex_screen(&g_plTex[0], 400, 200, 120);
    else if (player_bottom_only())
        ui_text_center(200, 110, 10, FONT_REG, COL_FAINT, T(S_PL_BOTTOM_ONLY));
    else
        ui_spinner(200, 120, 14, COL_FAINT);
    InputState in;
    if (g_plInputs && (shown & 1) && player_input(&in))
        draw_inputs_top(&in);
    if (player_controls(a) && player_file_audio() && !player_has_audio())
        ui_text(12, 14, 9, FONT_BOLD, COL_WARN, T(S_PL_NO_DSP));
    if (player_controls(a)) {
        char now[16], total[16], buf[40];
        format_clock(now, sizeof(now), player_time_ms());
        format_clock(total, sizeof(total), player_duration_ms());
        snprintf(buf, sizeof(buf), "%s / %s", now, total);
        const float w = ui_text_width(10, FONT_BOLD, buf) + 20;
        ui_rrect(386 - w, 10, w, 22, 11, RGBA(0x0A, 0x0C, 0x10, 0xC8));
        ui_text(386 - w + 10, 14, 10, FONT_BOLD, COL_TEXT, buf);
    }
}

/* one step of the way to the phone: a number (a check when done, ! when it went wrong), its name,
   what it is at on the right */
static void phone_step(float x, float y, float w, int n, int state, const char *label, const char *value)
{
    /* state: 0 waiting, 1 now, 2 done, 3 failed (the console's MP4: the phone gets the .r3d) */
    ui_rrect(x, y, w, 24, 6, state == 1 ? COL_SURFACE2 : COL_SURFACE);
    const u32 dot = state == 2 ? COL_OK_FILL : state == 3 ? COL_WARN_FILL : state == 1 ? COL_TEXT : COL_SURFACE2;
    ui_circle(x + 13, y + 12, 7.5f, dot);
    if (state == 2)
        ui_icon(ICON_CHECK, x + 13, y + 12, 10, COL_BG);
    else {
        char num[4];
        snprintf(num, sizeof(num), state == 3 ? "!" : "%d", n);
        ui_text_center(x + 13, y + 6.5f, 8, FONT_BOLD, state ? COL_BG : COL_MUTED, num);
    }
    ui_text_fit(x + 26, y + 6, w - 32 - (value ? ui_text_width(8.5f, FONT_BOLD, value) : 0), 9, FONT_BOLD,
                state ? COL_TEXT : COL_MUTED, label);
    if (value)
        ui_text_right(x + w - 7, y + 6.5f, 8.5f, FONT_BOLD, state == 1 ? COL_TEXT : COL_MUTED, value);
}

static void draw_phone_top(App *a)
{
    ServerStats ss;
    server_stats(&ss);
    if (ss.state != SRV_RUNNING) { /* no Wi-Fi: say so, and offer the computer's way */
        const bool wifi = ss.state == SRV_NO_WIFI;
        ui_rrect(14, 18, 34, 34, 10, COL_SURFACE2);
        ui_icon(ICON_WARN, 31, 35, 18, COL_WARN_FILL);
        ui_text_wrap_lines(14, 60, 246, 15, FONT_BOLD, COL_TEXT, T(wifi ? S_PH_NO_WIFI : S_PH_FAILED), 2);
        ui_text_wrap_lines(14, 100, 246, 9.5f, FONT_REG, COL_SOFT, T(wifi ? S_PH_NO_WIFI_BODY : S_PH_FAILED_BODY), 7);
        ui_rect(276, 18, 1, 200, COL_SURFACE2);
        ui_text_center(336, 20, 8, FONT_BOLD, COL_DIM, T(S_PH_COMPUTER));
        draw_url_qr(CONVERTER_URL, 290, 36, 92);
        ui_text_center(336, 134, 8, FONT_REG, COL_MUTED, "bolgarmaxym97.github.io");
        ui_text_center(336, 145, 8, FONT_REG, COL_MUTED, "/3ds-recorder");
        ui_text_wrap_lines(286, 162, 100, 8, FONT_REG, COL_DIM, T(S_PH_COMPUTER_BODY), 5);
        ui_key_hint(14, 216, "A", T(S_PH_RETRY));
        return;
    }
    /* the code: white card, dark modules, quiet zone of 2 modules */
    const float box = 160, bx = 14, by = 40;
    ui_rrect(bx, by, box, box, 10, COL_WHITE);
    if (g_qrOk) {
        const int n = qrcodegen_getSize(g_qr);
        const float m = (float)(int)((box - 16) / n), q = bx + (box - m * n) / 2, qy = by + (box - m * n) / 2;
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++)
                if (qrcodegen_getModule(g_qr, x, y))
                    ui_rect(q + x * m, qy + y * m, m, m, COL_BG);
    }
    const float x = 188, w = 198;
    ui_text_fit(x, 16, w, 8, FONT_BOLD, COL_DIM, T(S_PH_EYEBROW));
    const float h = ui_text_wrap_lines(x, 28, w, 12, FONT_BOLD, COL_TEXT, T(S_PH_TITLE), 2);
    if (a->phoneShot[0][0]) { /* a screenshot: no MP4 to wait for; the phone, then the picture */
        const bool live = ss.connections > 0 || (u32)osGetTime() - ss.lastActivityMs < 5000;
        const bool sent = ss.file[0] && ss.fileSize && ss.fileDone >= ss.fileSize;
        const float y = 28 + h + 8;
        phone_step(x, y, w, 1, live || sent ? 2 : 1, T(live || sent ? S_PH_CONNECTED : S_PH_WAITING), NULL);
        phone_step(x, y + 28, w, 2, sent ? 2 : live ? 1 : 0, T(sent ? S_PH_READY : S_PH_SENDING), NULL);
        ui_text_wrap_lines(x, y + 60, w, 8.5f, FONT_REG, COL_MUTED, T(S_PH_SHOT_BODY), 5);
        return;
    }
    /* the three steps: the console's MP4, the phone, the sending */
    int pm = -1;
    const PrepareState ps = prepare_state(a->phoneName, &pm);
    const bool preparing = ps == PS_NONE || ps == PS_QUEUED || ps == PS_WORKING;
    const bool live = ss.connections > 0 || (u32)osGetTime() - ss.lastActivityMs < 5000;
    const bool sending = ss.file[0] && ss.fileSize, all = sending && ss.fileDone >= ss.fileSize;
    char v1[16] = "", v3[16] = "";
    if (preparing)
        snprintf(v1, sizeof(v1), "%d%%", pm > 0 ? pm / 10 : 0);
    if (sending && !all)
        snprintf(v3, sizeof(v3), "%d%%", (int)((ss.fileDone > ss.fileSize ? ss.fileSize : ss.fileDone) * 100 / ss.fileSize));
    float y = 28 + h + 8;
    phone_step(x, y, w, 1, preparing ? 1 : ps == PS_FAILED ? 3 : 2, T(ps == PS_FAILED ? S_GAL_PREP_FAILED : S_PH_PREPARING),
               v1[0] ? v1 : NULL);
    phone_step(x, y + 28, w, 2, live ? 2 : preparing ? 0 : 1, T(live ? S_PH_CONNECTED : S_PH_WAITING), NULL);
    phone_step(x, y + 56, w, 3, all ? 2 : sending ? 1 : 0, T(all ? S_PH_READY : S_PH_SENDING), v3[0] ? v3 : NULL);
    ui_text_wrap_lines(x, y + 88, w, 8.5f, FONT_REG, COL_MUTED, T(preparing ? S_PH_PREP_BODY : S_PH_BODY), 4);
}

static void draw_toast(App *a)
{
    if (!a->msg[0] || a->frame > a->msgUntil || (a->msgImportant && ((a->screen == SCR_LANG && a->langFirst) || a->screen == SCR_GUIDE)))
        return;
    const float h = ui_text_wrap_height(350, 9, FONT_REG, a->msg) + 12;
    ui_rrect(14, 226 - h, 372, h, 7, COL_INFO_BG);
    ui_icon(ICON_INFO, 28, 226 - h + 12, 12, COL_INFO);
    ui_text_wrap(40, 226 - h + 6, 340, 9, FONT_REG, COL_TEXT, a->msg);
}

void app_draw_top(App *a)
{
    ui_base_font(a->screen == SCR_LANG); /* every language's name and preview there, no font to load */
    switch (a->screen) {
    case SCR_PANEL: draw_panel_top(a); break;
    case SCR_FIRSTRUN: draw_firstrun_top(a); break;
    case SCR_HELP: draw_help_top(a); break;
    case SCR_GUIDE: draw_guide_top(a); break;
    case SCR_LANG: draw_lang_top(a); break;
    case SCR_SETTINGS:
    case SCR_SETGROUP: draw_settings_top(a); break;
    case SCR_HOTKEY: draw_hotkey_top(a); break;
    case SCR_GALLERY: draw_gallery_top(a); break;
    case SCR_PLAYER: draw_player_top(a); break;
    case SCR_SHOT: draw_shot_screen(a, 0); break;
    case SCR_PHONE: draw_phone_top(a); break;
    case SCR_UNINSTALL: draw_uninstall_top(a); break;
    case SCR_SDTEST: draw_sdtest_top(a); break;
    case SCR_LED: draw_led_top(a); break;
    case SCR_UPDATE: draw_update_top(a); break;
    case SCR_UNINSTALLED: draw_uninstalled_top(a); break;
    }
    draw_toast(a);
}

/* ------------------------------------------------------------------ bottom screen */

/* Home, bottom screen (Redesign 2.0): the two modes as cards (switch, hotkey, ⚙ to its page),
   then Gallery / Help / Settings, then the keys and the version (or an update to install). */
static void mode_card(Rect r, Rect gear, bool focused, bool gearFocused, u32 tint, u32 tintBg, Icon icon,
                      const char *title, const char *tag, bool on, u32 toggleColor, bool showToggle, bool dim)
{
    ui_card(r.x, r.y, r.w, r.h, 9, COL_SURFACE);
    const u32 ink = dim ? COL_MUTED : COL_TEXT;
    const float my = r.y + r.h / 2;
    ui_rrect(r.x + 7, my - 13, 26, 26, 7, on ? tintBg : COL_SURFACE2);
    ui_icon(icon, r.x + 20, my, 13, on ? tint : COL_MUTED);
    const float tw = ui_text(r.x + 41, r.y + 4, 10.5f, FONT_BOLD, ink, title);
    if (tag)
        ui_text(r.x + 41 + tw + 6, r.y + 6, 8, FONT_BOLD, COL_MUTED, tag);
    ui_rrect(gear.x, gear.y, gear.w, gear.h, 7, COL_SURFACE2);
    ui_icon(ICON_GEAR, gear.x + gear.w / 2, gear.y + gear.h / 2, 14, COL_SOFT);
    if (showToggle)
        ui_toggle_c(r.x + r.w - 42, my - 9, on, toggleColor);
    if (focused)
        focus_ring(r, 9);
    if (gearFocused)
        focus_ring(gear, 7);
}

/* a mode card's second line: under the title */
#define CARD_SUB_Y(r) ((r).y + 22)

static void draw_panel_bottom(App *a)
{
    char buf[96], tag[24];
    const bool running = a->st.running && a->st.state != REC_STATE_EXITED;
    const bool recording = running && a->st.state == REC_STATE_RECORDING;
    const int f = a->focus;

    /* Recorder, or the Stop button while recording */
    const Rect rc = HOME_REC;
    if (recording) {
        const float my = rc.y + rc.h / 2;
        ui_card(rc.x, rc.y, rc.w, rc.h, 9, COL_REC_BG);
        ui_rrect(rc.x + 7, my - 13, 26, 26, 7, COL_REC);
        ui_icon(ICON_STOP, rc.x + 20, my, 13, COL_BG);
        ui_text_fit(rc.x + 41, rc.y + 4, rc.w - 110, 10.5f, FONT_BOLD, COL_TEXT, T(S_TILE_STOP));
        ui_text_fit(rc.x + 41, CARD_SUB_Y(rc), rc.w - 110, 8.5f, FONT_REG, COL_ERR, T(S_TILE_STOP_SUB));
        snprintf(buf, sizeof(buf), "%02lu:%02lu", (unsigned long)(a->st.recSeconds / 60), (unsigned long)(a->st.recSeconds % 60));
        ui_text_right(rc.x + rc.w - 12, my - 8, 13, FONT_BOLD, COL_ERR, buf);
        if (f == 0 || f == FOCUS_REC_GEAR)
            focus_ring(rc, 9);
    } else {
        snprintf(tag, sizeof(tag), "%d fps", a->cfg.fps);
        mode_card(rc, HOME_REC_GEAR, f == 0, f == FOCUS_REC_GEAR, COL_REC, COL_REC_BG, ICON_REC, T(S_TILE_RECORDER), tag,
                  running, COL_REC, true, false);
        if (running)
            hk_chips(rc.x + 41, CARD_SUB_Y(rc) - 1, hk_mask(a->cfg.hotkey), COL_MUTED);
        else
            ui_text_fit(rc.x + 41, CARD_SUB_Y(rc), rc.w - 130, 8.5f, FONT_REG, COL_MUTED, T(S_TILE_RECORDER_OFF_SHORT));
    }

    /* Replay */
    const Rect rr = HOME_REPLAY;
    char len[16];
    replay_len_label(a->cfg.replaySec, len, sizeof(len));
    mode_card(rr, HOME_REPLAY_GEAR, f == FOCUS_REPLAY, f == FOCUS_REPLAY_GEAR, COL_REPLAY, COL_REPLAY_BG, ICON_REPLAY,
              T(S_GAL_CLIP), len, a->cfg.replay, COL_REPLAY, true, recording);
    const u32 clipKey = hk_mask(a->cfg.replayHotkey);
    if (recording)
        ui_text_fit(rr.x + 41, CARD_SUB_Y(rr), rr.w - 130, 8.5f, FONT_REG, COL_MUTED, T(S_REPLAY_PAUSED));
    else if (!a->cfg.replay) {
        char hk[48];
        hk_label(clipKey, hk, sizeof(hk));
        snprintf(buf, sizeof(buf), T(S_TILE_REPLAY_OFF), hk); /* the clip key does nothing while it is off */
        ui_text_fit(rr.x + 41, CARD_SUB_Y(rr), rr.w - 130, 8.5f, FONT_REG, COL_MUTED, buf);
    } else if (!running)
        ui_text_fit(rr.x + 41, CARD_SUB_Y(rr), rr.w - 130, 8.5f, FONT_REG, COL_MUTED, T(S_REPLAY_STARTS));
    else
        hk_chips(rr.x + 41, CARD_SUB_Y(rr) - 1, clipKey, COL_MUTED);

    /* Screenshots (2.1): its switch; any time, recording or not */
    const Rect rs = HOME_SHOT;
    static const Str SHOT_SCR[3] = {S_BOTH, S_TOP, S_BOTTOM};
    mode_card(rs, HOME_SHOT_GEAR, f == FOCUS_SHOT, f == FOCUS_SHOT_GEAR, COL_SHOT, COL_SHOT_BG, ICON_CAMERA, T(S_SHOTS),
              T(SHOT_SCR[a->cfg.shotScreens % 3]), a->cfg.shots, COL_SHOT, true, false);
    const u32 shotKey = hk_mask(a->cfg.shotHotkey);
    if (!a->cfg.shots) {
        char hk[48];
        hk_label(shotKey, hk, sizeof(hk));
        snprintf(buf, sizeof(buf), T(S_TILE_SHOTS_OFF), hk);
        ui_text_fit(rs.x + 41, CARD_SUB_Y(rs), rs.w - 130, 8.5f, FONT_REG, COL_MUTED, buf);
    } else if (!running)
        ui_text_fit(rs.x + 41, CARD_SUB_Y(rs), rs.w - 130, 8.5f, FONT_REG, COL_MUTED, T(S_REPLAY_STARTS));
    else
        hk_chips(rs.x + 41, CARD_SUB_Y(rs) - 1, shotKey, COL_MUTED);

    /* Gallery, Help, Settings */
    static const Icon icon[3] = {ICON_GRID, ICON_HELP, ICON_SLIDERS};
    const Str title[3] = {S_TILE_GALLERY, S_TILE_HELP, S_TILE_SETTINGS};
    for (int i = 0; i < 3; i++) {
        const Rect t = HOME_TILE[i];
        ui_card(t.x, t.y, t.w, t.h, 10, COL_SURFACE);
        ui_icon(icon[i], t.x + 14, t.y + 13, 14, COL_TEXT);
        ui_text_fit(t.x + 8, t.y + t.h - 27, t.w - 14, 9.5f, FONT_BOLD, COL_TEXT, T(title[i]));
        const char *sub = i == 0 ? (a->files.count ? i18n_recordings(a->files.count, buf, sizeof(buf)) : T(S_NO_RECORDINGS))
                          : i == 1 ? T(S_TILE_HELP_SUB)
                                   : T(S_TILE_SETTINGS_SUB);
        u32 subColor = COL_MUTED;
        if (i == 2 && update_shown()) { /* a newer version: a dot, and it in place of the subtitle */
            ui_circle(t.x + t.w - 11, t.y + 11, 3.5f, COL_OK);
            snprintf(buf, sizeof(buf), T(S_UPD_TILE), update_info()->version);
            sub = buf;
            subColor = COL_OK;
        }
        ui_text_fit(t.x + 8, t.y + t.h - 14, t.w - 14, 8, FONT_REG, subColor, sub);
        if (f == i + 1)
            focus_ring(t, 10);
    }

    /* the keys and the version, or an update to install */
    if (update_shown() && !recording) {
        const Rect u = HOME_FOOT;
        ui_rrect(u.x, u.y, u.w, u.h, 6, COL_OK_BG);
        snprintf(buf, sizeof(buf), T(S_UPD_TILE), update_info()->version);
        ui_text_fit(u.x + 8, u.y + 4, u.w - 110, 8.5f, FONT_BOLD, COL_OK, buf);
        snprintf(buf, sizeof(buf), "%s · %s", APP_VERSION, a->new3ds ? "New 3DS" : "Old 3DS");
        ui_text_right(u.x + u.w - 8, u.y + 4.5f, 8, FONT_REG, COL_MUTED, buf);
        if (f == FOCUS_FOOT)
            focus_ring(u, 6);
        return;
    }
    const float ky = 218;
    ui_key_hint(12, ky, "SELECT", T(S_TILE_HELP));
    const float ew = ui_key_hint_width("START", T(S_EXIT));
    ui_key_hint(308 - ew, ky, "START", T(S_EXIT));
    snprintf(buf, sizeof(buf), "%s%s%s · %s", APP_VERSION, APP_CHANNEL[0] ? " " : "", APP_CHANNEL,
             a->new3ds ? "New 3DS" : "Old 3DS"); /* the version: beta reports name it */
    ui_text_center(160, ky + 3, 8, FONT_REG, COL_DIM, buf);
}

/* A sentence with one button in it ("Hold %s while turning the console on"); returns its height. */
static float btn_line(float x, float y, float w, float px, u32 color, const char *fmt, const char *key)
{
    const char *s = strstr(fmt, "%s");
    char part[200];
    if (!s) /* (a language that left the button out) */
        return ui_text_wrap(x, y, w, px, FONT_REG, color, fmt);
    snprintf(part, sizeof(part), "%.*s", (int)(s - fmt), fmt);
    const float ty = y + (14 - px * 1.3f) / 2;
    float cx = x + ui_text(x, ty, px, FONT_REG, color, part);
    cx += ui_btn(cx + 1, y, key, BTN_NORMAL) + 3;
    ui_text_wrap_lines(cx, ty, x + w - cx, px, FONT_REG, color, s + 2, 2);
    return 14;
}

static void draw_firstrun_bottom(App *a)
{
    if (!a->lumaModules) { /* the Luma option, step by step */
        ui_text(12, 10, 11, FONT_BOLD, COL_TEXT, T(S_FR_LUMA_TITLE));
        static const Str STEP[3] = {S_FR_STEP1, S_FR_STEP2, S_FR_STEP3};
        static const char *const KEY[3] = {"SELECT", NULL, "START"};
        for (int i = 0; i < 3; i++) {
            const float y = 32 + i * 34.0f;
            ui_card(12, y, 296, 30, 7, COL_SURFACE);
            ui_circle(26, y + 15, 7.5f, COL_TEXT);
            char num[4];
            snprintf(num, sizeof(num), "%d", i + 1);
            ui_text_center(26, y + 9.5f, 8, FONT_BOLD, COL_BG, num);
            if (KEY[i])
                btn_line(40, y + 8, 262, 9, COL_SOFT, T(STEP[i]), KEY[i]);
            else
                ui_text_wrap_lines(40, y + (ui_text_wrap_height(262, 9, FONT_REG, T(STEP[i])) > 13 ? 3 : 9), 262, 9,
                                   FONT_REG, COL_SOFT, T(STEP[i]), 2);
        }
        float hx = 12;
        hx += ui_key_hint(hx, 176, "X", T(S_LANGUAGE)) + 12;
        hx += ui_key_hint(hx, 176, "B", T(S_LATER)) + 12;
        ui_key_hint(hx, 176, "START", T(S_EXIT));
        button(FR_LATER, T(S_LATER), 0, a->focus == 0);
        button(FR_START, T(S_START), 3, false);
        return;
    }
    ui_text(12, 12, 11, FONT_BOLD, COL_TEXT, T(S_FR_START_TITLE));
    const float h = ui_text_wrap(12, 32, 296, 10, FONT_REG, COL_SOFT, T(S_FR_START_BODY));
    ui_card(12, 32 + h + 4, 296, 24, 7, COL_SURFACE);
    ui_circle(25, 32 + h + 16, 5, COL_LED_BLUE);
    ui_text(36, 32 + h + 9.5f, 9, FONT_REG, COL_MUTED, T(S_FR_LED));
    float hx = 12;
    hx += ui_key_hint(hx, 176, "X", T(S_LANGUAGE)) + 12;
    ui_key_hint(hx, 176, "START", T(S_EXIT));
    button(FR_LATER, T(S_LATER), 0, a->focus == 0);
    button(FR_START, T(S_START), 1, a->focus == 1);
}

static void draw_help_bottom(App *a)
{
    navbar(T(S_HELP_TITLE));
    const int n = help_count();
    for (int i = 0; i < n; i++) {
        Rect r = help_row(i);
        if (r.y < HELP_TOP - 2 || r.y > 240) /* above the list (under the bar) or below the screen */
            continue;
        char num[12];
        snprintf(num, sizeof(num), "%d", i + 1);
        const bool support = i == HELP_SUPPORT;
        const float by = r.y + (r.h - 17) / 2;
        if (i == a->helpTopic)
            ui_rrect(r.x, r.y, r.w, r.h, 7, COL_SURFACE);
        ui_rrect(r.x + 7, by, 17, 17, 4, support ? COL_ACCENT : COL_SURFACE2);
        ui_text_center(r.x + 15.5f, by + 2, 8, FONT_BOLD, support ? COL_BG : COL_SOFT, num);
        ui_text(r.x + 32, by + 1, 10, FONT_BOLD, COL_TEXT, T(support ? S_H_SUPPORT : HELP_TITLE[i]));
        if (i == a->helpTopic)
            focus_ring(r, 7);
    }
    const float max = help_scroll_max();
    if (max > 0) { /* a scroll bar on the right, as in the language list */
        const float h = HELP_VIEW - 4, thumb = h * HELP_VIEW / (HELP_VIEW + max);
        ui_rrect(313, HELP_TOP, 3, h, 1.5f, COL_SURFACE);
        ui_rrect(313, HELP_TOP + (h - thumb) * g_helpScroll / max, 3, thumb, 1.5f, COL_SOFT);
    }
}

static void settings_header(const char *title)
{
    ui_rrect(SET_BACK.x, SET_BACK.y, SET_BACK.w, SET_BACK.h, 6, COL_SURFACE);
    ui_icon(ICON_BACK, SET_BACK.x + 10.5f, SET_BACK.y + 10.5f, 12, COL_TEXT);
    ui_text(38, 8, 11, FONT_BOLD, COL_TEXT, title);
}

static const Str GROUP_NAME[GRP_COUNT] = {S_TILE_RECORDER, S_GAL_CLIP, S_SHOTS, S_LED, S_GRP_APP, S_LANGUAGE};

static const char *group_name(int group)
{
    return group == GRP_LANG ? language_label() : T(GROUP_NAME[group]);
}

/* what a group holds now, one line under its name */
static void group_summary(const App *a, int grp, char *buf, size_t cap)
{
    static const Str SCREENS[3] = {S_BOTH, S_TOP, S_BOTTOM};
    char hk[48];
    switch (grp) {
    case GRP_RECORDING:
        hk_label(hk_mask(a->cfg.hotkey), hk, sizeof(hk));
        snprintf(buf, cap, "%d fps · %s · %s · %s · %s%s%s", a->cfg.fps, T(SCREENS[a->cfg.screens]),
                 T(a->cfg.lossless ? S_Q_LOSSLESS : S_Q_AUTO), T(a->cfg.audio ? S_SOUND_ON : S_SOUND_OFF), hk,
                 a->cfg.autostart ? " · " : "", a->cfg.autostart ? T(S_AUTOSTART) : "");
        break;
    case GRP_REPLAY: {
        char len[16];
        hk_label(hk_mask(a->cfg.replayHotkey), hk, sizeof(hk));
        snprintf(buf, cap, "%s · %s · %s", T(a->cfg.replay ? S_FR_ON : S_FR_OFF),
                 replay_len_label(a->cfg.replaySec, len, sizeof(len)), hk);
        break;
    }
    case GRP_SHOTS:
        hk_label(hk_mask(a->cfg.shotHotkey), hk, sizeof(hk));
        snprintf(buf, cap, "%s · %s · %s", T(a->cfg.shots ? S_FR_ON : S_FR_OFF), T(SCREENS[a->cfg.shotScreens % 3]), hk);
        break;
    case GRP_LEDS: { /* the preset, or "Custom" */
        static const Str PRESET[3] = {S_LED_DEFAULT, S_LED_SUBTLE, S_LED_OFF};
        int lit = 0;
        for (int i = 0; i < LED_EV_COUNT; i++)
            lit += a->cfg.ledEv[i].on;
        const int k = led_preset_now(a);
        snprintf(buf, cap, T(S_LED_SUMMARY), T(k >= 0 ? PRESET[k] : S_LED_CUSTOM), lit, LED_EV_COUNT);
        break;
    }
    case GRP_APP:
        snprintf(buf, cap, "%s: %s", T(S_CONVERT), T(a->cfg.convertAuto ? S_CONVERT_AUTO : S_CONVERT_MANUAL));
        break;
    default:
        snprintf(buf, cap, "%s", LANGS[a->cfg.lang].name);
    }
}

static void draw_settings_bottom(App *a)
{
    char sum[128];
    settings_header(T(S_SETTINGS));
    static const Icon ICON[GRP_LANG] = {ICON_REC, ICON_REPLAY, ICON_CAMERA, ICON_LED, ICON_PHONE};
    const u32 tint[GRP_LANG] = {COL_REC, COL_REPLAY, COL_SHOT, COL_TEXT, COL_TEXT},
              tintBg[GRP_LANG] = {COL_REC_BG, COL_REPLAY_BG, COL_SHOT_BG, COL_SURFACE2, COL_SURFACE2};
    for (int i = 0; i < GRP_COUNT; i++) {
        const Rect c = grp_card(i);
        ui_card(c.x, c.y, c.w, c.h, 8, COL_SURFACE);
        const float x = c.x + 36;
        const float my = c.y + c.h / 2;
        ui_rrect(c.x + 8, my - 10, 20, 20, 6, i == GRP_LANG ? COL_SURFACE2 : tintBg[i]);
        if (i == GRP_LANG)
            ui_flag_sized(c.x + 10, my - 16 * 13 / 21.0f / 2, 16, a->cfg.lang);
        else
            ui_icon(ICON[i], c.x + 18, my, 12, tint[i]);
        ui_text(x, c.y + 2, 10, FONT_BOLD, COL_TEXT, group_name(i));
        group_summary(a, i, sum, sizeof(sum));
        if (i == GRP_APP && update_shown()) {   /* an update waits in here */
            snprintf(sum, sizeof(sum), T(S_UPD_TILE), update_info()->version);
            ui_circle(x + 3, c.y + 21.5f, 3, COL_OK_FILL);
            ui_text_fit(x + 10, c.y + 16, c.w - 66, 8.5f, FONT_BOLD, COL_OK, sum);
        } else
            ui_text_fit(x, c.y + 16, c.w - 56, 8.5f, FONT_REG, COL_MUTED, sum);
        ui_icon(ICON_NEXT, c.x + c.w - 12, c.y + c.h / 2, 11, COL_MUTED);
        if (a->focus == i)
            focus_ring(c, 8);
    }
}

static void draw_setgroup_bottom(App *a)
{
    static const Str NAME[ROW_COUNT] = {
        [ROW_FPS] = S_FPS,           [ROW_SCREENS] = S_SCREENS, [ROW_BOTTOM_FPS] = S_BOTTOM_FPS, [ROW_QUALITY] = S_QUALITY,
        [ROW_SOUND] = S_SOUND,       [ROW_HOTKEY] = S_HK_REC_ROW,   [ROW_LED] = S_LED,               [ROW_AUTOSTART] = S_AUTOSTART,
        [ROW_CONVERT] = S_CONVERT,   [ROW_LID] = S_LID_WORK,    [ROW_STATS] = S_STATS,           [ROW_UNINSTALL] = S_UNINSTALL_ROW,
        [ROW_MAIN_SCREEN] = S_MAIN_SCREEN, [ROW_REPLAY_LEN] = S_REPLAY_LEN, [ROW_INPUTS] = S_INPUTS,
        [ROW_MP4_INPUTS] = S_MP4_INPUTS,   [ROW_SDTEST] = S_SDTEST, [ROW_UPDATES] = S_UPDATES,
        [ROW_REPLAY] = S_GAL_CLIP,         [ROW_REPLAY_HOTKEY] = S_HK_CLIP_ROW,
        [ROW_SHOTS] = S_SHOTS,             [ROW_SHOT_HOTKEY] = S_HK_SHOT_ROW, [ROW_SHOT_SCREENS] = S_SCREENS,
        [ROW_GAL_DAYS] = S_GAL_DAYS,       [ROW_REC_FROM_REPLAY] = S_REC_FROM_REPLAY,
    };
    settings_header(group_name(a->setGroup));
    /* the page's mode on the right of the title: its switch (Recorder: the module, Replay) */
    if (a->setGroup == GRP_RECORDING) /* (Replay's switch is its first row) */
        ui_toggle_c(SET_MODE.x, SET_MODE.y, a->st.running && a->st.state != REC_STATE_EXITED, COL_REC);
    const int n = GROUP_N[a->setGroup], top = group_top(n, a->focus), shown = n < GROUP_VIEW ? n : GROUP_VIEW;
    /* a switch's colour: the page's role (red recording, teal Replay), green elsewhere */
    const u32 onColor = a->setGroup == GRP_RECORDING ? COL_REC : a->setGroup == GRP_REPLAY ? COL_REPLAY
                        : a->setGroup == GRP_SHOTS                                   ? COL_SHOT
                                                                                     : COL_OK_FILL;
    if (n > GROUP_VIEW) { /* a scroll bar on the right */
        const float h = GROUP_VIEW * 28.0f - 3, thumb = h * GROUP_VIEW / n;
        ui_rrect(313, 34, 3, h, 1.5f, COL_SURFACE);
        ui_rrect(313, 34 + (h - thumb) * top / (n - GROUP_VIEW), 3, thumb, 1.5f, COL_SOFT);
    }
    for (int i = top; i < top + shown; i++) {
        const int r = GROUP_ROWS[a->setGroup][i];
        const Rect row = set_row_n(i - top, shown);
        const bool off = ((r == ROW_BOTTOM_FPS || r == ROW_MAIN_SCREEN) && !bottom_fps_on(a)) ||
                         (r == ROW_REC_FROM_REPLAY && !a->cfg.replay);   /* (it only works with Replay on) */
        if (r != ROW_UNINSTALL)
            ui_card(row.x, row.y, row.w, row.h, 6, COL_SURFACE);
        const Str name = r == ROW_BOTTOM_FPS && a->cfg.mainBottom ? S_TOP_FPS : NAME[r];   /* the second screen's rate */
        ui_text(row.x + 9, row.y + 7, 9.5f, FONT_BOLD, r == ROW_UNINSTALL ? COL_ERR : off ? COL_FAINT : COL_TEXT, T(name));
        Seg g;
        if (row_seg(a, r, &g)) {
            Rect opt[5] = {{0}};
            seg_layout(row, g.labels, g.n, opt);
            ui_rrect(opt[0].x - 2, opt[0].y - 1, opt[g.n - 1].x + opt[g.n - 1].w - opt[0].x + 4, opt[0].h + 2, 4, COL_BG);
            for (int k = 0; k < g.n; k++) {
                const bool sel = k == g.sel;
                if (sel)
                    ui_rrect(opt[k].x, opt[k].y, opt[k].w, opt[k].h, 3, off ? COL_SURFACE2 : COL_TEXT);
                ui_text_center(opt[k].x + opt[k].w / 2, opt[k].y + 4, 9, FONT_BOLD,
                               off ? COL_FAINT : sel ? COL_BG : COL_MUTED, g.labels[k]);
            }
        } else if (r == ROW_BOTTOM_FPS || r == ROW_REPLAY_LEN) {
            char v[16];
            const char *label = r == ROW_BOTTOM_FPS ? bottom_fps_label(a, v, sizeof(v)) : replay_len_label(a->cfg.replaySec, v, sizeof(v));
            const u32 col = off ? COL_FAINT : COL_TEXT;
            const float rx = row.x + row.w - 22;
            ui_text_right(rx, row.y + 7, 9.5f, FONT_BOLD, col, label);
            ui_icon(ICON_BACK, rx - ui_text_width(9.5f, FONT_BOLD, label) - 10, row.y + row.h / 2, 9, off ? COL_FAINT : COL_MUTED);
            ui_icon(ICON_NEXT, row.x + row.w - 11, row.y + row.h / 2, 9, off ? COL_FAINT : COL_MUTED);
        } else if (r == ROW_SOUND || r == ROW_AUTOSTART || r == ROW_LID || r == ROW_STATS || r == ROW_INPUTS ||
                   r == ROW_MP4_INPUTS || r == ROW_REPLAY || r == ROW_SHOTS || r == ROW_GAL_DAYS || r == ROW_REC_FROM_REPLAY)
            ui_toggle_c(row.x + row.w - 38, row.y + (row.h - 18) / 2,
                        r == ROW_SOUND ? a->cfg.audio : r == ROW_AUTOSTART ? a->cfg.autostart
                                                     : r == ROW_LID      ? a->cfg.lidWork
                                                     : r == ROW_INPUTS   ? a->cfg.inputs
                                                     : r == ROW_MP4_INPUTS ? a->cfg.mp4Inputs
                                                     : r == ROW_REPLAY   ? a->cfg.replay
                                                     : r == ROW_SHOTS    ? a->cfg.shots
                                                     : r == ROW_GAL_DAYS ? a->cfg.galDays
                                                     : r == ROW_REC_FROM_REPLAY ? a->cfg.recFromReplay
                                                                         : a->cfg.stats,
                        off ? COL_FAINT : onColor);
        else if (r == ROW_HOTKEY || r == ROW_REPLAY_HOTKEY || r == ROW_SHOT_HOTKEY) {
            const u32 m = hk_mask(r == ROW_HOTKEY ? a->cfg.hotkey : r == ROW_REPLAY_HOTKEY ? a->cfg.replayHotkey : a->cfg.shotHotkey);
            hk_chips(row.x + row.w - 20 - hk_chips_width(m), row.y + (row.h - 14) / 2, m, COL_MUTED);
            ui_icon(ICON_NEXT, row.x + row.w - 9, row.y + row.h / 2, 10, COL_MUTED);
        } else if (r == ROW_UPDATES) {
            /* the version there is: the new one in green with a dot, else this one */
            const bool fresh = update_shown();
            const char *v = fresh ? update_info()->version : APP_VERSION;
            const float vw = ui_text_right(row.x + row.w - 20, row.y + 7, 9.5f, FONT_BOLD, fresh ? COL_OK : COL_MUTED, v);
            if (fresh)
                ui_circle(row.x + row.w - 28 - vw, row.y + row.h / 2, 3, COL_OK_FILL);
            ui_icon(ICON_NEXT, row.x + row.w - 9, row.y + row.h / 2, 10, COL_MUTED);
        } else
            ui_icon(ICON_NEXT, row.x + row.w - 9, row.y + row.h / 2, 10, COL_MUTED);
        if (i == a->focus)
            focus_ring(row, 6);
    }
    if (a->setGroup == GRP_REPLAY) { /* a clip is recorded as the Recorder page says */
        static const Str SCREENS[3] = {S_BOTH, S_TOP, S_BOTTOM};
        char pic[64], line[160];
        snprintf(pic, sizeof(pic), "%d fps · %s · %s", a->cfg.fps, T(SCREENS[a->cfg.screens]),
                 T(a->cfg.audio ? S_SOUND_ON : S_SOUND_OFF));
        snprintf(line, sizeof(line), T(S_REPLAY_PICTURE), pic);
        const Rect last = set_row_n(n, n);
        ui_card(10, last.y + 4, 300, 34, 6, COL_SURFACE);
        ui_text_wrap_lines(19, last.y + 9, 282, 8.5f, FONT_REG, COL_MUTED, line, 2);
    }
    if (a->setGroup == GRP_SHOTS) { /* where they go, and Rosalina's beside them */
        const Rect last = set_row_n(n, n);
        ui_card(10, last.y + 4, 300, 46, 6, COL_SURFACE);
        ui_text_wrap_lines(19, last.y + 9, 282, 8.5f, FONT_REG, COL_MUTED, T(S_SHOTS_NOTE), 3);
    }
}

static void draw_hotkey_bottom(App *a)
{
    const bool review = a->hkReview, cap = a->hkCapture;
    const HkProblem problem = review ? hk_step_problem(a, a->hkCand) : HK_OK;
    ui_text(12, 8, 11, FONT_BOLD, COL_TEXT, T(S_HOTKEY));
    if (g_zlzr) { /* the ZL / ZR preset, a tap (every button is the capture's) */
        const Rect z = HK_PRESET_Z;
        ui_rrect(z.x, z.y, z.w, z.h, 6, COL_SURFACE2);
        float zx = z.x + 5;
        zx += ui_btn(zx, z.y + 2, "ZL", BTN_REC) + 2;
        zx += ui_btn(zx, z.y + 2, "ZR", BTN_REPLAY) + 4;
        ui_text_fit(zx, z.y + 4, z.x + z.w - zx - 4, 8, FONT_BOLD, COL_SOFT, T(S_HK_ZLZR_PRESET));
    } else
        ui_text_right(308, 10, 8, FONT_BOLD, COL_DIM, a->new3ds ? "New 3DS" : "Old 3DS");
    /* the three hotkeys; the one being set in a frame, with what it is doing */
    for (int k = 0; k < HK_STEPS; k++) {
        const bool active = k == a->hkStep;
        const Rect r = hk_row(k);
        const float my = r.y + r.h / 2;
        ui_card(r.x, r.y, r.w, r.h, 8, active && cap ? HK_LOOK[k].bg : COL_SURFACE);
        ui_rrect(r.x + 7, my - 9, 18, 18, 5, HK_LOOK[k].bg);
        ui_icon(HK_LOOK[k].icon, r.x + 16, my, 10, HK_LOOK[k].color);
        const u32 now = hk_of(a, k);
        const char *title = T(HK_LOOK[k].title);
        if (active && cap) {
            char sub[96], was[48];
            hk_label(now, was, sizeof(was));
            if (!review)
                snprintf(sub, sizeof(sub), "%s", T(S_HK_LISTENING));
            else if (problem != HK_OK)
                snprintf(sub, sizeof(sub), "%s", T(S_HK_CANT));
            else
                snprintf(sub, sizeof(sub), T(S_HK_WAS), was);
            ui_text_fit(r.x + 32, r.y + 3, 160, 9, FONT_BOLD, COL_TEXT, title);
            ui_text_fit(r.x + 32, r.y + 15.5f, 170, 8, FONT_REG, review && problem != HK_OK ? COL_WARN : HK_LOOK[k].soft, sub);
            const u32 shownKeys = review ? a->hkCand : now;
            hk_chips(r.x + r.w - 8 - hk_chips_width(shownKeys), my - 7, shownKeys, COL_MUTED);
            focus_ring(r, 8);
        } else {
            ui_text_fit(r.x + 32, my - 6, 170, 9, FONT_BOLD, k == HK_STEP_SHOT && !a->cfg.shots ? COL_MUTED : COL_TEXT, title);
            hk_chips(r.x + r.w - 8 - hk_chips_width(now), my - 7, now, COL_MUTED);
            if (active)
                focus_ring(r, 8);
        }
    }
    /* the rules, the one this combination breaks lit */
    const int hitLine = !review ? -1 : problem == HK_ERR_LR ? 0 : problem == HK_ERR_ROSALINA ? 1
                        : problem == HK_ERR_FACE || problem == HK_ERR_OTHER ? 2 : -1;
    ui_rrect(12, 117, 296, 71, 8, COL_SURFACE);
    ui_icon(ICON_BLOCK, 23, 125, 10, COL_SOFT);
    ui_text(32, 119, 8, FONT_BOLD, COL_SOFT, T(S_HK_NOT_ALLOWED));
    for (int i = 0; i < 3; i++) {
        const float ly = 133 + i * 17.5f;
        if (i == hitLine)
            ui_rrect(16, ly - 1, 288, 16, 4, COL_WARN_BG);
        float x = 21;
        const u32 c = i == hitLine ? COL_WARN : COL_MUTED;
        if (i == 0)
            x += hk_chips(x, ly, HK_L | HK_R, c);
        else if (i == 1)
            x += hk_chips(x, ly, HK_L | HK_DOWN | HK_SELECT, c);
        else
            x += ui_btn(x, ly, "START", BTN_NORMAL);
        ui_text_fit(x + 5, ly + 1.5f, 300 - x - 5, 8.5f, FONT_REG, c, T(i == 0 ? S_HK_RULE_LR : i == 1 ? S_HK_RULE_ROSA : S_HK_RULE_MORE));
    }
    ui_text_fit(12, 189, 296, 8, FONT_REG, COL_MUTED,
                T(!cap ? S_HK_KEYS_BROWSE : !review ? S_HK_KEYS_CAPTURE : problem == HK_OK ? S_HK_KEYS_REVIEW : S_HK_KEYS_RETRY));
    button(HK_BTN[0], T(S_RESET), 0, false);
    if (!cap) {
        button(HK_BTN[1], T(S_BACK), 0, false);
        button(HK_BTN[2], T(S_HK_CHANGE), 1, false);
        return;
    }
    button(HK_BTN[1], T(S_HK_KEEP), 0, false);
    button(HK_BTN[2], T(S_SAVE), review && problem == HK_OK ? 1 : 3, false);
}

static void draw_uninstall_bottom(App *a)
{
    char also[96], gb[24];
    ui_rect(0, 0, BOTTOM_W, SCREEN_H, COL_SCRIM);
    ui_card(12, 30, 296, 178, 10, COL_SURFACE);
    ui_text(24, 42, 12, FONT_BOLD, COL_TEXT, T(S_UN_ASK));
    ui_text_wrap(24, 62, 272, 9, FONT_REG, COL_SOFT, T(S_UN_ASK_BODY));
    format_gb(gb, sizeof(gb), (u32)(a->files.bytes >> 20));
    char n[40];
    snprintf(also, sizeof(also), T(S_UN_ALSO), i18n_recordings(a->files.count, n, sizeof(n)), gb);
    Rect c = UN_CHECK;
    ui_rrect(c.x + 2, c.y + 4, 16, 16, 3, a->deleteRecordings ? COL_ACCENT : COL_TRACK);
    if (a->deleteRecordings)
        ui_icon(ICON_CHECK, c.x + 10, c.y + 12, 12, COL_WHITE);
    ui_text(c.x + 26, c.y + 5, 9, FONT_REG, COL_TEXT, also);
    if (a->focus == 0)
        focus_ring(c, 5);
    button(UN_BTN[0], T(S_CANCEL), 0, a->focus == 1);
    button(UN_BTN[1], T(S_UNINSTALL), 2, a->focus == 2);
}

/* an SD card: its body, the cut corner, the contacts */
static void draw_sd_card(float cx, float cy, u32 col)
{
    const float w = 44, h = 58, x = cx - w / 2, y = cy - h / 2;
    ui_rrect(x, y, w, h, 5, col);
    ui_rect(x + w - 12, y - 1, 13, 11, COL_BG);                      /* the corner cut off */
    for (int i = 0; i < 4; i++)
        ui_rrect(x + 6 + i * 7, y + 6, 4, 10, 1, COL_BG);           /* the contacts */
}

/* what the result suggests changing, S_COUNT for nothing: a card enough with fewer bottom frames
   gets Bottom Screen FPS 10; a slow one 20 fps */
static Str sdtest_fix(const App *a)
{
    if (g_sdt.state != SDT_DONE)
        return S_COUNT;
    const int grade = sdtest_grade(g_sdt.kbPerSec);
    if (grade == 1 && a->cfg.screens == SCREENS_BOTH && (!a->cfg.bottomFps || a->cfg.bottomFps > 10))
        return S_SDT_FIX_BOTTOM;
    if (grade == 0 && a->cfg.fps > 20)
        return S_SDT_FIX_FPS;
    return S_COUNT;
}

static void draw_sdtest_bottom(App *a)
{
    draw_sd_card(160, 80, g_sdt.state == SDT_RUNNING ? COL_TEXT : COL_SURFACE2);
    if (g_sdt.state == SDT_RUNNING) {
        ui_spinner(160, 160, 10, COL_MUTED);
        return;
    }
    const Str fix = sdtest_fix(a);
    if (fix != S_COUNT)
        button(SDT_FIX, T(fix), 1, a->focus == 2);
    button(SDT_BTN[0], T(g_sdt.state == SDT_IDLE ? S_CANCEL : S_BACK), 0, a->focus == 0);
    button(SDT_BTN[1], T(g_sdt.state == SDT_IDLE ? S_START : S_SDT_AGAIN), fix != S_COUNT ? 0 : 1, a->focus == 1);
}

static void draw_update_bottom(App *a)
{
    char buf[96];
    settings_header(T(S_UPDATES));
    const Rect row = set_row(0);
    ui_card(row.x, row.y, row.w, row.h, 6, COL_SURFACE);
    ui_text(row.x + 9, row.y + 7, 9.5f, FONT_BOLD, COL_TEXT, T(S_UPD_AUTO));
    ui_toggle_c(row.x + row.w - 38, row.y + 4, a->cfg.updates, COL_OK_FILL);
    if (a->focus == UF_AUTO)
        focus_ring(row, 6);

    const UpdPhase p = update_phase();
    if (p == UPD_DOWNLOADING || p == UPD_INSTALLING) {
        const float f = update_progress();
        if (p == UPD_DOWNLOADING)
            snprintf(buf, sizeof(buf), T(S_UPD_DOWNLOADING), (unsigned)(f * 100));
        else
            snprintf(buf, sizeof(buf), "%s", T(S_UPD_INSTALLING));
        ui_text(12, 82, 11, FONT_BOLD, COL_TEXT, buf);
        ui_rrect(12, 104, 296, 8, 4, COL_SURFACE2);
        ui_rrect(12, 104, p == UPD_INSTALLING ? 296 : 296 * f, 8, 4, COL_OK_FILL);
        ui_text_wrap(12, 124, 296, 9, FONT_REG, COL_MUTED, T(S_UPD_KEEP_ON));
        if (p == UPD_INSTALLING)
            ui_spinner(160, 172, 9, COL_FAINT);
    } else if (p == UPD_AVAILABLE || p == UPD_FAILED) {
        const Str why = update_block(a);
        if (why != S_COUNT) {
            const float h = ui_text_wrap_height(262, 9.5f, FONT_REG, T(why)) + 14;
            ui_rrect(12, 76, 296, h, 7, COL_WARN_BG);
            ui_icon(ICON_WARN, 27, 76 + h / 2, 13, COL_WARN);
            ui_text_wrap(42, 83, 262, 9.5f, FONT_REG, COL_WARN, T(why));
        }
    } else if (p == UPD_NONE && update_check() == UPD_CHK_RUNNING) {
        ui_spinner(160, 120, 10, COL_FAINT);
    }

    const UpdButton main = update_main_button();
    if (update_later_shown())
        button(UPD_BTN[0], T(S_LATER), 0, a->focus == UF_LATER);
    if (main != UB_NONE) {
        static const Str LABEL[] = {[UB_UPDATE] = S_UPD_UPDATE, [UB_CHECK] = S_UPD_CHECK_NOW, [UB_CANCEL] = S_CANCEL,
                                    [UB_RESTART] = S_UPD_RESTART, [UB_CLOSE] = S_UPD_CLOSE};
        const Str label = main == UB_UPDATE && p == UPD_FAILED ? S_PH_RETRY : LABEL[main];
        const bool blocked = main == UB_UPDATE && update_block(a) != S_COUNT;
        const int style = blocked ? 3 : main == UB_CANCEL || main == UB_CHECK ? 0 : 1;
        button(UPD_BTN[1], T(label), style, a->focus == UF_MAIN);
    }
}

static void draw_uninstalled_bottom(App *a)
{
    (void)a;
    button((Rect){12, 200, 296, 28}, T(S_EXIT), 1, true);
}

/* an item's title: its time under a day's heading, else its date and time */
static void gal_when(const App *a, const GalItem *it, char *buf, size_t cap)
{
    int h = 0, mi = 0;
    if (!shot_day(it->stamp)) /* no date: its number (top_0001) */
        snprintf(buf, cap, "Rosalina %s", it->name);
    else if (a->cfg.galDays && sscanf(it->stamp + 9, "%2d%2d", &h, &mi) == 2)
        snprintf(buf, cap, "%02d:%02d", h, mi);
    else
        format_short(buf, cap, it->stamp);
}

/* the list thumbnail into its texture (when it changed) and on the card */
static void gal_thumb(const GalItem *it, Rect r, int slot)
{
    if (it->thumb && g_galTexOk) {
        if (g_thumbSrc[slot] != it->thumb) {
            upload(&g_thumbTex[slot], it->thumb, GAL_THUMB_W * GAL_THUMB_H * 2);
            g_thumbSrc[slot] = it->thumb;
        }
        ui_tex(&g_thumbTex[slot], GAL_THUMB_DRAWN_W, GAL_THUMB_DRAWN_H, r.x + 4, r.y + 3, 1);
    } else
        ui_rrect(r.x + 4, r.y + 3, GAL_THUMB_DRAWN_W, GAL_THUMB_DRAWN_H, 3, COL_BG);
}

/* a screenshot's screens: "Top + Bottom", "Top", "Bottom" */
static const char *shot_screens(const GalItem *it, char *buf, size_t cap)
{
    const int p = it->parts & 3;
    if (p == 3)
        snprintf(buf, cap, "%s + %s", T(S_TOP), T(S_BOTTOM));
    else
        snprintf(buf, cap, "%s", T(p == 2 ? S_BOTTOM : S_TOP));
    return buf;
}

/* a size in KB under 1 MB (a screenshot: 0.3-0.5 MB) */
static void format_size(char *buf, size_t cap, u64 bytes)
{
    if (bytes < (1u << 20))
        snprintf(buf, cap, "%lu %s", (unsigned long)((bytes + 1023) >> 10), T(S_KB));
    else
        snprintf(buf, cap, "%lu%c%lu %s", (unsigned long)(bytes >> 20), i18n_decimal(), (unsigned long)((bytes >> 20) ? (bytes % (1u << 20)) * 10 >> 20 : 0), T(S_MB));
}

/* A screenshot's card: its tag (ours in violet, Rosalina's grey), screens and size. */
static void draw_shot_item(App *a, const GalItem *it, Rect r, int slot, bool sel)
{
    char buf[96], scr[48], size[24];
    ui_card(r.x, r.y, r.w, r.h, 7, sel ? COL_SURFACE2 : COL_SURFACE);
    gal_thumb(it, r, slot);
    gal_when(a, it, buf, sizeof(buf));
    ui_text(r.x + 62, r.y + 4, 11, FONT_BOLD, COL_TEXT, buf);
    const bool ours = it->kind == GAL_SHOT;
    const char *tag = T(ours ? S_GAL_SHOT : S_GAL_ROSALINA);
    const float tw = ui_text_width(8, FONT_BOLD, tag) + (ours ? 12 : 0);
    ui_rrect(r.x + 62, r.y + 19.5f, tw + 10, 13, 4, ours ? COL_SHOT_BG : COL_SURFACE2);
    if (ours)
        ui_icon(ICON_CAMERA, r.x + 72, r.y + 26, 9, COL_SHOT_SOFT);
    ui_text(r.x + 67 + (ours ? 12 : 0), r.y + 21, 8, FONT_BOLD, ours ? COL_SHOT_SOFT : COL_SOFT, tag);
    format_size(size, sizeof(size), it->bytes);
    if (it->info && !it->readable)
        snprintf(buf, sizeof(buf), "%s · %s", T(S_UNREADABLE), size);
    else if (it->info)
        snprintf(buf, sizeof(buf), "%s · %s", shot_screens(it, scr, sizeof(scr)), size);
    else
        snprintf(buf, sizeof(buf), "%s", size);
    const float lx = r.x + 62 + tw + 15;
    ui_text_fit(lx, r.y + 20, r.x + r.w - 8 - lx, 9, FONT_REG, COL_MUTED, buf);
    if (sel)
        focus_ring(r, 7);
}

/* One card of the Gallery's list: thumbnail, when, what it is; `slot` its thumbnail texture. */
static void draw_gal_item(App *a, const GalItem *it, Rect r, int slot, bool sel)
{
    char buf[192], gb[24];
    if (slot >= GAL_ROWS)
        return;
    if (gal_is_shot(it)) {
        draw_shot_item(a, it, r, slot, sel);
        return;
    }
    ui_card(r.x, r.y, r.w, r.h, 7, sel ? COL_SURFACE2 : COL_SURFACE);
    gal_thumb(it, r, slot);
    gal_when(a, it, buf, sizeof(buf));
    ui_text(r.x + 62, r.y + 4, 11, FONT_BOLD, COL_TEXT, buf);
    format_gb(gb, sizeof(gb), (u32)(it->bytes >> 20));
    const bool cut = it->info && it->readable && !it->ended;
    if (it->info && !it->readable)
        snprintf(buf, sizeof(buf), "%s · %s", T(S_UNREADABLE), gb);
    else
        snprintf(buf, sizeof(buf), "%s · %s", T(cut ? S_GAL_CUT : S_PROFILE_STD), gb);
    /* the MP4 for the phone, on the right; the line on the left gets what is left of the row */
    int pm = -1;
    const PrepareState ps = prepare_state(it->name, &pm);
    char st[48] = "";
    u32 stCol = COL_SOFT;
    if (ps == PS_READY)
        snprintf(st, sizeof(st), "%s", T(S_GAL_PREP_READY)), stCol = COL_OK;
    else if (ps == PS_FAILED)
        snprintf(st, sizeof(st), "%s", T(S_GAL_PREP_FAILED)), stCol = COL_FAINT;
    else if (ps == PS_WORKING || (ps == PS_QUEUED && pm > 0 && a->cfg.convertAuto)) { /* manual: a paused job waits for a Download */
        snprintf(st, sizeof(st), T(S_GAL_PREP_PCT), pm / 10);
        stCol = ps == PS_WORKING ? COL_WARN : COL_FAINT;
    }
    const float right = r.x + r.w - 8, stW = st[0] ? ui_text_width(9, FONT_REG, st) + 6 : 0;
    if (st[0])
        ui_text_right(right, r.y + 20, 9, FONT_REG, stCol, st);
    if (cut)
        ui_icon(ICON_WARN, r.x + 67, r.y + 26, 10, COL_WARN);
    if (it->info && it->readable && it->clip && !cut) {
        /* a replay clip: a tag in the replay LED's blue instead of the profile's name */
        const float tw = ui_text_width(8, FONT_BOLD, T(S_GAL_CLIP));
        ui_rrect(r.x + 62, r.y + 19.5f, tw + 10, 13, 4, COL_REPLAY_BG);
        ui_text(r.x + 67, r.y + 21, 8, FONT_BOLD, COL_REPLAY_SOFT, T(S_GAL_CLIP));
        ui_text_fit(r.x + 62 + tw + 15, r.y + 20, right - stW - (r.x + 62 + tw + 15), 9, FONT_REG, COL_MUTED, gb);
    } else {
        const float lx = r.x + (cut ? 76 : 62);
        ui_text_fit(lx, r.y + 20, right - stW - lx, 9, cut ? FONT_BOLD : FONT_REG, cut ? COL_WARN : COL_MUTED, buf);
    }
    if (it->info && it->readable) {
        format_duration(buf, sizeof(buf), it);
        ui_text_right(right, r.y + 4, 11, FONT_BOLD, COL_TEXT, buf);
    }
    if (sel)
        focus_ring(r, 7);
}

static void draw_gallery_bottom(App *a)
{
    char buf[192], gb[24]; /* UTF-8 Ukrainian: two bytes a letter */
    gal_lock();
    const GalList *l = gal_list();
    navbar(T(S_TILE_GALLERY));
    if (l->loaded) { /* the filter: All n · ● recordings · ↺ clips · camera screenshots */
        ui_rrect(GAL_FILTER[0].x - 2, GAL_FILTER[0].y - 2, GAL_FILTER[GF_COUNT - 1].x + GAL_FILTER[GF_COUNT - 1].w - GAL_FILTER[0].x + 4,
                 GAL_FILTER[0].h + 4, 7, COL_SURFACE);
        for (int f = 0; f < GF_COUNT; f++) {
            const Rect c = GAL_FILTER[f];
            const bool on = f == a->galFilter;
            const u32 ink = on ? COL_BG : COL_MUTED;
            if (on)
                ui_rrect(c.x, c.y, c.w, c.h, 5, COL_TEXT);
            char num[12];
            snprintf(num, sizeof(num), "%d", gal_count(l, f));
            snprintf(buf, sizeof(buf), "%s", num);
            if (f == GF_ALL) {
                char all[64];
                snprintf(all, sizeof(all), "%s %s", T(S_GAL_ALL), num);
                ui_text_center(c.x + c.w / 2, c.y + 4, 8.5f, FONT_BOLD, ink, all);
            } else {
                const float tw = ui_text_width(8.5f, FONT_BOLD, buf), x0 = c.x + (c.w - tw - 12) / 2;
                if (f == GF_REC)
                    ui_circle(x0 + 4, c.y + c.h / 2, 3, on ? COL_BG : COL_REC);
                else
                    ui_icon(f == GF_SHOTS ? ICON_CAMERA : ICON_REPLAY, x0 + 4, c.y + c.h / 2, 9,
                            on ? COL_BG : f == GF_SHOTS ? COL_SHOT : COL_REPLAY);
                ui_text(x0 + 12, c.y + 4, 8.5f, FONT_BOLD, ink, buf);
            }
        }
    } else
        ui_spinner(296, 21, 7, COL_FAINT);
    const int nv = gal_vis(l, a->galFilter);
    if (l->loaded && !nv) {
        if (a->galFilter == GF_SHOTS) { /* how to take one */
            char hk[48];
            hk_label(hk_mask(a->cfg.shotHotkey), hk, sizeof(hk));
            snprintf(buf, sizeof(buf), T(S_NO_SHOTS_HINT), hk);
            ui_icon(ICON_CAMERA, 160, 92, 22, COL_SHOT);
            ui_text_center(160, 110, 10, FONT_BOLD, COL_TEXT, T(S_NO_SHOTS));
            ui_text_center(160, 128, 8.5f, FONT_REG, COL_MUTED, buf);
        } else
            ui_text_center(160, 110, 10, FONT_REG, COL_MUTED, T(S_NO_RECORDINGS));
    }
    gal_rows(a, l, nv);
    GalSlot sl[GAL_SLOTS];
    const int ns = gal_slots(a, sl);
    int thumbSlot = 0;
    for (int s = 0; s < ns; s++) {
        const GalRow *row = &g_rows[sl[s].row];
        const Rect r = sl[s].r;
        if (sl[s].heading) {
            day_heading(row->day, row->count, buf, sizeof(buf));
            ui_text(r.x + 2, r.y + 2, 8.5f, FONT_BOLD, COL_SOFT, buf);
            continue;
        }
        const int idx = g_vis[row->item];
        const GalItem *it = &l->items[idx];
        draw_gal_item(a, it, r, thumbSlot++, idx == a->galSel);
    }
    if (a->galConfirm && l->count) {
        const GalItem *it = &l->items[a->galSel];
        char when[48];
        const bool shot = gal_is_shot(it);
        format_name(when, sizeof(when), it->stamp);
        if (shot)
            format_size(gb, sizeof(gb), it->bytes);
        else
            format_gb(gb, sizeof(gb), (u32)(it->bytes >> 20));
        /* Rosalina's: its files in /luma/screenshots go, both screens (and 3D's right eye) */
        snprintf(buf, sizeof(buf), T(!shot ? S_DEL_BODY : it->kind == GAL_SHOT ? S_DEL_SHOT_BODY : S_DEL_LUMA_BODY), when, gb);
        ui_rect(0, 0, BOTTOM_W, SCREEN_H, COL_SCRIM);
        ui_card(20, 60, 280, 132, 10, COL_SURFACE);
        ui_text(34, 72, 12, FONT_BOLD, COL_TEXT, T(shot ? S_DEL_SHOT_TITLE : S_DEL_TITLE));
        ui_text_wrap(34, 94, 252, 9, FONT_REG, COL_SOFT, buf);
        button(DEL_BTN[0], T(S_CANCEL), 0, a->galConfirmFocus == 0);
        button(DEL_BTN[1], T(S_DEL_BTN), 2, a->galConfirmFocus == 1);
    }
    gal_unlock();
}

static void draw_player_bottom(App *a)
{
    ui_rect(0, 0, BOTTOM_W, SCREEN_H, RGBA(0, 0, 0, 0xFF));
    if (player_both() || player_bottom_only()) {
        /* the texture was filled on the top screen's pass (player_present) */
        ui_tex_screen(&g_plTex[1], 320, 160, 120);
        InputState in;
        if (g_plInputs && player_input(&in))
            draw_inputs_bottom(&in);
    } else
        ui_text_center(160, 60, 10, FONT_REG, COL_FAINT, T(S_PL_TOP_ONLY));
    if (!player_controls(a))
        return;
    ui_rect(0, 146, BOTTOM_W, SCREEN_H - 146, RGBA(0x14, 0x16, 0x1A, 0xF0));
    const u32 dur = player_duration_ms(), now = player_time_ms();
    const float frac = dur ? (float)now / dur : 0;
    const float bx = PL_BAR.x, by = PL_BAR.y + 6, bw = PL_BAR.w;
    ui_rrect(bx, by, bw, 4, 2, COL_SURFACE2);
    ui_rrect(bx, by, bw * frac, 4, 2, COL_ACCENT);
    ui_circle(bx + bw * frac, by + 2, 6, COL_WHITE);
    char t[16];
    format_clock(t, sizeof(t), now);
    ui_text(bx, 168, 8, FONT_BOLD, COL_MUTED, t);
    format_clock(t, sizeof(t), dur);
    ui_text_right(bx + bw, 168, 8, FONT_BOLD, COL_MUTED, t);
    ui_rrect(PL_SOUND.x, PL_SOUND.y, PL_SOUND.w, PL_SOUND.h, 8, COL_SURFACE);
    ui_icon(player_muted() || !player_has_audio() ? ICON_MUTE : ICON_SOUND, PL_SOUND.x + 20, PL_SOUND.y + 14, 16,
            player_has_audio() ? COL_TEXT : COL_FAINT);
    ui_icon(ICON_RW, PL_RW.x + 16, PL_RW.y + 16, 18, COL_TEXT);
    ui_circle(PL_PLAY.x + 19, PL_PLAY.y + 19, 19, COL_WHITE);
    ui_icon(player_paused() || player_ended() ? ICON_PLAY : ICON_PAUSE, PL_PLAY.x + 19 + (player_paused() ? 1 : 0),
            PL_PLAY.y + 19, 20, COL_BG);
    ui_icon(ICON_FF, PL_FF.x + 16, PL_FF.y + 16, 18, COL_TEXT);
    /* the hints, centred (X: the buttons, when the recording kept them) */
    const bool keys = player_has_inputs();
    float hw = ui_key_hint_width("←→", T(S_PL_SEEK)) + ui_key_hint_width("A", T(S_PL_PAUSE)) +
               ui_key_hint_width("Y", T(S_SOUND)) + ui_key_hint_width("B", T(S_PL_BACK)) + 30;
    if (keys)
        hw += ui_key_hint_width("X", T(S_PL_INPUTS)) + 10;
    float hx = (BOTTOM_W - hw) / 2;
    hx += ui_key_hint(hx, 222, "←→", T(S_PL_SEEK)) + 10;
    hx += ui_key_hint(hx, 222, "A", T(S_PL_PAUSE)) + 10;
    if (keys)
        hx += ui_key_hint(hx, 222, "X", T(S_PL_INPUTS)) + 10;
    hx += ui_key_hint(hx, 222, "Y", T(S_SOUND)) + 10;   /* (Y: the sound on / off, as the speaker button) */
    ui_key_hint(hx, 222, "B", T(S_PL_BACK));
}

static void draw_phone_bottom(App *a)
{
    ServerStats ss;
    server_stats(&ss);
    navbar(T(S_TILE_PHONE));
    if (ss.state != SRV_RUNNING) {
        char sd[640];
        snprintf(sd, sizeof(sd), "%s %s", T(S_PH_SD), T(S_PH_SD_WEB));
        ui_card(12, 44, 296, ui_text_wrap_height(266, 9, FONT_REG, sd) + 14, 8, COL_SURFACE);
        ui_icon(ICON_SD, 24, 57, 12, COL_MUTED);
        ui_text_wrap(34, 51, 266, 9, FONT_REG, COL_SOFT, sd);
        return;
    }
    const bool live = ss.connections > 0 || (u32)osGetTime() - ss.lastActivityMs < 5000;
    (void)live;
    char buf[96], t[48];
    ui_card(12, 40, 296, 62, 8, COL_SURFACE);
    if (a->phoneShot[0][0]) { /* a screenshot: what it is, and whether the phone has it */
        gal_lock();
        const GalList *l = gal_list();
        const GalItem *it = l->loaded && a->galSel < l->count ? &l->items[a->galSel] : NULL;
        if (it)
            format_short(t, sizeof(t), it->stamp);
        else
            snprintf(t, sizeof(t), "%s", a->phoneName);
        gal_unlock();
        ui_icon(ICON_CAMERA, 30, 55, 14, COL_SHOT);
        ui_text(42, 48, 11, FONT_BOLD, COL_TEXT, t);
        const bool all = ss.file[0] && ss.fileSize && ss.fileDone >= ss.fileSize;
        ui_text_right(298, 49, 9, FONT_REG, all ? COL_OK : COL_MUTED, T(all ? S_PH_READY : S_PH_WAITING));
        ui_text_wrap_lines(22, 70, 276, 8.5f, FONT_REG, COL_MUTED, T(S_PH_SHOT_HINT), 2);
        return;
    }
    format_short(t, sizeof(t), a->phoneName);
    ui_text(22, 48, 11, FONT_BOLD, COL_TEXT, t);
    int pm = -1;
    const PrepareState ps = prepare_state(a->phoneName, &pm);
    if (ps == PS_NONE || ps == PS_QUEUED || ps == PS_WORKING) { /* the console makes the MP4 first */
        ui_text_right(298, 49, 9, FONT_REG, COL_MUTED, T(S_PH_PREPARING));
        const float frac = pm > 0 ? pm / 1000.0f : 0;
        ui_rrect(22, 68, 276, 5, 2.5f, COL_SURFACE2);
        ui_rrect(22, 68, 276 * frac, 5, 2.5f, COL_WARN_FILL);
        snprintf(buf, sizeof(buf), "%d%%", pm > 0 ? pm / 10 : 0);
        ui_text(22, 80, 9, FONT_REG, COL_MUTED, buf);
        const u64 now = osGetTime();
        if (g_prepSeen < 0 && pm >= 0) {
            g_prepSeen = pm;
            g_prepSeenAt = now;
        } else if (g_prepSeen >= 0 && pm > g_prepSeen + 10 && now > g_prepSeenAt) {
            const float perMs = (float)(pm - g_prepSeen) / (float)(now - g_prepSeenAt);
            const u32 mins = (u32)((1000 - pm) / perMs / 60000.0f) + 1;
            snprintf(t, sizeof(t), T(S_PH_LEFT), (unsigned)mins);
            ui_text_right(298, 80, 9, FONT_REG, COL_MUTED, t);
        }
    } else if (ss.file[0] && ss.fileSize) {
        const bool all = ss.fileDone >= ss.fileSize;
        ui_text_right(298, 49, 9, FONT_REG, all ? COL_OK : COL_MUTED, T(all ? S_PH_READY : S_PH_SENDING));
        const u64 done = ss.fileDone > ss.fileSize ? ss.fileSize : ss.fileDone;
        const float frac = (float)done / ss.fileSize;
        ui_rrect(22, 68, 276, 5, 2.5f, COL_SURFACE2);
        ui_rrect(22, 68, 276 * frac, 5, 2.5f, all ? COL_OK_FILL : COL_TEXT);
        snprintf(buf, sizeof(buf), "%.1f / %.1f %s", done / 1048576.0, ss.fileSize / 1048576.0, T(S_MB));
        for (char *c = buf; *c; c++) /* the language's decimal separator */
            if (*c == '.')
                *c = i18n_decimal();
        ui_text(22, 80, 9, FONT_REG, COL_MUTED, buf);
        if (ss.kbPerSec) {
            const u32 mins = (u32)((ss.fileSize - done) / 1024 / ss.kbPerSec / 60) + 1;
            snprintf(t, sizeof(t), T(S_PH_LEFT), (unsigned)mins);
            snprintf(buf, sizeof(buf), "%lu%c%02lu %s · %s", (unsigned long)(ss.kbPerSec / 1024), i18n_decimal(),
                     (unsigned long)(ss.kbPerSec % 1024 * 100 / 1024), T(S_MBS), t);
            ui_text_right(298, 80, 9, FONT_REG, COL_MUTED, buf);
        }
    } else
        ui_text_wrap(22, 68, 276, 9, FONT_REG, COL_MUTED, T(ps == PS_FAILED ? S_PH_PREP_FAILED : S_PH_IDLE));
    float y = 110;
    const bool preparing = ps == PS_NONE || ps == PS_QUEUED || ps == PS_WORKING;
    const char *note = T(preparing ? S_PH_PREP_BODY : S_PH_SLOW);
    const float h1 = ui_text_wrap_height(270, 9, FONT_REG, note) + 12;
    ui_card(12, y, 296, h1, 7, preparing ? COL_INFO_BG : COL_WARN_BG);
    ui_text_wrap(22, y + 6, 276, 9, FONT_REG, preparing ? COL_TEXT : COL_WARN, note);
    y += h1 + 6;
    /* without Wi-Fi: the SD card, and the converter in a browser */
    char sd[640];
    snprintf(sd, sizeof(sd), "%s %s", T(S_PH_SD), T(S_PH_SD_WEB));
    float h2 = ui_text_wrap_height(266, 8.5f, FONT_REG, sd) + 12;
    if (y + h2 > PH_STOP.y - 4) { /* a long language: the converter's address alone, it always shows */
        snprintf(sd, sizeof(sd), "%s", T(S_PH_SD_WEB));
        h2 = ui_text_wrap_height(266, 8.5f, FONT_REG, sd) + 12;
    }
    if (y + h2 <= PH_STOP.y - 4) {
        ui_card(12, y, 296, h2, 7, COL_SURFACE);
        ui_icon(ICON_SD, 24, y + 12, 12, COL_MUTED);
        ui_text_wrap(34, y + 6, 266, 8.5f, FONT_REG, COL_SOFT, sd);
    }
    button(PH_STOP, T(S_PH_STOP), 0, false);
}

/* ------------------------------------------------------------------ LED Studio (ledcfg.h) */

/* Each event's light: on / off, colour, pattern, brightness, speed (the breath only), as led_*
   keys the module reads (REC_CMD_RELOAD). Without them it lights as 1.7 did from led=. */
static void button(Rect r, const char *label, int style, bool focused);

enum { LF_PRESET, LF_EVENT, LF_ON, LF_COLOR, LF_PATTERN, LF_BRIGHT, LF_SPEED, LF_COUNT };
static const Rect LED_ROW[LF_COUNT] = {
    {0, 0, 0, 0}, {10, 30, 300, 28}, {10, 62, 300, 22}, {10, 88, 300, 24}, {10, 116, 300, 22}, {10, 142, 300, 20}, {10, 166, 300, 20},
};
static const Rect LED_BTN[2] = {{10, 200, 196, 28}, {212, 200, 98, 28}};   /* Preview on console, Reset this */
static const u32 LED_SWATCH[9] = {0xFF0000, 0xFF8000, 0xFFD000, 0x00FF00, 0x00E0FF, 0x0000FF, 0xA040FF, 0xFF40C0, 0xFFFFFF};
static const Str LED_EV_WHEN[LED_EV_COUNT] = {S_LED_WHEN_READY, S_LED_WHEN_REC, S_LED_WHEN_REPLAY, S_LED_WHEN_SAVED, S_LED_WHEN_ERROR,
                                             S_LED_WHEN_SHOT};
static const Str LED_PAT_NAME[LED_PAT_COUNT] = {S_LED_SOLID, S_LED_PULSE, S_LED_GLOW, S_LED_BLINK2, S_LED_BLINK3};
static const Str LED_SPEED_NAME[3] = {S_LED_SLOW, S_LED_NORMAL, S_LED_FAST};

/* the presets: 1.7's lights, the same dimmer (a slow faint breath while recording), all off */
static void led_preset(int k, LedEvent ev[LED_EV_COUNT])
{
    ledcfg_defaults(ev, 2);
    if (k == 1) {
        ev[LED_EV_READY].bright = 2;
        ev[LED_EV_REC].bright = 1;
        ev[LED_EV_REC].speed = LED_SPEED_SLOW;
        ev[LED_EV_SAVED].bright = 2;
        ev[LED_EV_ERROR].bright = 3;
        ev[LED_EV_SHOT].bright = 2;
    } else if (k == 2)
        for (int i = 0; i < LED_EV_COUNT; i++)
            ev[i].on = false;
}

/* the presets' segments, right-aligned in the header, as wide as their names */
static const Str LED_PRESET_NAME[3] = {S_LED_DEFAULT, S_LED_SUBTLE, S_LED_OFF};
static Rect led_preset_rect(int k)
{
    float x = 308;
    Rect r = {0};
    for (int i = 2; i >= k; i--) {
        const float w = ui_text_width(9, FONT_BOLD, T(LED_PRESET_NAME[i])) + 14;
        x -= w;
        r = (Rect){x, 6, w, 20};
    }
    return r;
}

static int led_preset_now(const App *a)
{
    for (int k = 0; k < 3; k++) {
        LedEvent ev[LED_EV_COUNT];
        led_preset(k, ev);
        if (!memcmp(ev, a->cfg.ledEv, sizeof(ev)))
            return k;
    }
    return -1;
}

/* LED Studio's changes go to config.ini together, a moment after the last one (led_flush), not
   at every tap: tapping through the colours wrote the file several times a second, and on an Old
   3DS the system (Process9) crashed in the middle of such a write twice. */
static void led_write(App *a, int ev, const LedEvent *e)
{
    a->cfg.ledEv[ev] = *e;
    a->ledDirtyFrame = a->frame ? a->frame : 1;
}

static void led_apply_preset(App *a, int k)
{
    LedEvent ev[LED_EV_COUNT];
    led_preset(k, ev);
    if (memcmp(ev, a->cfg.ledEv, sizeof(ev))) {
        memcpy(a->cfg.ledEv, ev, sizeof(ev));
        a->ledDirtyFrame = a->frame ? a->frame : 1;
    }
}

/* the changed events into config.ini (one write, one reload in the module) */
static void led_flush(App *a)
{
    if (!a->ledDirtyFrame)
        return;
    a->ledDirtyFrame = 0;
    static char v[LED_EV_COUNT][48];
    const char *keys[LED_EV_COUNT], *vals[LED_EV_COUNT];
    for (int i = 0; i < LED_EV_COUNT; i++) {
        ledcfg_format(&a->cfg.ledEv[i], v[i], sizeof(v[i]));
        keys[i] = LEDCFG_KEY[i], vals[i] = v[i];
    }
    apply_settings(a, keys, vals, LED_EV_COUNT);
}

/* the patterns this event can have (ledcfg_pattern_ok), in the order shown */
static int led_patterns(int ev, int out[LED_PAT_COUNT])
{
    static const int ORDER[LED_PAT_COUNT] = {LED_PAT_SOLID, LED_PAT_BREATHE, LED_PAT_GLOW, LED_PAT_BLINK2, LED_PAT_BLINK3};
    int n = 0;
    for (int i = 0; i < LED_PAT_COUNT; i++)
        if (ledcfg_pattern_ok(ev, ORDER[i]))
            out[n++] = ORDER[i];
    return n;
}

static int led_swatch_index(const LedEvent *e)
{
    const u32 c = (u32)e->r << 16 | (u32)e->g << 8 | e->b;
    for (int i = 0; i < 9; i++)
        if (LED_SWATCH[i] == c)
            return i;
    return -1;
}

/* an event's chip in the row (six since 2.1: 300 px shared) */
static Rect led_ev_rect(int i) { return (Rect){10 + i * (302.0f / LED_EV_COUNT), LED_ROW[LF_EVENT].y, 302.0f / LED_EV_COUNT - 2, 28}; }
static Rect led_swatch_rect(int i) { return (Rect){82 + i * 25.0f, LED_ROW[LF_COLOR].y + 3, 18, 18}; }

static void led_preview(App *a)
{
    led_flush(a);   /* the module shows what config.ini says */
    if (!(a->st.running && a->st.state != REC_STATE_EXITED)) {
        say(a, T(S_LED_PREVIEW_OFF));
        return;
    }
    if (a->st.state == REC_STATE_RECORDING) {
        say(a, T(S_SDT_BUSY));
        return;
    }
    recorder_command(REC_CMD_LED_PREVIEW + (u32)a->ledEvent);
    say(a, T(S_LED_PREVIEW_ON));
}

/* ◀ ▶ (dir) or A (dir 0: the next one, round) on a row */
static void led_change(App *a, int row, int dir)
{
    const int evi = a->ledEvent;
    LedEvent e = a->cfg.ledEv[evi];
    const int step = dir ? dir : 1;
    switch (row) {
    case LF_PRESET: {
        const int k = led_preset_now(a);
        led_apply_preset(a, ((k < 0 ? 0 : k) + step + 3) % 3);
        return;
    }
    case LF_EVENT:
        a->ledEvent = (evi + step + LED_EV_COUNT) % LED_EV_COUNT;
        return;
    case LF_ON:
        e.on = dir ? dir > 0 : !e.on;
        break;
    case LF_COLOR: {
        const int i = led_swatch_index(&e), j = ((i < 0 ? 0 : i) + step + 9) % 9;
        e.r = (u8)(LED_SWATCH[j] >> 16), e.g = (u8)(LED_SWATCH[j] >> 8), e.b = (u8)LED_SWATCH[j];
        e.on = true;
        break;
    }
    case LF_PATTERN: {
        int p[LED_PAT_COUNT], cur = 0;
        const int n = led_patterns(evi, p);
        for (int i = 0; i < n; i++)
            if (p[i] == e.pattern)
                cur = i;
        e.pattern = (u8)p[(cur + step + n) % n];
        break;
    }
    case LF_BRIGHT:
        e.bright = (u8)(dir ? (e.bright + dir < 1 ? 1 : e.bright + dir > 5 ? 5 : e.bright + dir) : e.bright % 5 + 1);
        break;
    case LF_SPEED:
        if (!ledcfg_speed_applies(evi, e.pattern))
            return;
        e.speed = (u8)((e.speed + step + 3) % 3);
        break;
    }
    if (memcmp(&e, &a->cfg.ledEv[evi], sizeof(e)))
        led_write(a, evi, &e);
}

static void open_led(App *a)
{
    a->ledEvent = LED_EV_REC;
    go(a, SCR_LED, LF_EVENT);
}

static void update_led(App *a, const Input *in)
{
    const u32 d = in->down;
    int f = a->focus;
    if (d & KEY_DUP && f > 0)
        f--;
    if (d & KEY_DDOWN && f < LF_COUNT - 1)
        f++;
    a->focus = f;
    if (d & KEY_DLEFT)
        led_change(a, f, -1);
    if (d & KEY_DRIGHT)
        led_change(a, f, 1);
    if (d & KEY_A)
        led_preview(a);
    if (d & KEY_Y) { /* this event as 1.7 lit it */
        LedEvent ev[LED_EV_COUNT];
        led_preset(0, ev);
        led_write(a, a->ledEvent, &ev[a->ledEvent]);
    }
    /* touch */
    for (int k = 0; k < 3; k++)
        if (hit(led_preset_rect(k), in)) {
            a->focus = LF_PRESET;
            led_apply_preset(a, k);
        }
    for (int i = 0; i < LED_EV_COUNT; i++)
        if (hit(led_ev_rect(i), in))
            a->ledEvent = i, a->focus = LF_EVENT;
    if (hit(LED_ROW[LF_ON], in))
        a->focus = LF_ON, led_change(a, LF_ON, 0);
    for (int i = 0; i < 9; i++)
        if (hit(led_swatch_rect(i), in)) {
            LedEvent e = a->cfg.ledEv[a->ledEvent];
            e.r = (u8)(LED_SWATCH[i] >> 16), e.g = (u8)(LED_SWATCH[i] >> 8), e.b = (u8)LED_SWATCH[i];
            e.on = true;
            a->focus = LF_COLOR;
            led_write(a, a->ledEvent, &e);
        }
    if (hit(LED_ROW[LF_PATTERN], in))
        a->focus = LF_PATTERN, led_change(a, LF_PATTERN, 0);
    if (hit(LED_ROW[LF_BRIGHT], in))
        a->focus = LF_BRIGHT, led_change(a, LF_BRIGHT, 0);
    if (hit(LED_ROW[LF_SPEED], in))
        a->focus = LF_SPEED, led_change(a, LF_SPEED, 0);
    if (hit(LED_BTN[0], in))
        led_preview(a);
    if (hit(LED_BTN[1], in)) {
        LedEvent ev[LED_EV_COUNT];
        led_preset(0, ev);
        led_write(a, a->ledEvent, &ev[a->ledEvent]);
    }
    if ((d & KEY_B) || hit(SET_BACK, in))
        go(a, SCR_SETTINGS, GRP_LEDS);
}

static u32 led_rgb(u32 c) { return RGBA(c >> 16 & 0xFF, c >> 8 & 0xFF, c & 0xFF, 0xFF); }

/* how much of the colour the light gives at t (0-1 of its 2 s loop), with its brightness */
static float led_level(const LedEvent *e, float t)
{
    if (!e->on)
        return 0;
    float k = 1;
    const float per = e->speed == LED_SPEED_SLOW ? 2 : e->speed == LED_SPEED_FAST ? 0.5f : 1;
    if (e->pattern != LED_PAT_BREATHE && e->pattern != LED_PAT_SOLID)
        t /= per; /* a signal played slower or faster (ledcfg_signal) */
    if (e->pattern == LED_PAT_BREATHE) {
        const float u = fmodf(t / per, 1);
        k = 0.15f + 0.85f * (u < 0.5f ? u * 2 : 2 - u * 2);
    } else if (e->pattern == LED_PAT_BLINK2)
        k = t < 0.3f || (t > 0.45f && t < 0.75f) ? 1 : 0.06f;
    else if (e->pattern == LED_PAT_BLINK3)
        k = t < 0.15f || (t > 0.25f && t < 0.4f) || (t > 0.5f && t < 0.65f) ? 1 : 0.06f;
    else if (e->pattern == LED_PAT_GLOW)
        k = t < 0.75f ? 1 : 0.06f;
    return k * (0.35f + 0.65f * LEDCFG_LEVEL[e->bright] / 255.0f);
}

/* the event's light as it looks now (its pattern played on the frame counter) */
static u32 led_now(const LedEvent *e, u32 frame)
{
    if (!e->on)
        return COL_SURFACE2;
    const float k = led_level(e, (frame % 120) / 120.0f);
    return RGBA((u32)(e->r * k), (u32)(e->g * k), (u32)(e->b * k), 0xFF);
}

static void led_chip(float *x, float y, const char *label)
{
    const float w = ui_text_width(8, FONT_BOLD, label) + 12;
    ui_rrect(*x, y, w, 15, 5, COL_SURFACE2);
    ui_text(*x + 6, y + 2.5f, 8, FONT_BOLD, COL_TEXT, label);
    *x += w + 4;
}

static void draw_led_top(App *a)
{
    const LedEvent *e = &a->cfg.ledEv[a->ledEvent];
    const u32 col = led_rgb((u32)e->r << 16 | (u32)e->g << 8 | e->b);
    /* the console open, from the front: the LED on the right of the hinge; then the LED large */
    ui_card(10, 10, 150, 220, 12, COL_SURFACE);
    ui_rrect(39, 26, 92, 60, 6, COL_SURFACE2);          /* the lid, its screen */
    ui_rrect(46, 32, 78, 47, 2, COL_BG);
    ui_rrect(35, 86, 100, 7, 3, COL_TRACK);             /* the hinge */
    ui_circle(127, 89.5f, 4.5f, COL_BG);
    ui_circle(127, 89.5f, 3, led_now(e, a->frame));
    ui_rrect(37, 93, 96, 62, 6, COL_SURFACE2);          /* the lower half */
    ui_rrect(60, 99, 50, 38, 2, COL_BG);
    ui_circle(48, 107, 5, COL_TRACK);                    /* Circle Pad, D-pad, A B X Y */
    ui_rect(46, 121, 4, 12, COL_TRACK);
    ui_rect(42, 125, 12, 4, COL_TRACK);
    ui_circle(122, 104, 2.5f, COL_TRACK);
    ui_circle(117, 109, 2.5f, COL_TRACK);
    ui_circle(127, 109, 2.5f, COL_TRACK);
    ui_circle(122, 114, 2.5f, COL_TRACK);
    ui_rrect(70, 144, 30, 4, 2, COL_TRACK);             /* SELECT HOME START */
    ui_circle(85, 182, 20, COL_BG);
    ui_circle(85, 182, 13, led_now(e, a->frame));
    ui_text_center(85, 208, 8, FONT_REG, COL_DIM, T(S_LED_NOTIF));
    /* the event: name, when it lights, its brightness over the loop, its settings */
    const float x = 172, w = 218;
    ui_text_fit(x, 12, w, 8, FONT_BOLD, COL_DIM, T(S_LED));
    ui_text_fit(x, 23, w, 15, FONT_BOLD, COL_TEXT, T(LED_EV_NAME[a->ledEvent]));
    ui_text_wrap_lines(x, 44, w, 8.5f, FONT_REG, COL_MUTED, T(LED_EV_WHEN[a->ledEvent]), 3);
    ui_rrect(x, 84, w, 54, 8, COL_SURFACE);
    ui_text_fit(x + 7, 89, w - 14, 8, FONT_BOLD, COL_DIM, T(S_LED_GRAPH));
    const float bw = (w - 14 - 23 * 2) / 24.0f;
    for (int i = 0; i < 24; i++) {
        const float k = led_level(e, (i + 0.5f) / 24), h = k > 0.03f ? 30 * k : 1.5f;
        ui_rrect(x + 7 + i * (bw + 2), 132 - h, bw, h, 1, k > 0.03f ? col : COL_TRACK);
    }
    char buf[48];
    float cx = x;
    if (!e->on)
        led_chip(&cx, 144, T(S_LED_NO_LIGHT));
    else {
        led_chip(&cx, 144, T(LED_PAT_NAME[e->pattern]));
        snprintf(buf, sizeof(buf), "%d / 5", e->bright);
        led_chip(&cx, 144, buf);
        if (ledcfg_speed_applies(a->ledEvent, e->pattern))
            led_chip(&cx, 144, T(LED_SPEED_NAME[e->speed]));
    }
    if (!a->cfg.ledEv[LED_EV_ERROR].on) { /* nothing would tell a recording did not start */
        ui_rrect(x, 166, w, 30, 7, COL_WARN_BG);
        ui_text_wrap_lines(x + 7, 169, w - 14, 8, FONT_BOLD, COL_WARN, T(S_LED_ERROR_OFF), 2);
    }
}

static void led_row(Rect r, bool focus, const char *label)
{
    ui_card(r.x, r.y, r.w, r.h, 6, COL_SURFACE);
    ui_text(r.x + 8, r.y + (r.h - 11) / 2, 8.5f, FONT_BOLD, COL_TEXT, label);
    if (focus)
        focus_ring(r, 6);
}

/* a row's choices as a segmented control from x to the row's right */
static void led_seg(Rect r, float x, const char *const *labels, int n, int sel, bool dim)
{
    const float w = (r.x + r.w - 3 - x) / n;
    ui_rrect(x - 1, r.y + 2, w * n + 2, r.h - 4, 5, COL_BG);
    for (int i = 0; i < n; i++) {
        if (i == sel)
            ui_rrect(x + i * w, r.y + 3, w, r.h - 6, 4, dim ? COL_SURFACE2 : COL_TEXT);
        ui_text_center(x + i * w + w / 2, r.y + (r.h - 10) / 2, 8, FONT_BOLD, i == sel && !dim ? COL_BG : dim ? COL_FAINT : COL_MUTED,
                       labels[i]);
    }
}

static void draw_led_bottom(App *a)
{
    const int evi = a->ledEvent;
    const LedEvent *e = &a->cfg.ledEv[evi];
    const int f = a->focus;
    settings_header(T(S_LED));
    /* presets */
    const int pk = led_preset_now(a);
    const Rect p0 = led_preset_rect(0), p2 = led_preset_rect(2);
    const float pw = p2.x + p2.w - p0.x + 4;
    ui_rrect(p0.x - 2, p0.y - 2, pw, p0.h + 4, 7, COL_SURFACE);
    for (int k = 0; k < 3; k++) {
        const Rect r = led_preset_rect(k);
        if (k == pk)
            ui_rrect(r.x, r.y, r.w, r.h, 5, COL_TEXT);
        ui_text_center(r.x + r.w / 2, r.y + 4, 9, FONT_BOLD, k == pk ? COL_BG : COL_TEXT, T(LED_PRESET_NAME[k]));
    }
    ui_text_right(p0.x - 7, p0.y + 5, 8, FONT_BOLD, COL_DIM, T(S_HK_ZLZR_PRESET));
    if (f == LF_PRESET)
        ui_focus(p0.x - 2, p0.y - 2, pw, p0.h + 4, 7);
    /* the events */
    for (int i = 0; i < LED_EV_COUNT; i++) {
        const Rect r = led_ev_rect(i);
        const LedEvent *o = &a->cfg.ledEv[i];
        ui_rrect(r.x, r.y, r.w, r.h, 6, i == evi ? COL_SURFACE2 : COL_SURFACE);
        ui_circle(r.x + r.w / 2, r.y + 8, 3.5f, o->on ? led_rgb((u32)o->r << 16 | (u32)o->g << 8 | o->b) : COL_TRACK);
        ui_text_fit(r.x + 2, r.y + 14, r.w - 4, 7.5f, FONT_BOLD, i == evi ? COL_TEXT : COL_MUTED, T(LED_EV_NAME[i]));
        if (i == evi)
            ui_frame(r.x, r.y, r.w, r.h, 6, 1.2f, f == LF_EVENT ? COL_FOCUS : COL_TRACK);
    }
    /* light on / off */
    char buf[96];
    snprintf(buf, sizeof(buf), T(S_LED_LIGHT_FOR), T(LED_EV_NAME[evi]));
    led_row(LED_ROW[LF_ON], f == LF_ON, buf);
    ui_toggle_c(LED_ROW[LF_ON].x + LED_ROW[LF_ON].w - 38, LED_ROW[LF_ON].y + 2, e->on, COL_OK_FILL);
    /* colour */
    led_row(LED_ROW[LF_COLOR], f == LF_COLOR, T(S_LED_COLOR));
    const int si = led_swatch_index(e);
    for (int i = 0; i < 9; i++) {
        const Rect s = led_swatch_rect(i);
        if (i == si)
            ui_circle(s.x + 9, s.y + 9, 9.5f, COL_TEXT);
        ui_circle(s.x + 9, s.y + 9, i == si ? 7.5f : 8, led_rgb(LED_SWATCH[i]));
    }
    /* pattern */
    led_row(LED_ROW[LF_PATTERN], f == LF_PATTERN, T(S_LED_PATTERN));
    int pat[LED_PAT_COUNT], sel = 0;
    const int np = led_patterns(evi, pat);
    const char *pl[LED_PAT_COUNT];
    for (int i = 0; i < np; i++) {
        pl[i] = T(LED_PAT_NAME[pat[i]]);
        if (pat[i] == e->pattern)
            sel = i;
    }
    led_seg(LED_ROW[LF_PATTERN], 82, pl, np, sel, !e->on);
    /* brightness */
    led_row(LED_ROW[LF_BRIGHT], f == LF_BRIGHT, T(S_LED_BRIGHT));
    for (int i = 0; i < 5; i++)
        ui_rrect(82 + i * 38.0f, LED_ROW[LF_BRIGHT].y + 6, 34, 8, 3,
                 i < e->bright ? (e->on ? led_rgb((u32)e->r << 16 | (u32)e->g << 8 | e->b) : COL_MUTED) : COL_TRACK);
    snprintf(buf, sizeof(buf), "%d / 5", e->bright);
    ui_text_right(LED_ROW[LF_BRIGHT].x + LED_ROW[LF_BRIGHT].w - 8, LED_ROW[LF_BRIGHT].y + 4.5f, 8, FONT_BOLD, COL_MUTED, buf);
    /* speed (the breath only) */
    led_row(LED_ROW[LF_SPEED], f == LF_SPEED, T(S_LED_SPEED));
    const char *sl[3] = {T(LED_SPEED_NAME[0]), T(LED_SPEED_NAME[1]), T(LED_SPEED_NAME[2])};
    led_seg(LED_ROW[LF_SPEED], 82, sl, 3, e->speed, !e->on || !ledcfg_speed_applies(a->ledEvent, e->pattern));
    button(LED_BTN[0], T(S_LED_PREVIEW), 1, false);
    ui_btn(LED_BTN[0].x + 8, LED_BTN[0].y + 7, "A", BTN_MUTED);
    button(LED_BTN[1], T(S_LED_RESET), 0, false);
    ui_btn(LED_BTN[1].x + 6, LED_BTN[1].y + 7, "Y", BTN_MUTED);
}

void app_draw_bottom(App *a)
{
    ui_base_font(a->screen == SCR_LANG); /* every language's name and preview there, no font to load */
    switch (a->screen) {
    case SCR_PANEL: draw_panel_bottom(a); break;
    case SCR_FIRSTRUN: draw_firstrun_bottom(a); break;
    case SCR_HELP: draw_help_bottom(a); break;
    case SCR_GUIDE: draw_guide_bottom(a); break;
    case SCR_LANG: draw_lang_bottom(a); break;
    case SCR_SETTINGS: draw_settings_bottom(a); break;
    case SCR_SETGROUP: draw_setgroup_bottom(a); break;
    case SCR_HOTKEY: draw_hotkey_bottom(a); break;
    case SCR_GALLERY: draw_gallery_bottom(a); break;
    case SCR_PLAYER: draw_player_bottom(a); break;
    case SCR_SHOT: draw_shot_screen(a, 1); break;
    case SCR_PHONE: draw_phone_bottom(a); break;
    case SCR_UNINSTALL: draw_uninstall_bottom(a); break;
    case SCR_SDTEST: draw_sdtest_bottom(a); break;
    case SCR_LED: draw_led_bottom(a); break;
    case SCR_UPDATE: draw_update_bottom(a); break;
    case SCR_UNINSTALLED: draw_uninstalled_bottom(a); break;
    }
    if (a->busy) {
        ui_rect(0, 0, BOTTOM_W, SCREEN_H, COL_SCRIM);
        ui_spinner(160, 100, 14, COL_TEXT);
        ui_text_center(160, 128, 11, FONT_BOLD, COL_TEXT, a->busy);
    }
}

#ifdef UI_TOUR
/* ------------------------------------------------------------------ the screen tour (make TOUR=1) */

/* the toasts, each shown once on the panel */
static const Str TOUR_MSG[] = {
    S_MSG_STARTED, S_MSG_STOPPED, S_MSG_STOP_FAILED, S_MSG_START_FAILED, S_MSG_SYSTEM_STOP, S_MSG_GAME_STOP,
    S_MSG_RECOVERED, S_MSG_SOON, S_MSG_AUTO_ON, S_MSG_AUTO_OFF, S_MSG_AUTO_PATCHING, S_MSG_AUTO_SD_ERROR,
    S_MSG_AUTO_UNSUPPORTED, S_MSG_AUTO_FAILED, S_MSG_AUTO_LATER, S_MSG_REPLAY_ON, S_MSG_REPLAY_OFF,
    S_MSG_REPLAY_WRITE, S_MSG_REPLAY_SPACE, S_MSG_CLIPS, S_MSG_BOTTOM_BOTH, S_MSG_MAIN_BOTH, S_SDT_BUSY, S_DELETED, S_DEL_FAILED,
};
#define TOUR_N_MSG ((int)(sizeof(TOUR_MSG) / sizeof(*TOUR_MSG)))
#define TOUR_ROWS (GROUP_MAX * GRP_LANG)   /* every row of every group in focus (its note on the top screen) */
enum { TS_SDT_IDLE, TS_SDT_RUN, TS_SDT_GOOD, TS_SDT_OK, TS_SDT_SLOW, TS_SDT_FAILED, TS_SDT_N };
/* the update screen in each state, then the panel and Settings with an update waiting */
static const struct { const char *name; UpdPhase phase; UpdCheck check; UpdError error; Screen screen; } TOUR_UPD[] = {
    {"update-not-checked", UPD_NONE, UPD_CHK_NOT, UPD_ERR_NONE, SCR_UPDATE},
    {"update-checking", UPD_NONE, UPD_CHK_RUNNING, UPD_ERR_NONE, SCR_UPDATE},
    {"update-latest", UPD_NONE, UPD_CHK_LATEST, UPD_ERR_NONE, SCR_UPDATE},
    {"update-no-wifi", UPD_NONE, UPD_CHK_NO_WIFI, UPD_ERR_NONE, SCR_UPDATE},
    {"update-available", UPD_AVAILABLE, UPD_CHK_NEWER, UPD_ERR_NONE, SCR_UPDATE},
    {"update-downloading", UPD_DOWNLOADING, UPD_CHK_NEWER, UPD_ERR_NONE, SCR_UPDATE},
    {"update-installing", UPD_INSTALLING, UPD_CHK_NEWER, UPD_ERR_NONE, SCR_UPDATE},
    {"update-failed-net", UPD_FAILED, UPD_CHK_NEWER, UPD_ERR_NET, SCR_UPDATE},
    {"update-failed-space", UPD_FAILED, UPD_CHK_NEWER, UPD_ERR_SPACE, SCR_UPDATE},
    {"update-failed-install", UPD_FAILED, UPD_CHK_NEWER, UPD_ERR_INSTALL, SCR_UPDATE},
    {"update-done", UPD_DONE, UPD_CHK_NEWER, UPD_ERR_NONE, SCR_UPDATE},
    {"update-panel", UPD_AVAILABLE, UPD_CHK_NEWER, UPD_ERR_NONE, SCR_PANEL},
    {"update-settings", UPD_AVAILABLE, UPD_CHK_NEWER, UPD_ERR_NONE, SCR_SETTINGS},
    {"update-group", UPD_AVAILABLE, UPD_CHK_NEWER, UPD_ERR_NONE, SCR_SETGROUP},
};
#define TS_UPD_N ((int)(sizeof(TOUR_UPD) / sizeof(*TOUR_UPD)))
enum {
    TS_LANG_FIRST, TS_GUIDE, TS_PANEL = TS_GUIDE + GUIDE_PAGES, TS_PANEL_REPLAY, TS_PANEL_READY, TS_PANEL_REC, TS_FIRSTRUN, TS_SETTINGS, TS_GROUP,
    TS_LANG = TS_GROUP + TOUR_ROWS, TS_HELP, TS_HOTKEY = TS_HELP + HELP_TOPICS + 1, TS_HOTKEY2, TS_HK_HOLD, TS_HK_BAD, TS_HK_OK, TS_GALLERY, TS_GAL_DELETE,
    TS_PLAYER, TS_PHONE, TS_GAL_SHOTS, TS_GAL_FLAT, TS_SHOT_VIEW, TS_SHOT_LUMA, TS_PHONE_SHOT, TS_HOTKEY3, TS_LED, TS_LED_EV,
    TS_LED_SHOT, TS_SDTEST, TS_UPDATE = TS_SDTEST + TS_SDT_N, TS_UNINSTALL = TS_UPDATE + TS_UPD_N, TS_UNINSTALLED, TS_UN_PARTIAL, TS_MSG,
    TS_PER_LANG = TS_MSG + TOUR_N_MSG
};

/* Puts the app in tour step `step` (of the language `lang`) and names it; returns the frames to
   draw before the picture is taken, 0 when the tour is over. */
int app_tour(App *a, int lang, int step, char *name, size_t cap)
{
    if (step >= TS_PER_LANG)
        return 0;
    if (a->cfg.lang != (Lang)lang || !step) {
        a->cfg.lang = (Lang)lang;
        apply_language(a);
    }
    a->msg[0] = 0;
    a->msgNext[0] = 0;
    a->galConfirm = false;
    update_tour(UPD_NONE, UPD_CHK_NOT, UPD_ERR_NONE);
    g_tourFake = false;
    g_tourFreeze = false;
    int wait = 3;
    if (step == TS_LANG_FIRST) {
        a->langFirst = true;
        lang_scroll_to(lang);
        go(a, SCR_LANG, lang);
        snprintf(name, cap, "lang-first");
    } else if (step < TS_PANEL) {
        a->guidePage = step - TS_GUIDE;
        go(a, SCR_GUIDE, 0);
        snprintf(name, cap, "guide-%d", a->guidePage + 1);
    } else if (step >= TS_PANEL && step <= TS_PANEL_REC) {
        a->cfg.replay = step == TS_PANEL_REPLAY;   /* Replay on, 2 min */
        a->cfg.replaySec = step == TS_PANEL_REPLAY ? 120 : 30;
        if (step != TS_PANEL) {   /* the module running (Azahar has none): ready, or recording for 1:23 */
            memset(&g_tourSt, 0, sizeof(g_tourSt));
            g_tourSt.running = g_tourSt.readable = true;
            g_tourSt.state = step == TS_PANEL_REC ? REC_STATE_RECORDING : REC_STATE_IDLE;
            g_tourSt.recSeconds = 83;
            g_tourSt.framesTop = g_tourSt.framesBot = 1245;
            g_tourSt.recKb = 96 * 1024;
            g_tourFake = true;
            a->st = g_tourSt;   /* now: the module's status is read every 20 frames */
        }
        go(a, SCR_PANEL, step == TS_PANEL_REPLAY ? FOCUS_REPLAY : 0);
        static const char *const N[] = {"panel", "panel-replay", "panel-ready", "panel-recording"};
        snprintf(name, cap, "%s", N[step - TS_PANEL]);
    } else if (step == TS_FIRSTRUN) {
        go(a, SCR_FIRSTRUN, 0);
        snprintf(name, cap, "firstrun");
    } else if (step == TS_SETTINGS) {
        go(a, SCR_SETTINGS, 0);
        snprintf(name, cap, "settings");
    } else if (step < TS_LANG) {
        a->cfg.replay = false;
        a->cfg.replaySec = 30;
        const int g = (step - TS_GROUP) / GROUP_MAX, row = (step - TS_GROUP) % GROUP_MAX;
        if (row >= GROUP_N[g])
            return 1;   /* no such row: a frame, no picture worth keeping (named as a repeat) */
        a->cfg.recFromReplay = g == GRP_REPLAY && row == 3;   /* its last row: Replay on, the row on */
        a->cfg.replay = a->cfg.recFromReplay;
        a->setGroup = g;
        go(a, SCR_SETGROUP, row);
        snprintf(name, cap, "group-%d-%d", g + 1, row + 1);
    } else if (step == TS_LANG) {
        open_languages(a, SCR_SETTINGS, GRP_LANG);
        snprintf(name, cap, "lang");
    } else if (step < TS_HOTKEY) {
        support_tour(); /* the support topic with the real links, as GitHub gives them */
        a->helpTopic = step - TS_HELP;
        g_helpScroll = 0;
        help_scroll_to(a->helpTopic);
        a->back = SCR_PANEL;
        go(a, SCR_HELP, 0);
        snprintf(name, cap, "help-%02d", a->helpTopic + 1);
    } else if (step >= TS_HK_HOLD && step <= TS_HK_OK) {   /* R + SELECT held half a second, L + R, X + SELECT */
        open_hotkey(a, step == TS_HK_OK);
        hotkey_listen(a, step == TS_HK_OK);
        a->hkWaitRelease = false;
        g_tourFreeze = true;
        if (step == TS_HK_HOLD) {
            a->hkHeld = HK_R | HK_SELECT;
            a->hkSince = a->frame - 36;
        } else {
            a->hkReview = true;
            a->hkCand = step == TS_HK_BAD ? HK_L | HK_R : HK_X | HK_SELECT;
        }
        static const char *const N[3] = {"hotkey-hold", "hotkey-not-allowed", "hotkey-ok"};
        snprintf(name, cap, "%s", N[step - TS_HK_HOLD]);
    } else if (step == TS_HOTKEY || step == TS_HOTKEY2) {
        open_hotkey(a, step == TS_HOTKEY2);
        snprintf(name, cap, step == TS_HOTKEY ? "hotkey" : "hotkey-2");
    } else if (step == TS_GALLERY) {
        open_gallery(a, NULL);
        wait = 90; /* the list is read in the background */
        snprintf(name, cap, "gallery");
    } else if (step == TS_GAL_DELETE) {
        if (a->screen != SCR_GALLERY)
            open_gallery(a, NULL);
        a->galConfirm = true;
        snprintf(name, cap, "gallery-delete");
    } else if (step == TS_PLAYER) {   /* the newest recording, the buttons shown (tools/azahar: a synthetic one) */
        if (a->screen != SCR_GALLERY)
            open_gallery(a, NULL);
        gal_lock();
        const GalList *l = gal_list();
        GalItem it;
        int first = -1;   /* the newest recording (screenshots come first in the list now) */
        for (int i = 0; l->loaded && i < l->count && first < 0; i++)
            if (!gal_is_shot(&l->items[i]))
                first = i;
        const bool have = first >= 0;
        if (have)
            it = l->items[first];
        gal_unlock();
        if (have) {
            g_plInputs = true;
            open_player(a, &it);
            player_seek(1500);
            a->playerShowUntil = a->frame + 600;
        }
        wait = 150;
        snprintf(name, cap, "player-buttons");
    } else if (step >= TS_GAL_SHOTS && step <= TS_PHONE_SHOT) {
        /* screenshots (2.1; tools/azahar/shots.py put ours and Rosalina's on the card): the list in
           days, the same flat, the viewer (ours, then Rosalina's), Download */
        if (a->screen == SCR_PHONE)
            close_phone(a);
        if (a->screen != SCR_GALLERY && a->screen != SCR_SHOT)
            open_gallery(a, NULL);
        a->cfg.galDays = step != TS_GAL_FLAT;
        a->galFilter = step == TS_GAL_FLAT ? GF_ALL : GF_SHOTS;
        a->galTop = 0;
        gal_lock();
        const GalList *l = gal_list();
        const int want = step == TS_SHOT_LUMA ? GAL_LUMA : GAL_SHOT;
        GalItem it = {0};
        for (int i = 0; l->loaded && i < l->count; i++)
            if (l->items[i].kind == want || (step == TS_GAL_FLAT && i == 0)) {
                a->galSel = i;
                it = l->items[i];
                break;
            }
        gal_unlock();
        if (it.name[0])
            gal_want_preview(it.name);
        if (step == TS_SHOT_VIEW || step == TS_SHOT_LUMA) {
            open_shot(a);
            a->shotHintUntil = a->frame + 100000;
        } else if (step == TS_PHONE_SHOT && it.name[0])
            open_phone_shot(a, &it);
        else
            go(a, SCR_GALLERY, 0);
        wait = step == TS_GAL_SHOTS ? 120 : 60;
        static const char *const N[] = {"gallery-shots", "gallery-flat", "shot-view", "shot-rosalina", "phone-shot"};
        snprintf(name, cap, "%s", N[step - TS_GAL_SHOTS]);
    } else if (step == TS_HOTKEY3) {
        if (a->screen == SCR_PHONE)
            close_phone(a);
        a->cfg.galDays = true;
        open_hotkey(a, HK_STEP_SHOT);
        snprintf(name, cap, "hotkey-3");
    } else if (step == TS_LED || step == TS_LED_EV || step == TS_LED_SHOT) {   /* LED Studio: Recording, Saved, Screenshot */
        if (a->screen == SCR_PHONE)
            close_phone(a);
        open_led(a);
        if (step != TS_LED) {
            a->ledEvent = step == TS_LED_EV ? LED_EV_SAVED : LED_EV_SHOT;
            a->focus = LF_COLOR;
        }
        wait = 20;
        snprintf(name, cap, step == TS_LED ? "led" : step == TS_LED_EV ? "led-saved" : "led-shot");
    } else if (step == TS_PHONE) {   /* the Download screen (Azahar: no Wi-Fi, or the code when it has one) */
        if (a->screen == SCR_PLAYER)
            close_player(a);
        if (a->files.newest[0])
            open_phone(a, a->files.newest);
        wait = 120;
        snprintf(name, cap, "phone");
    } else if (step >= TS_UPDATE && step < TS_UNINSTALL) {
        const int k = step - TS_UPDATE;
        update_tour(TOUR_UPD[k].phase, TOUR_UPD[k].check, TOUR_UPD[k].error);
        if (TOUR_UPD[k].screen == SCR_SETGROUP) {
            a->setGroup = GRP_APP;
            go(a, SCR_SETGROUP, 0);
        } else
            go(a, TOUR_UPD[k].screen, TOUR_UPD[k].screen == SCR_SETTINGS ? GRP_APP : TOUR_UPD[k].screen == SCR_UPDATE ? 2 : 3);
        snprintf(name, cap, "%s", TOUR_UPD[k].name);
    } else if (step < TS_UNINSTALL) {
        if (a->screen == SCR_PLAYER)
            close_player(a);
        if (a->screen == SCR_PHONE)
            close_phone(a);
        const int k = step - TS_SDTEST;
        memset(&g_sdt, 0, sizeof(g_sdt));
        g_sdt.state = k == TS_SDT_IDLE ? SDT_IDLE : k == TS_SDT_RUN ? SDT_RUNNING : k == TS_SDT_FAILED ? SDT_FAILED : SDT_DONE;
        g_sdt.permille = 420;
        g_sdt.kbPerSec = k == TS_SDT_GOOD ? 9318 : k == TS_SDT_OK ? 5120 : 2867;
        g_sdt.slowestMs = k == TS_SDT_GOOD ? 41 : k == TS_SDT_OK ? 118 : 352;
        g_sdt.rc = (Result)0xC86044D2;
        go(a, SCR_SDTEST, 1);
        static const char *const N[TS_SDT_N] = {"sdtest", "sdtest-run", "sdtest-good", "sdtest-ok", "sdtest-slow", "sdtest-failed"};
        snprintf(name, cap, "%s", N[k]);
    } else if (step == TS_UNINSTALL) {
        go(a, SCR_UNINSTALL, 1);
        snprintf(name, cap, "uninstall");
    } else if (step == TS_UNINSTALLED || step == TS_UN_PARTIAL) {
        a->uninstallOk = step == TS_UNINSTALLED;
        go(a, SCR_UNINSTALLED, 0);
        snprintf(name, cap, "uninstalled%s", a->uninstallOk ? "" : "-partial");
    } else {
        const Str m = TOUR_MSG[step - TS_MSG];
        if (m == S_MSG_START_FAILED)
            snprintf(a->msg, sizeof(a->msg), T(m), "pm:app", 0xD8E06406ul);
        else if (m == S_MSG_CLIPS)
            snprintf(a->msg, sizeof(a->msg), T(m), 3);
        else if (m == S_MSG_REPLAY_ON)
            snprintf(a->msg, sizeof(a->msg), T(m), "X+SELECT", "30 s");
        else if (m == S_MSG_REPLAY_SPACE)
            snprintf(a->msg, sizeof(a->msg), T(m), "2 min", 2238u);
        else
            snprintf(a->msg, sizeof(a->msg), T(m), "Mario Kart 7");
        a->msgImportant = false;
        a->msgUntil = a->frame + 600;
        go(a, SCR_PANEL, 0);
        snprintf(name, cap, "msg-%02d", step - TS_MSG + 1);
    }
    return wait;
}
#endif
