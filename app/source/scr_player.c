/* The player. */
#include "app_int.h"

/* ------------------------------------------------------------------ player */

#define PL_SHOW_FRAMES (60 * 3)            /* controls stay up 3 s after the last input */
static const Rect PL_BAR = {16, 154, 288, 16};     /* the progress bar's touch area */
static const Rect PL_SOUND = {14, 182, 40, 28};
static const Rect PL_RW = {94, 180, 32, 32}, PL_PLAY = {141, 177, 38, 38}, PL_FF = {194, 180, 32, 32};
static C3D_Tex g_plTex[2];
static bool g_plTexOk;
bool g_plInputs;   /* X in the player: the buttons pressed shown (kept for the session) */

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

void open_player(App *a, const GalItem *it)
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

void close_player(App *a)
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

void update_player(App *a, const Input *in)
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

static bool player_controls(const App *a)
{
    return player_paused() || player_ended() || a->frame < a->playerShowUntil;
}

void draw_player_top(App *a)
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

void draw_player_bottom(App *a)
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
