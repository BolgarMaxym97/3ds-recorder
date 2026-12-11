/*
 * The control app's screens (design/ui-studio.html, variant B): control panel, first run,
 * help, settings (groups: recording, recorder, app; the language list), uninstall.
 */
#ifndef APP_H
#define APP_H

#include <3ds.h>
#include <stdbool.h>

#include "config.h"
#include "recorder.h"

typedef struct {
    u32 down, held;
    bool tapped;
    int tap_x, tap_y;
    bool touching;          /* a finger on the screen now, at touch_y (dragging a list) */
    int touch_y;
} Input;

typedef enum { SCR_PANEL, SCR_FIRSTRUN, SCR_HELP, SCR_SETTINGS, SCR_HOTKEY, SCR_GALLERY, SCR_PLAYER, SCR_PHONE, SCR_UNINSTALL, SCR_UNINSTALLED, SCR_GUIDE, SCR_LANG, SCR_SETGROUP, SCR_SDTEST, SCR_UPDATE, SCR_LED, SCR_SHOT } Screen;

typedef struct {
    Screen screen, back;
    int backFocus;          /* focus to restore on the screen help returns to */
    int focus;              /* focused element of the bottom screen */
    int helpTopic;
    int guidePage;
    Screen afterGuide;      /* where the guide goes when it is done */
    int setGroup;           /* the settings group open in SCR_SETGROUP (GRP_*) */
    bool langFirst;         /* the language list is the first run's (a Continue button, then the guide) */
    Screen langBack;        /* where the language list goes back to otherwise */
    int langBackFocus;
    bool setFromHome;       /* a mode's page opened by the gear on its Home card: B goes back there */
    bool new3ds;
    Config cfg;
    RecStatus st;
    RecFiles files;
    u32 sdFreeMb, lumaVersion;
    bool lumaModules;
    bool lumaOld;           /* Luma3DS below 13.2 (recorder_luma_too_old): the first-run screen says to update */
    ModuleFile moduleFile;
    u32 frame;
    char msg[512];   /* UTF-8: Ukrainian takes two bytes a letter */
    u32 msgUntil;           /* frame number */
    bool msgImportant;      /* why a recording stopped: not covered by the next message */
    char msgNext[512];      /* shown when the important one is over */
    /* an action that blocks (start / stop the module) runs one frame after its "busy" text is shown */
    int pending;
    const char *busy;
    bool deleteRecordings, uninstallOk;
    /* hotkey capture: held = buttons down now, cand = the captured combination */
    u32 hkHeld, hkCand, hkSince;
    bool hkReview, hkWaitRelease;
    bool hkCapture;         /* the hotkey screen listens for a new combination (A or a tap on a row); else D-pad picks a row */
    int hkStep;             /* 0: the recording hotkey, then 1: the replay hotkey (saves a clip) */
    /* gallery: selected row, first visible row, the list version seen, delete confirmation */
    int galSel, galTop;
    int galFilter;
    int ledEvent;           /* LED Studio: the event being set (LED_EV_*) */
    u32 ledDirtyFrame;      /* LED Studio: frame of the last change not yet in config.ini (0: none, led_flush) */          /* GF_*: all, recordings, Replay clips */
    u32 galVersion, galPreviewVersion;
    bool galConfirm;
    bool galDeleting;      /* a deletion runs in the background (no second one meanwhile) */
    int galConfirmFocus;
    char galOpen[32];       /* select this recording when the list arrives (from the panel) */
    bool galAutoPlay;       /* ... and play it */
    u32 playerShowUntil;    /* frame until which the player's controls stay up */
    char phoneName[32];     /* the recording offered to the phone */
    char phoneShot[2][96];  /* or a screenshot's files (2.1): SD paths, "" none */
    u32 shotHintUntil;      /* the screenshot viewer shows its keys until this frame */
    bool phoneFromShot;     /* Download was opened from the viewer: back there */
    u32 shotsSeen;          /* the module's screenshot count last seen: a new one says so */
    u32 galShotsSeen;       /* the same, when the Gallery read its list: a new one reads it again */
    u32 galClipsDone;       /* prepare_clips_done() when the gallery read its list */
    bool replayWarned;      /* "no room for the replay" was shown this session */
    u32 autoWait;           /* launch on startup was switched on: the module's answer is awaited until this frame (0: not) */
    bool autoWarned;        /* "launch on startup needs a Luma option" was shown this session */
    bool quit;
    char selfPath[256];
} App;

void app_init(App *a, const char *selfPath);
void app_update(App *a, const Input *in);
void app_draw_top(App *a);
void app_draw_bottom(App *a);
void app_exit(App *a);
/* The lid opened again (main loop): the Download screen's server starts over, its key the same */
void app_lid_opened(App *a);
/* ZL / ZR can be read (New 3DS, ir:rst): the hotkey editor offers them */
void app_set_zlzr(bool on);
#ifdef UI_TOUR
int app_tour(App *a, int lang, int step, char *name, size_t cap);
#endif

#endif
