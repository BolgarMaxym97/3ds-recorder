/* Home (the panel), first run and the guide. */
#include "app_int.h"

/* Home, bottom screen: the three modes as cards (each with a gear to its page; 2.1 added
   Screenshots, the cards got lower), three tiles, the bar of an update to install */
static const Rect HOME_REC = {10, 8, 300, 40}, HOME_REC_GEAR = {234, 15, 26, 26};
static const Rect HOME_REPLAY = {10, 52, 300, 40}, HOME_REPLAY_GEAR = {234, 59, 26, 26};
static const Rect HOME_SHOT = {10, 96, 300, 40}, HOME_SHOT_GEAR = {234, 103, 26, 26};
static const Rect HOME_TILE[3] = {{10, 142, 96, 64}, {112, 142, 96, 64}, {214, 142, 96, 64}};
static const Rect HOME_FOOT = {10, 212, 300, 20};

/* First run */
static const Rect FR_LATER = {12, 200, 96, 28};
static const Rect FR_START = {116, 200, 192, 28};

void panel_activate(App *a, int tile)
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
void toggle_shots(App *a)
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

void toggle_replay(App *a)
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

void update_panel(App *a, const Input *in)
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
    if (d == KEY_X && a->st.prepSupported && a->st.state == REC_STATE_IDLE &&
        !a->cfg.replay)
        recorder_command(REC_CMD_PREPARE);
    if ((d & KEY_Y) && a->files.newest[0]) { /* the last recording: straight into the player */
        open_gallery(a, a->files.newest);
        a->galAutoPlay = true;
    }
    if (d & KEY_SELECT)
        open_help(a, SCR_PANEL);
    if (d & KEY_START)
        a->quit = true;
}

void update_firstrun(App *a, const Input *in)
{
    const u32 d = in->down;
    const bool canStart = a->lumaModules && !a->lumaOld;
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

static const Rect GD_SKIP = {12, 198, 110, 30};
static const Rect GD_NEXT = {130, 198, 178, 30};

void open_guide(App *a, Screen after)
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

void update_guide(App *a, const Input *in)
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

/* the top screen alone still fills the card in 3D; the bottom one alone takes about half of it */
/* A 3D game's worst case: every frame C420 (a byte a pixel), the sound beside (PCM, 7.7 MB a minute).
   2D games and menus take much less (XR32 keeps only what changed). */
/* A 3D game at 30 fps fills what the SD card takes: ~5.4 MB/s while writing, both screens or the top
   one alone (Mario Kart 7, O3DS 0.10.x, 2026-11-09; 2.1 MB/s before 0.10, when the bottom screen
   paused whenever the card was behind). Menus and 2D games take much less: the estimate is the
   worst case. */
u32 mb_per_min(const App *a)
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

/* "Compacting clip 42% · 2 more" while replay clips are made into recordings, else "Joining recordings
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

bool clips_text(char *buf, size_t cap) { return clips_text_pm(buf, cap, NULL, NULL); }

/* Home, top screen (Redesign 2.0): one status (no pill repeating it), the background work as a
   strip, the chips, then the recent captures (or, while recording, what is recorded). */
void draw_panel_top(App *a)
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

void draw_firstrun_top(App *a)
{
    char val[64], gb[24];
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, T(S_FR_EYEBROW));
    ui_text(14, 25, 17, FONT_BOLD, COL_TEXT, T(S_FR_ALMOST));
    const u32 v = a->lumaVersion;
    if (v)
        snprintf(val, sizeof(val), T(a->lumaOld ? S_FR_LUMA_OLD : S_FR_LUMA_OK), (unsigned long)(v >> 16),
                 (unsigned long)((v >> 8) & 0xFF));
    check_row(58, v != 0 && !a->lumaOld, v == 0 || a->lumaOld, T(S_FR_LUMA), v ? val : T(S_FR_LUMA_UNKNOWN));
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

static const Str GUIDE_TITLE[GUIDE_PAGES] = {S_G1_TITLE, S_G2_TITLE, S_G3_TITLE, S_G4_TITLE};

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
void draw_guide_top(App *a)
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
void draw_guide_bottom(App *a)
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

void draw_panel_bottom(App *a)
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
    if (a->st.prepSupported && a->st.state == REC_STATE_IDLE && !a->cfg.replay) {
        if (a->st.prepState == PREP_WORKING)
            snprintf(buf, sizeof(buf), "SD %lu MiB · X Stop", (unsigned long)a->st.prepMb);
        else if (a->st.prepState == PREP_READY)
            snprintf(buf, sizeof(buf), "SD %lu MiB · X + Extra", (unsigned long)a->st.prepMb);
        else if (a->st.prepState == PREP_PARTIAL)
            snprintf(buf, sizeof(buf), "%s · SD %lu MiB", APP_VERSION, (unsigned long)a->st.prepMb);
        else
            snprintf(buf, sizeof(buf), "%s · X %s", APP_VERSION, a->st.prepState == PREP_FAILED ? "Retry SD" : "Prep SD");
    }
    ui_text_center(160, ky + 3, 8, FONT_REG, COL_DIM, buf);
}

void draw_firstrun_bottom(App *a)
{
    if (a->lumaOld) { /* no option to turn on: an update of Luma3DS itself */
        ui_text(12, 10, 11, FONT_BOLD, COL_TEXT, T(S_FR_LUMA_OLD_TITLE));
        ui_text_wrap(12, 32, 296, 10, FONT_REG, COL_SOFT, T(S_FR_LUMA_OLD_BODY));
        float hx = 12;
        hx += ui_key_hint(hx, 176, "X", T(S_LANGUAGE)) + 12;
        hx += ui_key_hint(hx, 176, "B", T(S_LATER)) + 12;
        ui_key_hint(hx, 176, "START", T(S_EXIT));
        button(FR_LATER, T(S_LATER), 0, a->focus == 0);
        button(FR_START, T(S_START), 3, false);
        return;
    }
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
