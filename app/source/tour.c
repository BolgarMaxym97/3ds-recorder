/* The screen tour (make TOUR=1, tools/azahar/tour.sh). */
#include "app_int.h"

#ifdef UI_TOUR

/* ------------------------------------------------------------------ the screen tour (make TOUR=1) */

/* the toasts, each shown once on the panel */
static const Str TOUR_MSG[] = {
    S_MSG_STARTED, S_MSG_STOPPED, S_MSG_STOP_FAILED, S_MSG_START_FAILED, S_MSG_SYSTEM_STOP, S_MSG_GAME_STOP,
    S_MSG_RECOVERED, S_MSG_SOON, S_MSG_AUTO_ON, S_MSG_AUTO_OFF, S_MSG_AUTO_PATCHING, S_MSG_AUTO_SD_ERROR,
    S_MSG_AUTO_UNSUPPORTED, S_MSG_AUTO_FAILED, S_MSG_AUTO_LATER, S_MSG_REPLAY_ON, S_MSG_REPLAY_OFF,
    S_MSG_REPLAY_WRITE, S_MSG_REPLAY_SPACE, S_MSG_BOTTOM_BOTH, S_MSG_MAIN_BOTH, S_SDT_BUSY, S_DELETED, S_DEL_FAILED,
    S_MSG_CLIP_OFF, S_MSG_CLIP_NOT_HERE,
};
#define TOUR_N_MSG ((int)(sizeof(TOUR_MSG) / sizeof(*TOUR_MSG)))
#define TOUR_ROWS (GROUP_MAX * GRP_PAGES)   /* every row of every group in focus (its note on the top screen) */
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
    TS_LANG_FIRST, TS_GUIDE, TS_PANEL = TS_GUIDE + GUIDE_PAGES, TS_PANEL_REPLAY, TS_PANEL_READY, TS_PANEL_REC, TS_FIRSTRUN, TS_FIRSTRUN_LUMA, TS_SETTINGS, TS_GROUP,
    TS_LANG = TS_GROUP + TOUR_ROWS, TS_HELP, TS_HOTKEY = TS_HELP + HELP_TOPICS + 1, TS_HOTKEY2, TS_HK_HOLD, TS_HK_BAD, TS_HK_OK, TS_GALLERY, TS_GAL_SAVING, TS_GAL_JOINING, TS_GAL_DELETE, TS_GAL_MARKS, TS_GAL_DELETE_N,
    TS_PLAYER, TS_PHONE, TS_GAL_SHOTS, TS_GAL_FLAT, TS_SHOT_VIEW, TS_SHOT_LUMA, TS_PHONE_SHOT, TS_HOTKEY3, TS_HOTKEY4, TS_HOTKEY5, TS_LED, TS_LED_EV,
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
    gal_tour_marks(0);
    update_tour(UPD_NONE, UPD_CHK_NOT, UPD_ERR_NONE);
    g_tourFake = false;
    g_tourFreeze = false;
    a->lumaOld = false;   /* (TS_FIRSTRUN_LUMA pretends an old one) */
    a->lumaVersion = recorder_luma_version();
    g_tourWork = PW_NONE;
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
    } else if (step == TS_FIRSTRUN_LUMA) {   /* Luma3DS below 13.2 (Azahar has none: 13.1.2 pretended) */
        a->lumaVersion = 0x0D0102;
        a->lumaOld = true;
        go(a, SCR_FIRSTRUN, 0);
        snprintf(name, cap, "firstrun-luma-old");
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
        a->cfg.mic = g == GRP_MIC;   /* its page with the microphone on (Recording's row says so too) */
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
    } else if (step == TS_GAL_SAVING || step == TS_GAL_JOINING) {   /* a clip being copied, recordings being joined */
        g_tourWork = step == TS_GAL_SAVING ? PW_CLIP : PW_JOIN;
        a->galFilter = GF_ALL;
        gal_lock();
        const GalList *l = gal_list();
        for (int i = 0; l->loaded && i < l->count; i++)
            if (!gal_is_shot(&l->items[i])) {   /* the newest recording */
                a->galSel = i;
                snprintf(name, cap, "%s", l->items[i].name);
                break;
            }
        gal_unlock();
        gal_want_preview(name);
        wait = 60;
        snprintf(name, cap, step == TS_GAL_SAVING ? "gallery-saving" : "gallery-joining");
    } else if (step == TS_GAL_DELETE) {
        if (a->screen != SCR_GALLERY)
            open_gallery(a, NULL);
        a->galConfirm = true;
        snprintf(name, cap, "gallery-delete");
    } else if (step == TS_GAL_MARKS || step == TS_GAL_DELETE_N) {   /* several selected; asked about */
        gal_tour_marks(3);
        a->galSel = a->galTop = 0;   /* the marked ones in view */
        a->galConfirm = step == TS_GAL_DELETE_N;
        snprintf(name, cap, a->galConfirm ? "gallery-delete-n" : "gallery-marks");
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
    } else if (step == TS_HOTKEY4 || step == TS_HOTKEY5) {   /* one screen alone: set, being set (a clash) */
        snprintf(a->cfg.topHotkey, sizeof(a->cfg.topHotkey), "L+SELECT+UP");
        open_hotkey(a, HK_STEP_TOP);
        if (step == TS_HOTKEY5) {
            hotkey_listen(a, HK_STEP_BOTTOM);
            g_tourFreeze = true;
            a->hkReview = true;
            a->hkCand = HK_L | HK_SELECT | HK_UP;
        }
        snprintf(name, cap, step == TS_HOTKEY4 ? "hotkey-4" : "hotkey-5");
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
