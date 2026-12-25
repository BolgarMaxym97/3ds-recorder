/* Settings: the groups, their rows and choices, the mode pages. */
#include "app_int.h"

/* Replay: the two files the module keeps for replay_sec (sysmod ReplayBytesFor: replay_sec x 8.5 MB/s in 16 MB
   steps, at least 128 MB, plus a 512 KB header each) and the recorder's reserve: 30 s, 700 MB, as before */
u32 replay_need_mb(int sec)
{
    u32 mb = ((u32)sec * 17u / 2u + 15u) / 16u * 16u;
    if (mb < 128u)
        mb = 128u;
    return 2u * mb + 190u;
}

#define GROUP_VIEW 7   /* rows on the screen at once; a longer page scrolls with the focus */
static const int GROUP_ROWS[GRP_PAGES][GROUP_MAX] = {
    [GRP_RECORDING] = {ROW_HOTKEY, ROW_FPS, ROW_SCREENS, ROW_MAIN_SCREEN, ROW_BOTTOM_FPS, ROW_QUALITY, ROW_SOUND, ROW_MIC,
                       ROW_INPUTS, ROW_SKIP_SHORT, ROW_AUTOSTART},
    [GRP_REPLAY] = {ROW_REPLAY, ROW_REPLAY_HOTKEY, ROW_REPLAY_LEN, ROW_REC_FROM_REPLAY},
    [GRP_SHOTS] = {ROW_SHOTS, ROW_SHOT_HOTKEY, ROW_SHOT_SCREENS},
    [GRP_LEDS] = {ROW_LED},
    [GRP_APP] = {ROW_UPDATES, ROW_CONVERT, ROW_MP4_INPUTS, ROW_GAL_DAYS, ROW_LID, ROW_STATS, ROW_SDTEST, ROW_ADVANCED, ROW_UNINSTALL},
    [GRP_ADVANCED] = {ROW_PREP_SD},
    [GRP_MIC] = {ROW_MIC_ON, ROW_MIC_VOL, ROW_GAME_VOL, ROW_MIC_FILTER},
};

static Rect grp_card(int i) { return (Rect){10, 33 + i * 34.0f, 300, 31}; }   /* 6 groups: down to y 234 */
/* the first row on the screen of a page longer than GROUP_VIEW: the focus kept in view */
static int group_top(int n, int focus)
{
    const int top = focus - 3;
    return n <= GROUP_VIEW || top < 0 ? 0 : top > n - GROUP_VIEW ? n - GROUP_VIEW : top;
}
/* 6 rows: down to y 210; 7 a little closer: down to y 227 */
static Rect set_row_n(int i, int n) { return n > 6 ? (Rect){10, 34 + i * 28.0f, 300, 25} : (Rect){10, 34 + i * 30.0f, 300, 26}; }
Rect set_row(int i) { return set_row_n(i, 6); }

static const Rect SET_MODE = {278, 7, 32, 18};   /* a mode page's own switch, right of its title */

/* ------------------------------------------------------------------ settings */

/* A setting stepped through quickly (the LED studio: ~12 lines a visit, D1 2026-12-10) logs once in
   3 s; the report carries config.ini as it ends up. */
static void log_setting(const char *key, const char *value)
{
    static char last[24];
    static u64 lastAt;
    const u64 now = osGetTime();
    if (strcmp(key, last) == 0 && now >= lastAt && now - lastAt < 3000)
        return;
    snprintf(last, sizeof(last), "%s", key);
    lastAt = now;
    app_log("setting: %s=%s", key, value);
}

void apply_setting(App *a, const char *key, const char *value)
{
    log_setting(key, value);
    config_set(key, value);
    app_config_load(a);
    recorder_command(REC_CMD_RELOAD); /* the module reads it now, or after a running recording */
}

/* several at once: one write of the file, one reload in the module (a LED preset: 5 keys) */
void apply_settings(App *a, const char *const *keys, const char *const *values, int n)
{
    for (int i = 0; i < n; i++)
        log_setting(keys[i], values[i]);
    config_set_many(keys, values, n);
    app_config_load(a);
    recorder_command(REC_CMD_RELOAD);
}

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
const char *replay_len_label(int sec, char *buf, size_t cap)
{
    if (sec >= 60)
        snprintf(buf, cap, T(S_UNIT_MIN), sec / 60);
    else
        snprintf(buf, cap, T(S_UNIT_SEC), sec);
    return buf;
}

static void step_replay_len(App *a, int dir, bool wrap);

