/* The hotkey editor. */
#include "app_int.h"
#include <errno.h>

/* Hotkey screen buttons */
static const Rect HK_PRESET_Z = {196, 5, 112, 18};   /* New 3DS: ZL records, ZR saves a clip, in one tap */
static const Rect HK_BTN[3] = {{12, 200, 92, 28}, {114, 200, 92, 28}, {216, 200, 92, 28}};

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

float hk_chips_width(u32 m)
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
float hk_chips(float x, float y, u32 m, u32 color)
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
float hk_line(float x, float y, float px, u32 color, const char *fmt, u32 m1, u32 m2, bool draw)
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

static int g_hkFrom; /* the page the hotkey screen was opened from: HK_STEP_* (Recorder, Replay, Screenshots) */

/* Opens on the two hotkeys: the D-pad picks one (the top screen shows it on the console), A or a
   tap on its row listens for a new combination, B goes back. */
void open_hotkey(App *a, int step)
{
    a->hkStep = g_hkFrom = step;
    a->hkHeld = a->hkCand = 0;
    a->hkReview = a->hkCapture = false;
    a->hkWaitRelease = false;
    go(a, SCR_HOTKEY, 0);
}

/* The hotkey screen's hotkeys (HK_STEP_*): recording, replay, screenshot (2.1), and a recording of
   the top or the bottom screen alone (2.3, not set at first). The first three rank in that order: one
   may not hold a higher one's buttons (hk_step_problem); a lower one in the way of a new higher one
   moves aside to its next default (hotkey_next). The last two may not clash with any other, and are
   switched off when another takes their buttons. */
static const char *const HK_CFG_KEY[HK_STEPS] = {"hotkey", "replay_hotkey", "screenshot_hotkey", "hotkey_top", "hotkey_bottom"};
#define HK_ONE_SCREEN(step) ((step) >= HK_STEP_TOP)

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
    {COL_REC, COL_REC_BG, COL_ERR, ICON_REC, BTN_REC, S_HK_TOP_TITLE},
    {COL_REC, COL_REC_BG, COL_ERR, ICON_REC, BTN_REC, S_HK_BOTTOM_TITLE},
};

static u32 hk_of(const App *a, int step)
{
    switch (step) {
    case HK_STEP_REC: return hk_mask(a->cfg.hotkey);
    case HK_STEP_REPLAY: return hk_mask(a->cfg.replayHotkey);
    case HK_STEP_SHOT: return hk_mask(a->cfg.shotHotkey);
    case HK_STEP_TOP: return hk_mask(a->cfg.topHotkey);
    default: return hk_mask(a->cfg.bottomHotkey);
    }
}

static HkProblem hk_step_problem(const App *a, u32 m)
{
    u32 others[HK_STEPS];
    int n = 0;
    for (int k = 0; k < HK_STEPS; k++)
        if (HK_ONE_SCREEN(a->hkStep) ? k != a->hkStep : k < a->hkStep)
            others[n++] = hk_of(a, k);
    return hk_check_all(m, others, n);
}

/* the default a hotkey goes back to (Reset), clear of the others */
static u32 hk_step_default(const App *a, int step)
{
    if (HK_ONE_SCREEN(step))
        return 0;   /* not set */
    if (step == HK_STEP_REC)
        return hk_mask(HK_DEFAULT);
    if (step == HK_STEP_REPLAY)
        return hk_replay_default(hk_of(a, HK_STEP_REC), hk_of(a, HK_STEP_SHOT));
    return hk_shot_default(hk_of(a, HK_STEP_REC), hk_of(a, HK_STEP_REPLAY));
}

