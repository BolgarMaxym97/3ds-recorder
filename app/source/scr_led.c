/* LED Studio (ledcfg.h). */
#include "app_int.h"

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

int led_preset_now(const App *a)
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
void led_flush(App *a)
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

void open_led(App *a)
{
    a->ledEvent = LED_EV_REC;
    go(a, SCR_LED, LF_EVENT);
}

void update_led(App *a, const Input *in)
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
u32 led_now(const LedEvent *e, u32 frame)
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

void draw_led_top(App *a)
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

void draw_led_bottom(App *a)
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