/* Microphone: the volumes the player and the MP4s mix a voice with (voice_mix.h), percent */
static const int MIC_VOL[4] = {50, 100, 150, 200};
static const int GAME_VOL[5] = {0, 10, 20, 50, 100};
static const char *const MIC_VOL_LABEL[4] = {"50%", "100%", "150%", "200%"};
static const char *const GAME_VOL_LABEL[5] = {"0%", "10%", "20%", "50%", "100%"};

static int vol_index(const int *v, int n, int now, int dflt)
{
    for (int i = 0; i < n; i++)
        if (v[i] == now)
            return i;
    return dflt;
}

/* the voice's settings to the player, the MP4s and the phone page */
static void voice_apply(const App *a)
{
    prepare_set_voice(a->cfg.micVolume, a->cfg.gameVolume, a->cfg.micFilter);
    server_set_voice(a->cfg.micVolume, a->cfg.gameVolume, a->cfg.micFilter);
    player_set_voice(a->cfg.micVolume, a->cfg.gameVolume, a->cfg.micFilter);
}

static bool row_seg(const App *a, int row, Seg *g)
{
    switch (row) {
    case ROW_MIC_VOL:
        *g = (Seg){{MIC_VOL_LABEL[0], MIC_VOL_LABEL[1], MIC_VOL_LABEL[2], MIC_VOL_LABEL[3]}, 4, vol_index(MIC_VOL, 4, a->cfg.micVolume, 1), -1};
        return true;
    case ROW_GAME_VOL:
        *g = (Seg){{GAME_VOL_LABEL[0], GAME_VOL_LABEL[1], GAME_VOL_LABEL[2], GAME_VOL_LABEL[3], GAME_VOL_LABEL[4]}, 5,
                   vol_index(GAME_VOL, 5, a->cfg.gameVolume, 2), -1};
        return true;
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
    case ROW_MIC_VOL:
    case ROW_GAME_VOL: {
        const int v = row == ROW_MIC_VOL ? MIC_VOL[opt] : GAME_VOL[opt];
        if (v != (row == ROW_MIC_VOL ? a->cfg.micVolume : a->cfg.gameVolume)) {
            char s[8];
            snprintf(s, sizeof(s), "%d", v);
            apply_setting(a, row == ROW_MIC_VOL ? "mic_volume" : "game_volume", s);
            voice_apply(a);
        }
        break;
    }
    case ROW_FPS:
        if (FPS_VALUE[opt] != a->cfg.fps) {
            char v[8];
            snprintf(v, sizeof(v), "%d", FPS_VALUE[opt]);
            save_video_setting(a, "fps", v);
        }
        break;
    case ROW_SCREENS:
        if (opt != a->cfg.screens) {
            static const char *const V[3] = {"both", "top", "bottom"};
            save_video_setting(a, "screens", V[opt]);
        }
        break;
    case ROW_SHOT_SCREENS:
        if (opt != a->cfg.shotScreens) {
            static const char *const V[3] = {"both", "top", "bottom"};
            save_video_setting(a, "screenshot_screens", V[opt]);
        }
        break;
    case ROW_QUALITY:
        if ((opt == 1) != a->cfg.lossless)
            save_video_setting(a, "quality", opt == 1 ? "lossless" : "auto");
        break;
    case ROW_LED: {
        static const char *const V[3] = {"pulse", "solid", "off"};
        static const int L[3] = {2, 1, 0};
        if (L[opt] != a->cfg.led)
            save_video_setting(a, "led", V[opt]);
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
            save_video_setting(a, "main_screen", opt == 1 ? "bottom" : "top");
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
    save_video_setting(a, "replay_sec", v);
}

static void set_mp4_inputs(App *a, bool on)
{
    if (on == a->cfg.mp4Inputs)
        return;
    apply_setting(a, "mp4_inputs", on ? "on" : "off");
    prepare_set_inputs(on);
    server_set_inputs(on);
}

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
    save_video_setting(a, "bottom_fps", v);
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

static void set_mic(App *a, bool on)
{
    if (on != a->cfg.mic)
        save_video_setting(a, "mic", on ? "on" : "off");
}

static void set_mic_filter(App *a, bool on)
{
    if (on == a->cfg.micFilter)
        return;
    apply_setting(a, "mic_filter", on ? "on" : "off");
    voice_apply(a);
}

static bool prep_available(const App *a)
{
    return a->st.prepSupported && a->st.state == REC_STATE_IDLE && !a->cfg.replay && !a->st.replayOn;
}

static void settings_activate(App *a, int row)
{
    Seg g;
    if (row_seg(a, row, &g)) {
        choose(a, row, (g.sel + 1) % g.n);
    } else if (row == ROW_ADVANCED) {
        a->setGroup = GRP_ADVANCED;
        go(a, SCR_SETGROUP, 0);
    } else if (row == ROW_PREP_SD) {
        if (prep_available(a) && !recorder_command(REC_CMD_PREPARE))
            say(a, T(S_PH_RETRY));
    } else if (row == ROW_MIC) {
        a->setGroup = GRP_MIC;
        go(a, SCR_SETGROUP, 0);
    } else if (row == ROW_MIC_ON)
        set_mic(a, !a->cfg.mic);
    else if (row == ROW_MIC_FILTER)
        set_mic_filter(a, !a->cfg.micFilter); else if (row == ROW_BOTTOM_FPS)
        step_bottom_fps(a, 1, true);
    else if (row == ROW_REPLAY_LEN)
        step_replay_len(a, 1, true);
    else if (row == ROW_INPUTS)
        save_video_setting(a, "inputs", a->cfg.inputs ? "off" : "on");
    else if (row == ROW_SKIP_SHORT)
        save_video_setting(a, "skip_short", a->cfg.skipShort ? "off" : "on");
    else if (row == ROW_MP4_INPUTS)
        set_mp4_inputs(a, !a->cfg.mp4Inputs);
    else if (row == ROW_SDTEST)
        open_sdtest(a);
    else if (row == ROW_UPDATES)
        go(a, SCR_UPDATE, 2);
    else if (row == ROW_SOUND)
        save_video_setting(a, "audio", a->cfg.audio ? "off" : "on");
    else if (row == ROW_AUTOSTART)
        set_autostart(a, !a->cfg.autostart);
    else if (row == ROW_LID)
        save_video_setting(a, "lid_work", a->cfg.lidWork ? "off" : "on");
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
    if (a->screen != SCR_SETGROUP || a->setGroup == GRP_LANG || a->setGroup >= GRP_PAGES || a->focus < 0 || a->focus >= GROUP_N[a->setGroup])
        return -1;
    return GROUP_ROWS[a->setGroup][a->focus];
}

/* back into a group at one of its rows (from the hotkey and uninstall screens) */
void open_group_at(App *a, int group, int row)
{
    a->setGroup = group;
    int f = 0;
    for (int i = 0; i < GROUP_N[group]; i++)
        if (GROUP_ROWS[group][i] == row)
            f = i;
    go(a, SCR_SETGROUP, f);
}

void update_settings(App *a, const Input *in)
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

void update_setgroup(App *a, const Input *in)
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
            save_video_setting(a, "audio", on ? "on" : "off");
        else if (row == ROW_INPUTS && on != a->cfg.inputs)
            save_video_setting(a, "inputs", on ? "on" : "off");
        else if (row == ROW_SKIP_SHORT && on != a->cfg.skipShort)
            save_video_setting(a, "skip_short", on ? "on" : "off");
        else if (row == ROW_MP4_INPUTS)
            set_mp4_inputs(a, on);
        else if (row == ROW_AUTOSTART)
            set_autostart(a, on);
        else if (row == ROW_LID && on != a->cfg.lidWork)
            save_video_setting(a, "lid_work", on ? "on" : "off");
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
        else if (row == ROW_MIC_ON)
            set_mic(a, on);
        else if (row == ROW_MIC_FILTER)
            set_mic_filter(a, on);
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
        if (a->setGroup == GRP_ADVANCED)
            open_group_at(a, GRP_APP, ROW_ADVANCED);
        else if (a->setGroup == GRP_MIC)   /* a page under Recording */
            open_group_at(a, GRP_RECORDING, ROW_MIC);
        else if (a->setFromHome) /* back to the card whose gear opened it */
            go(a, SCR_PANEL, a->setGroup == GRP_REPLAY ? FOCUS_REPLAY_GEAR : a->setGroup == GRP_SHOTS ? FOCUS_SHOT_GEAR : FOCUS_REC_GEAR);
        else
            go(a, SCR_SETTINGS, a->setGroup);
    }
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

void draw_settings_top(App *a)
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
    if (row == ROW_PREP_SD || row == ROW_ADVANCED)
        snprintf(note, sizeof(note), "%s", T(S_PREP_SD_NOTE));
    else if (row == ROW_AUTOSTART)   /* what the row does, while it is in focus */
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
    else if (row == ROW_SKIP_SHORT)
        snprintf(note, sizeof(note), "%s", T(S_SKIP_SHORT_NOTE));
    else if (row == ROW_MP4_INPUTS)
        snprintf(note, sizeof(note), "%s", T(S_MP4_INPUTS_NOTE));
    else if (row == ROW_SDTEST)
        snprintf(note, sizeof(note), "%s", T(S_SDTEST_NOTE));
    else if (row == ROW_UPDATES)
        snprintf(note, sizeof(note), "%s", T(S_UPD_NOTE));
    else if (row == ROW_HOTKEY)
        snprintf(note, sizeof(note), "%s\n%s", T(S_HK_RULES), T(S_HK_SCREENS_NOTE));
    else if (row == ROW_REPLAY_HOTKEY)
        snprintf(note, sizeof(note), "%s", T(S_HK_RULES));
    else if (row == ROW_REPLAY)
        snprintf(note, sizeof(note), "%s", T(S_REPLAY_NOTE));
    else if (row == ROW_REC_FROM_REPLAY)
        snprintf(note, sizeof(note), "%s", T(S_REC_FROM_REPLAY_NOTE));
    else if (row == ROW_LED)
        snprintf(note, sizeof(note), "%s", T(S_H2_BODY));
    else if (row == ROW_MIC || row == ROW_MIC_ON)
        snprintf(note, sizeof(note), "%s", T(S_MIC_NOTE));
    else if (row == ROW_MIC_VOL || row == ROW_GAME_VOL)
        snprintf(note, sizeof(note), "%s", T(S_MIC_VOL_NOTE));
    else if (row == ROW_MIC_FILTER)
        snprintf(note, sizeof(note), "%s", T(S_MIC_FILTER_NOTE));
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

void settings_header(const char *title)
{
    ui_rrect(SET_BACK.x, SET_BACK.y, SET_BACK.w, SET_BACK.h, 6, COL_SURFACE);
    ui_icon(ICON_BACK, SET_BACK.x + 10.5f, SET_BACK.y + 10.5f, 12, COL_TEXT);
    ui_text(38, 8, 11, FONT_BOLD, COL_TEXT, title);
}

static const Str GROUP_NAME[GRP_COUNT] = {S_TILE_RECORDER, S_GAL_CLIP, S_SHOTS, S_LED, S_GRP_APP, S_LANGUAGE};

static const char *group_name(int group)
{
    return group == GRP_LANG ? language_label() : group == GRP_ADVANCED ? T(S_ADVANCED) : group == GRP_MIC ? T(S_MIC) : T(GROUP_NAME[group]);
}

/* what a group holds now, one line under its name */
static void group_summary(const App *a, int grp, char *buf, size_t cap)
{
    static const Str SCREENS[3] = {S_BOTH, S_TOP, S_BOTTOM};
    char hk[48];
    switch (grp) {
    case GRP_RECORDING:
        hk_label(hk_mask(a->cfg.hotkey), hk, sizeof(hk));
        snprintf(buf, cap, "%d fps · %s · %s · %s%s%s · %s%s%s", a->cfg.fps, T(SCREENS[a->cfg.screens]),
                 T(a->cfg.lossless ? S_Q_LOSSLESS : S_Q_AUTO), T(a->cfg.audio ? S_SOUND_ON : S_SOUND_OFF),
                 a->cfg.mic ? " · " : "", a->cfg.mic ? T(S_MIC) : "", hk,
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

void draw_settings_bottom(App *a)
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

void draw_setgroup_bottom(App *a)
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
        [ROW_MIC] = S_MIC,                 [ROW_MIC_ON] = S_MIC_ON,       [ROW_MIC_VOL] = S_MIC_VOL,
        [ROW_GAME_VOL] = S_GAME_VOL,       [ROW_MIC_FILTER] = S_MIC_FILTER,
        [ROW_ADVANCED] = S_ADVANCED, [ROW_SKIP_SHORT] = S_SKIP_SHORT, [ROW_PREP_SD] = S_PREP_SD,
    };
    settings_header(group_name(a->setGroup));
    /* the page's mode on the right of the title: its switch (Recorder: the module, Replay) */
    if (a->setGroup == GRP_RECORDING) /* (Replay's switch is its first row) */
        ui_toggle_c(SET_MODE.x, SET_MODE.y, a->st.running && a->st.state != REC_STATE_EXITED, COL_REC);
    const int n = GROUP_N[a->setGroup], top = group_top(n, a->focus), shown = n < GROUP_VIEW ? n : GROUP_VIEW;
    /* a switch's colour: the page's role (red recording, teal Replay), green elsewhere */
    const u32 onColor = a->setGroup == GRP_RECORDING || a->setGroup == GRP_MIC ? COL_REC : a->setGroup == GRP_REPLAY ? COL_REPLAY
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
        const bool off = (r == ROW_PREP_SD && !prep_available(a)) ||
                         ((r == ROW_BOTTOM_FPS || r == ROW_MAIN_SCREEN) && !bottom_fps_on(a)) ||
                         (r == ROW_REC_FROM_REPLAY && !a->cfg.replay) ||   /* (it only works with Replay on) */
                         ((r == ROW_MIC_VOL || r == ROW_GAME_VOL || r == ROW_MIC_FILTER) && !a->cfg.mic);
        if (r != ROW_UNINSTALL)
            ui_card(row.x, row.y, row.w, row.h, 6, COL_SURFACE);
        const Str name = r == ROW_PREP_SD && !off && a->st.prepState == PREP_WORKING ? S_CANCEL :
                         r == ROW_PREP_SD && !off && a->st.prepState == PREP_FAILED ? S_PH_RETRY :
                         r == ROW_PREP_SD && !off && a->st.prepState == PREP_READY ? S_PREP_EXTRA :
                         r == ROW_BOTTOM_FPS && a->cfg.mainBottom ? S_TOP_FPS : NAME[r];   /* the second screen's rate */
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
                   r == ROW_MP4_INPUTS || r == ROW_REPLAY || r == ROW_SHOTS || r == ROW_GAL_DAYS || r == ROW_REC_FROM_REPLAY ||
                   r == ROW_MIC_ON || r == ROW_MIC_FILTER || r == ROW_SKIP_SHORT)
            ui_toggle_c(row.x + row.w - 38, row.y + (row.h - 18) / 2,
                        r == ROW_SOUND ? a->cfg.audio : r == ROW_AUTOSTART ? a->cfg.autostart
                                                     : r == ROW_LID      ? a->cfg.lidWork
                                                     : r == ROW_INPUTS   ? a->cfg.inputs
                                                     : r == ROW_SKIP_SHORT ? a->cfg.skipShort
                                                     : r == ROW_MP4_INPUTS ? a->cfg.mp4Inputs
                                                     : r == ROW_REPLAY   ? a->cfg.replay
                                                     : r == ROW_SHOTS    ? a->cfg.shots
                                                     : r == ROW_GAL_DAYS ? a->cfg.galDays
                                                     : r == ROW_REC_FROM_REPLAY ? a->cfg.recFromReplay
                                                     : r == ROW_MIC_ON   ? a->cfg.mic
                                                     : r == ROW_MIC_FILTER ? a->cfg.micFilter
                                                                         : a->cfg.stats,
                        off ? COL_FAINT : onColor);
        else if (r == ROW_HOTKEY || r == ROW_REPLAY_HOTKEY || r == ROW_SHOT_HOTKEY) {
            const u32 m = hk_mask(r == ROW_HOTKEY ? a->cfg.hotkey : r == ROW_REPLAY_HOTKEY ? a->cfg.replayHotkey : a->cfg.shotHotkey);
            hk_chips(row.x + row.w - 20 - hk_chips_width(m), row.y + (row.h - 14) / 2, m, COL_MUTED);
            ui_icon(ICON_NEXT, row.x + row.w - 9, row.y + row.h / 2, 10, COL_MUTED);
        } else if (r == ROW_MIC) {   /* on / off, and the page under it */
            ui_text_right(row.x + row.w - 20, row.y + 7, 9.5f, FONT_BOLD, a->cfg.mic ? COL_TEXT : COL_MUTED, T(a->cfg.mic ? S_FR_ON : S_FR_OFF));
            ui_icon(ICON_NEXT, row.x + row.w - 9, row.y + row.h / 2, 10, COL_MUTED);
        } else if (r == ROW_PREP_SD) {
            char amount[32];
            snprintf(amount, sizeof(amount), "%lu MiB", (unsigned long)a->st.prepMb);
            ui_text_right(row.x + row.w - 10, row.y + 7, 9, FONT_BOLD, off ? COL_FAINT : COL_MUTED,
                          off ? "—" : a->st.prepMb ? amount : "A");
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