static void hotkey_set(App *a, u32 m, bool tell)
{
    static const Str SAVED[HK_STEPS] = {S_HK_SAVED, S_HK_SAVED2, S_HK_SAVED3, S_HK_SAVED, S_HK_SAVED};
    char cfg[48], label[64], msg[160];
    hk_text(m, cfg, sizeof(cfg));
    hk_label(m, label, sizeof(label));
    apply_setting(a, HK_CFG_KEY[a->hkStep], cfg);
    if (hk_of(a, a->hkStep) != m) {
        snprintf(msg, sizeof(msg), T(S_SDT_FAIL), (unsigned long)EIO);
        say(a, msg);
        return;
    }
    if (tell && !m)
        say(a, T(S_HK_CLEARED));
    else if (tell) {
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
    for (int k = HK_STEP_TOP; k < HK_STEPS; k++) {
        const u32 m = hk_of(a, k);
        bool clash = false;
        for (int o = 0; o < k; o++)
            clash |= hk_overlap(m, hk_of(a, o));
        if (clash) {
            char label[64], msg[256];
            hk_label(m, label, sizeof(label));
            a->hkStep = k;
            hotkey_set(a, 0, false);
            snprintf(msg, sizeof(msg), T(S_HK_CLASH_OFF), label);
            say(a, msg);
        }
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

/* choosing: all of them; setting one: that one alone, the rules under it */
static Rect hk_row(int k) { return (Rect){12, 26 + k * 32.0f, 296, 29}; }
static const Rect HK_ROW_SET = {12, 26, 296, 29};

void hotkey_listen(App *a, int step)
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
void update_hotkey(App *a, const Input *in)
{
#ifdef UI_TOUR
    if (g_tourFreeze)
        return;
#endif
    const u32 held = in->held & hk_allowed(g_zlzr);
    for (int k = 0; k < HK_STEPS && !a->hkCapture; k++)
        if (hit(hk_row(k), in)) {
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
        /* Publish the complete preset together, including a conflicting
           screenshot binding. A reload between two writes can lose ZR. */
        char shot[48];
        const u32 old = hk_of(a, HK_STEP_SHOT);
        const bool clash = hk_overlap(old, HK_ZL) || hk_overlap(old, HK_ZR);
        hk_text(clash ? hk_shot_default(HK_ZL, HK_ZR) : old, shot, sizeof(shot));
        const char *values[] = {"ZL", "ZR", shot};
        errno = 0;
        if (!config_set_many(HK_CFG_KEY, values, clash ? 3 : 2)) {
            char msg[192];
            snprintf(msg, sizeof(msg), T(S_SDT_FAIL), (unsigned long)(errno ? errno : EIO));
            say(a, msg);
            return;
        }
        app_config_load(a);
        recorder_command(REC_CMD_RELOAD);
        app_log("setting: hotkey=ZL replay_hotkey=ZR (preset)");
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

/* A 3DS, its lower half from the front, the buttons in `lit` drawn in `color` (New 3DS: ZL / ZR,
   the C-stick and START / SELECT on the right). 260 x 132 at (x, y). */
static void draw_console(float x, float y, bool n3ds, u32 lit, u32 color)
{
    const u32 body = COL_SURFACE, part = COL_SURFACE2, line = COL_TRACK, ink = COL_BG;
    #define LIT(k) ((lit & (k)) ? color : part)
    /* shoulders behind the body: 15 px of them above it, the letters inside that (they sat on the
       body's edge, half hidden) */
    ui_rrect(x + 14, y - 6, 40, 18, 6, LIT(HK_L));
    ui_rrect(x + 206, y - 6, 40, 18, 6, LIT(HK_R));
    ui_text_center(x + 34, y - 6, 8, FONT_BOLD, (lit & HK_L) ? ink : COL_SOFT, "L");
    ui_text_center(x + 226, y - 6, 8, FONT_BOLD, (lit & HK_R) ? ink : COL_SOFT, "R");
    if (n3ds) {
        ui_rrect(x + 57, y - 5, 28, 16, 5, LIT(HK_ZL));
        ui_rrect(x + 175, y - 5, 28, 16, 5, LIT(HK_ZR));
        ui_text_center(x + 71, y - 6, 8, FONT_BOLD, (lit & HK_ZL) ? ink : COL_SOFT, "ZL");
        ui_text_center(x + 189, y - 6, 8, FONT_BOLD, (lit & HK_ZR) ? ink : COL_SOFT, "ZR");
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
        ui_text_center(x + 222, y + 109, 7, FONT_BOLD, (lit & HK_SELECT) ? color : COL_MUTED, "SELECT");   /* (under it: beside it went past the body) */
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

void draw_hotkey_top(App *a)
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

void draw_hotkey_bottom(App *a)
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
    /* the hotkeys; the one being set alone, in a frame, with what it is doing */
    for (int k = 0; k < HK_STEPS; k++) {
        const bool active = k == a->hkStep;
        if (cap && !active)
            continue;
        const Rect r = cap ? HK_ROW_SET : hk_row(k);
        const float my = r.y + r.h / 2;
        ui_card(r.x, r.y, r.w, r.h, 8, active && cap ? HK_LOOK[k].bg : COL_SURFACE);
        ui_rrect(r.x + 7, my - 9, 18, 18, 5, HK_LOOK[k].bg);
        ui_icon(HK_LOOK[k].icon, r.x + 16, my, 10, HK_LOOK[k].color);
        const u32 now = hk_of(a, k);
        const char *title = T(HK_LOOK[k].title);
        if (active && cap) {
            char sub[96], was[48];
            if (now)
                hk_label(now, was, sizeof(was));
            else
                snprintf(was, sizeof(was), "%s", T(S_HK_NOT_SET));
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
            if (now)
                hk_chips(r.x + r.w - 8 - hk_chips_width(now), my - 7, now, COL_MUTED);
            else
                ui_text_right(r.x + r.w - 10, my - 5.5f, 8.5f, FONT_REG, COL_DIM, T(S_HK_NOT_SET));
            if (active)
                focus_ring(r, 8);
        }
    }
    /* the rules, the one this combination breaks lit */
    const int hitLine = !review ? -1 : problem == HK_ERR_LR ? 0 : problem == HK_ERR_ROSALINA ? 1
                        : problem == HK_ERR_FACE || problem == HK_ERR_OTHER ? 2 : -1;
    if (cap) {
        ui_rrect(12, 64, 296, 78, 8, COL_SURFACE);
        ui_icon(ICON_BLOCK, 23, 74, 10, COL_SOFT);
        ui_text(32, 68, 8, FONT_BOLD, COL_SOFT, T(S_HK_NOT_ALLOWED));
    }
    for (int i = 0; cap && i < 3; i++) {
        const float ly = 84 + i * 18.5f;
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
    ui_text_fit(12, cap ? 146 : 187, 296, 8, FONT_REG, COL_MUTED,
                T(!cap ? S_HK_KEYS_BROWSE : !review ? S_HK_KEYS_CAPTURE : problem == HK_OK ? S_HK_KEYS_REVIEW : S_HK_KEYS_RETRY));
    button(HK_BTN[0], T(HK_ONE_SCREEN(a->hkStep) ? S_HK_CLEAR : S_RESET), 0, false);
    if (!cap) {
        button(HK_BTN[1], T(S_BACK), 0, false);
        button(HK_BTN[2], T(S_HK_CHANGE), 1, false);
        return;
    }
    button(HK_BTN[1], T(S_HK_KEEP), 0, false);
    button(HK_BTN[2], T(S_SAVE), review && problem == HK_OK ? 1 : 3, false);
}
