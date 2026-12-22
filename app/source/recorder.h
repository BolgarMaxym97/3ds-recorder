/*
 * The rec3ds sysmodule seen from the app: install, start, stop, status, uninstall.
 * Files it owns:
 *   sdmc:/luma/sysmodules/0004013000F1D302.cxi   the recorder module (copied from romfs)
 *   sdmc:/3ds/recorder/config.ini, recorder.log  settings and log
 *   sdmc:/3ds/recorder/stats.ini                 what "Share statistics" has sent (stats.c)
 *   sdmc:/3ds/recorder/recordings/                recordings
 *   sdmc:/3ds/recorder/rec3ds-launch.3gx         launcher plugin (sysmod: extended-memory games)
 *   sdmc:/luma/titles/<ptm>/exheader.bin         launch on startup (written by the module; its path
 *                                                in /3ds/recorder/.autostart)
 */
#ifndef RECORDER_H
#define RECORDER_H

#include <3ds.h>
#include <stdbool.h>

#include "rec_paths.h"

#define REC_CXI_FS  "/luma/sysmodules/0004013000F1D302.cxi"
#define REC_DIR_FS  REC_PATH_DIR
#define SHOT_FILES_FS REC_PATH_SHOTS   /* the module's screenshots (2.1) */
#define LUMA_SHOTS_FS "/luma/screenshots"          /* Rosalina's */
#define REC_FILES_FS REC_PATH_RECORDINGS
#define REC_LAUNCH_FS REC_PATH_LAUNCH_3GX   /* launcher plugin (extended-memory games, Old 3DS) */
#define REC_APP_LOG_FS REC_PATH_DIR "/app.log"
#define REC_APP_LOG_OLD_FS REC_PATH_DIR "/app.old.log"
#define REC_APP_LOG REC_SDMC(REC_APP_LOG_FS)
#define REC_APP_LOG_OLD REC_SDMC(REC_APP_LOG_OLD_FS)
#define REC_LOG_MAX (256 * 1024)   /* a log past this moves to *.old.log when the app starts */

/* Appends a time-stamped line to REC_APP_LOG (diagnostics of the app itself). Any thread. */
void app_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* At start-up: rotates the log and writes the console line (model, region, Luma, versions); from
   then on lines wait in RAM and a log thread writes them (the UI never waits for the SD card). */
void app_log_start(void);
/* Writes the queued lines now (before app.log is read: Share Statistics, the diagnostics file). */
void app_log_flush(void);
/* At exit, after the other threads: the last lines written, then straight to the file again. */
void app_log_stop(void);
/* That console line, for the phone page's diagnostics file. */
const char *app_about(void);
/* The same facts one by one (for the statistics), set by app_log_start. */
typedef struct {
    char model[24];   /* "New 3DS XL" */
    char region[8];   /* "EUR" */
    char luma[16];    /* "13.5.0" */
    char kernel[16];  /* "2.58-0" */
    char sysLang[4];  /* the console's language: "ja" "en" "fr" "de" "it" "es" "zh" "ko" "nl" "pt" "ru" "tw" */
    int sysLangId;    /* the same as CFG_LANGUAGE_*, -1 unknown */
} AppConsole;
const AppConsole *app_console(void);

typedef enum { MODULE_MISSING, MODULE_DIFFERENT, MODULE_SAME } ModuleFile;

/* What the module reports through its shared page, plus whether it runs at all. */
typedef struct {
    bool running, readable;
    u32 state;               /* REC_STATE_* */
    u32 recSeconds, recKb, framesTop, framesBot, dropped, files;
    Result lastError;
    char lastFile[48];
    bool replayOn;           /* the module has the replay buffer on */
    s32 replayError;         /* REC_REPLAY_*: why it does not run though it is on */
    u32 clips;               /* clips saved since the module started */
    u32 autoState;           /* launch on startup: REC_AUTO_* (shared.h) */
    u32 shots;               /* screenshots taken since the module started (2.1; 0 from an older one) */
    char lastShot[32];
    u32 clipMissWhy;         /* the clip hotkey saved nothing since the app last looked (recorder_poll):
                                REC_CLIP_MISS_* (shared.h), 0 not (or a module older than 2.0.3) */
    bool prepSupported;
    u32 prepState, prepMb;
} RecStatus;

typedef struct {
    u32 count;
    u64 bytes;
    char newest[48];         /* file name, "" if none */
    u64 newestBytes;
} RecFiles;

void recorder_init(FS_Archive sd);
FS_Archive recorder_archive(void); /* the SD card archive opened in main() */
bool recorder_luma_modules_on(void);   /* Luma option "load external FIRMs and modules" */
bool recorder_luma_sd_mode(void);       /* Luma started from the SD card, not CTRNAND (where it looks for modules) */
bool recorder_luma_patching_on(void);  /* Luma option "enable game patching" (launch on startup needs it) */
u32 recorder_luma_version(void);
/* Below Luma3DS 13.2 the app cannot map the module's shared page (no status, Stop only through pm,
   Replay over the app: D1 2026-12-09, every start on 13.0.x / 13.1.x, normal from 13.2.1). 0 (no
   Luma, an emulator): not too old. */
#define REC_LUMA_MIN 0x0D0200u   /* 13.2.0, as recorder_luma_version gives it */
bool recorder_luma_too_old(void);        /* major << 16 | minor << 8 | build, 0 unknown */
ModuleFile recorder_module_file(void);
void recorder_status(RecStatus *out);
/* The same from the UI's loop, which also tells the module that the app is on the screen (the
   replay buffer pauses meanwhile: shared.h appBeat). Not from background threads: they run while
   the app is suspended too. */
void recorder_poll(RecStatus *out, bool panel);
/* The same beat from a thread, every second, so that a UI loop that stands still a few seconds does
   not let the replay buffer start over the app: started before the UI loop, stopped after it;
   recorder_beat_round() at each round of it. */
void recorder_beat_start(void);
void recorder_beat_round(void);
void recorder_beat_stop(void);
/* Recordings the module rebuilt at start-up from ones cut off by power loss / a crash: their
   number (0: none) and the last one's name; reported once. */
int recorder_take_recovered(char *name, size_t cap);
/* The recording that a power-off / restart of the console stopped (System Settings restart it on
   exit), told once: true and its name; *game: a game that needs more memory than usual closed and
   restarted an Old 3DS. */
bool recorder_take_system_stop(char *name, size_t cap, bool *game);
/* The module's note of a reboot that was no power-off (a game's memory mode, 2.1), taken (deleted):
   true when one was written in the last `maxMs` (a power-on after it is not the same session) */
bool recorder_take_reboot(u64 maxMs);
bool recorder_command(u32 cmd);         /* REC_CMD_* */
/* Installs (or updates) the module and starts it. Returns 0 or a Result; *msg names the step. */
Result recorder_install_and_start(const char **step);
bool recorder_stop(void);               /* asks the module to exit, saving a recording first */
void recorder_files(RecFiles *out);
u32 recorder_sd_free_mb(void);
/* Removes the module, settings, log (recordings if asked) and finally this app (3dsx file or
 * CIA title). Returns true when nothing is left. */
bool recorder_uninstall(bool recordings, const char *selfPath);

#endif
