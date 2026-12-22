/* The app's frame: SD info thread, toasts, navigation, start-up and exit, the worker thread, input routing and drawing per screen. */
#include "app_int.h"
#include <errno.h>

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
LightLock g_infoLock;
static LightEvent g_infoWake;
static SdInfo g_infoSnap;
static volatile u32 g_infoSeq;
static volatile bool g_infoQuit;
static u32 g_infoSeen;

/* The module file is compared (2 x 138 KB read) only when asked: it changes only by this app's own
   start / uninstall. Every 2 s that read cost the player frames (O3DS 2026-11-05). */
static volatile bool g_infoModuleWanted;
volatile bool g_infoHold;    /* the player reads the card: no SD reads meanwhile */

static void info_read(SdInfo *i, bool module)
{
    recorder_files(&i->files);
    i->sdFreeMb = recorder_sd_free_mb();
    if (module)
        i->moduleFile = recorder_module_file();
    i->lumaModules = recorder_luma_modules_on();
}

/* The panel's "last recording" thumbnail: decoded by the info thread when the newest file changes. */
u16 *g_lastThumb;           /* GAL_LAST_W x GAL_LAST_H, tiled; under g_infoLock */
char g_lastName[48];        /* which recording it shows (RecFiles.newest); empty: none */
bool g_lastOk;
u32 g_lastSeq, g_lastSeen;
C3D_Tex g_lastTex;
bool g_lastTexOk;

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

static void say_important(App *a, const char *text);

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
bool g_tourFake;   /* the tour shows module states Azahar cannot have (no Luma there) */
bool g_tourFreeze; /* the tour holds a screen's state as it set it (no buttons are pressed) */
RecStatus g_tourSt;
#endif
/* Module state now; with files, also asks the info thread for a fresh SD snapshot. */
void refresh(App *a, bool files)
{
    const bool prepPage = a->screen == SCR_PANEL ||
        (a->screen == SCR_SETGROUP && (a->setGroup == GRP_ADVANCED ||
         (a->setGroup == GRP_REPLAY && a->cfg.replay)));
    recorder_poll(&a->st, prepPage && !a->quit && !a->pending);   /* also tells the module the app is on the screen */
#ifdef UI_TOUR
    if (g_tourFake)
        a->st = g_tourSt;
#endif
    autostart_tick(a);
    /* Recording errors survive returning to HOME. Report the last SD
       failure once, even if the user only opens the app after the stop. */
    static Result notified;
    if (a->st.readable && a->cfg.guideSeen && a->st.lastError != notified) {
        notified = a->st.lastError;
        if (R_FAILED(notified) && (u32)notified != 0xE0000002u && (u32)notified != 0xE0000004u &&
            (u32)notified != 0xE0000017u) { /* (17: no picture came, nothing wrong with the card) */
            char msg[256];
            if ((u32)notified == 0xE0000018u) /* CUT_KEPT_RC (sysmod recovery.c) */
                snprintf(msg, sizeof(msg), "%s", T(S_MSG_CUT_KEPT));
            else
                snprintf(msg, sizeof(msg), T(S_SDT_FAIL), (unsigned long)notified);
            say_important(a, msg);
        }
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
    /* the clip hotkey saved nothing (red three times), here or since this app was last open: why
       (2.0.2 logs: mostly pressed in the HOME Menu or in this app, where Replay does not run) */
    if (a->st.clipMissWhy && a->cfg.guideSeen)
        say(a, T(a->st.clipMissWhy == REC_CLIP_MISS_OFF ? S_MSG_CLIP_OFF : S_MSG_CLIP_NOT_HERE));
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

void say(App *a, const char *text)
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

void go(App *a, Screen s, int focus)
{
    static const char *const names[] = {"panel", "firstrun", "help", "settings", "hotkey", "gallery", "player",
                                        "download", "uninstall", "uninstalled", "guide", "lang", "settings group", "sd test", "update", "led", "screenshot"};
    if (s != a->screen || !a->frame)
        app_log("screen: %s", (unsigned)s < sizeof(names) / sizeof(names[0]) ? names[s] : "?");
    a->screen = s;
    a->focus = focus;
}

/* The console turned off / restarted mid-recording (the module left a note): say so once. */
void tell_system_stop(App *a)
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

/* 2.1's first start: config.ini has no screenshot_hotkey yet. Y + SELECT, unless one of the user's
   own hotkeys holds it (or it holds one): then the next free one, said once. Written either way, so
   the module and the app read the same. */
/* config.ini into a->cfg. A config.ini from a New 3DS on an Old 3DS: 45 / 60 fps are 30 here (the
   module records 30, LoadConfig), the file keeps them for the New 3DS. */
void app_config_load(App *a)
{
    config_load(&a->cfg);
    if (!a->new3ds && a->cfg.fps > 30)
        a->cfg.fps = 30;
}

/* A hotkey with ZL / ZR (a config.ini from a New 3DS) can never be pressed on an Old 3DS: each such
   one becomes its default (the module keeps its default for them too, LoadConfig). */
static void zlzr_hotkeys_fit(App *a)
{
    if (a->new3ds)
        return;
    static const char *const KEYS[3] = {"hotkey", "replay_hotkey", "screenshot_hotkey"};
    bool changed = false;
    for (int step = 0; step < 3; step++) {
        const u32 rec = hk_mask(a->cfg.hotkey), replay = hk_mask(a->cfg.replayHotkey), shot = hk_mask(a->cfg.shotHotkey);
        const u32 m = step == 0 ? rec : step == 1 ? replay : shot;
        if (!(m & HK_ZLZR))
            continue;
        const u32 pick = step == 0 ? hk_mask(HK_DEFAULT) : step == 1 ? hk_replay_default(rec, shot) : hk_shot_default(rec, replay);
        char cfg[48];
        hk_text(pick, cfg, sizeof(cfg));
        app_log("setting: %s=%s (ZL / ZR: none on an Old 3DS)", KEYS[step], cfg);
        config_set(KEYS[step], cfg);
        app_config_load(a);
        changed = true;
    }
    if (changed)
        recorder_command(REC_CMD_RELOAD);
}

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
    app_config_load(a);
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
    app_config_load(a);
    apply_language(a);
    a->lumaVersion = recorder_luma_version();
    a->lumaOld = recorder_luma_too_old();
    SdInfo first; /* the first screen needs it: read once here, then by the info thread */
    info_read(&first, true);
    g_infoSnap = first;
    info_apply(a, &first);
    recorder_status(&a->st);
    a->shotsSeen = a->st.shots;
    shot_hotkey_migrate(a);
    zlzr_hotkeys_fit(a);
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
    prepare_set_voice(a->cfg.micVolume, a->cfg.gameVolume, a->cfg.micFilter);   /* the voice (recordings with one) */
    server_set_voice(a->cfg.micVolume, a->cfg.gameVolume, a->cfg.micFilter);
    player_set_voice(a->cfg.micVolume, a->cfg.gameVolume, a->cfg.micFilter);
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
    const bool autoStart = (!a->st.running || outdated) && a->lumaModules && !a->lumaOld;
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
    if (a->lumaOld)   /* (Share Statistics: tells these consoles apart) */
        app_log("Luma %lu.%lu.%lu below 13.2: the module's page cannot be mapped; first-run screen", (unsigned long)(a->lumaVersion >> 16),
                (unsigned long)(a->lumaVersion >> 8 & 0xFF), (unsigned long)(a->lumaVersion & 0xFF));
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
            app_config_load(a);
        }
        a->pending = ACT_START;
        a->busy = T(S_STATE_STARTING);
    }
    /* (old Luma: the screen that says to update it, at every launch, even with the module running) */
    const Screen next = (a->st.running || autoStart) && !a->lumaOld ? SCR_PANEL : SCR_FIRSTRUN;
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

