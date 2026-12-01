/* The SD card test. */
#include "app_int.h"

/* ------------------------------------------------------------------ SD card test */

static const Rect SDT_BTN[2] = {{12, 200, 144, 28}, {164, 200, 144, 28}};   /* Back, Start / Test again */
static const Rect SDT_FIX = {12, 160, 296, 30};   /* what the result suggests (sdtest_fix) */
static Str sdtest_fix(const App *a);
SdTestResult g_sdt;

static void sdtest_hold(bool on)   /* the other readers of the card wait meanwhile */
{
    gal_hold(on);
    g_infoHold = on;
    prepare_hold(PREP_HOLD_SDTEST, on);
}

void open_sdtest(App *a)
{
    memset(&g_sdt, 0, sizeof(g_sdt));
    go(a, SCR_SDTEST, 1);
}

void update_sdtest(App *a, const Input *in)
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

void draw_sdtest_top(App *a)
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

void draw_sdtest_bottom(App *a)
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