static Thread g_worker;
static bool g_workOk;
static char videoKey[24], videoValue[24];

/* Only settings with no immediate side effects. The screen keeps drawing
   until the worker has persisted the value, then reloads the module. */
void save_video_setting(App *a, const char *key, const char *value)
{
    app_log("setting: %s=%s (worker)", key, value);
    snprintf(videoKey, sizeof(videoKey), "%s", key);
    snprintf(videoValue, sizeof(videoValue), "%s", value);
    a->pending = ACT_CONFIG;
    a->busy = T(S_STATE_SAVING);
}

void app_exit(App *a)
{
    if (a->pending == ACT_CONFIG) {
        if (g_worker) {
            threadJoin(g_worker, U64_MAX);
            threadFree(g_worker);
            g_worker = NULL;
        } else
            g_workOk = config_set(videoKey, videoValue);
        if (g_workOk)
            recorder_command(REC_CMD_RELOAD);
        a->pending = ACT_NONE;
    }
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
static volatile bool g_workDone;
static int g_workAct;
static Result g_workRc;
static const char *g_workStep;
static const App *g_workApp;

static void worker_main(void *arg)
{
    (void)arg;
    if (g_workAct == ACT_CONFIG) {
        errno = 0;
        g_workOk = config_set(videoKey, videoValue);
        g_workRc = g_workOk ? 0 : (Result)(errno ? errno : EIO);
    } else if (g_workAct == ACT_START)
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
    if (act == ACT_CONFIG) {
        if (g_workOk) {
            app_config_load(a);
            recorder_command(REC_CMD_RELOAD);
        } else {
            snprintf(buf, sizeof(buf), T(S_SDT_FAIL), (unsigned long)g_workRc);
            say(a, buf);
        }
    } else if (act == ACT_START) {
        g_infoModuleWanted = true; /* the module file may have been installed */
        refresh(a, true);
        if (R_SUCCEEDED(g_workRc)) {
            say(a, T(S_MSG_STARTED));
            if (a->screen == SCR_FIRSTRUN)
                go(a, SCR_PANEL, 0);
        } else if (g_workRc == -4) {
            app_log("start refused: Luma below 13.2: first-run screen");
            a->lumaOld = true;
            go(a, SCR_FIRSTRUN, 0);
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
    if (!a->pending && a->frame % 30 == 0 && (!a->msg[0] || a->frame > a->msgUntil)) {
        const u32 gap = prepare_take_gap();
        if (gap) {
            char msg[96];
            snprintf(msg, sizeof(msg), !strcmp(LANGS[a->cfg.lang].code, "uk") ?
                     "Replay → запис. Пропуск %lu мс" : "Replay to recording gap %lu ms",
                     (unsigned long)gap);
            say(a, msg);
        }
    }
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
