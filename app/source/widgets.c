/* Drawing pieces every screen uses: hit areas, focus ring, buttons, cards, the back bar, textures. */
#include "app_int.h"

bool hit(Rect r, const Input *in)
{
    return in->tapped && in->tap_x >= r.x && in->tap_x < r.x + r.w && in->tap_y >= r.y && in->tap_y < r.y + r.h;
}

void focus_ring(Rect r, float radius) { ui_frame(r.x - 1, r.y - 1, r.w + 2, r.h + 2, radius + 1, 1.5f, COL_FOCUS); }

/* ------------------------------------------------------------------ drawing helpers */

void stat_card(float x, float y, float w, const char *label, const char *value, const char *sub)
{
    ui_card(x, y, w, 50, 8, COL_SURFACE);
    ui_text(x + 8, y + 6, 9, FONT_REG, COL_MUTED, label);
    ui_text(x + 8, y + 17, 13, FONT_BOLD, COL_TEXT, value);
    if (sub)
        ui_text(x + 8, y + 34, 9, FONT_REG, COL_MUTED, sub);
}

void button(Rect r, const char *label, int style, bool focused) /* 0 secondary, 1 primary, 2 danger, 3 disabled */
{
    const u32 bg = style == 1 ? COL_TEXT : style == 2 ? COL_DANGER : COL_SURFACE;
    const u32 fg = style == 1 || style == 2 ? COL_BG : style == 3 ? COL_FAINT : COL_TEXT;
    ui_rrect(r.x, r.y, r.w, r.h, 7, bg);
    ui_text_center(r.x + r.w / 2, r.y + r.h / 2 - 7, 10, FONT_BOLD, fg, label);
    if (focused)
        focus_ring(r, 7);
}

void check_row(float y, bool ok, bool bad, const char *label, const char *value)
{
    /* done: green; to fix: amber, framed; on its way (will be installed): neutral */
    ui_card(14, y, 372, 26, 7, bad ? COL_WARN_BG : ok ? COL_OK_BG : COL_SURFACE);
    if (bad)
        ui_frame(14, y, 372, 26, 7, 1.2f, COL_WARN_FILL);
    ui_icon(ok ? ICON_CHECK : bad ? ICON_WARN : ICON_INFO, 28, y + 13, 13, ok ? COL_OK : bad ? COL_WARN_FILL : COL_INFO);
    ui_text(42, y + 6, 10, FONT_REG, COL_TEXT, label);
    ui_text_right(378, y + 7, 9, FONT_BOLD, bad ? COL_WARN : ok ? COL_OK : COL_MUTED, value);
}

void navbar(const char *title)
{
    ui_rrect(BACK_BTN.x, BACK_BTN.y, BACK_BTN.w, BACK_BTN.h, 6, COL_SURFACE);
    ui_icon(ICON_BACK, BACK_BTN.x + 11, BACK_BTN.y + 11, 13, COL_TEXT);
    ui_text(42, 13, 11, FONT_BOLD, COL_TEXT, title);
}

/* `s` cut with "…" to `w` px */
const char *fit_text(const char *s, float w, float px, FontWeight weight)
{
    static char buf[128];
    snprintf(buf, sizeof(buf), "%s", s);
    if (ui_text_width(px, weight, buf) <= w)
        return buf;
    for (size_t n = strlen(buf); n > 1; n--) {
        snprintf(buf + n - 1, sizeof(buf) - (n - 1), "…");
        if (ui_text_width(px, weight, buf) <= w)
            break;
    }
    return buf;
}

/* Copies a decoded preview into its texture: only after C3D_FrameBegin, when the GPU is done
   with the last frame's use of it. */
void upload(C3D_Tex *tex, const u16 *px, size_t bytes)
{
    memcpy(tex->data, px, bytes);
    C3D_TexFlush(tex);
}

void frame_box(float x, float y, float w, float h, C3D_Tex *tex, float srcW, bool ready, bool failed)
{
    if (ready) {
        ui_tex(tex, srcW, 240, x, y, w / srcW);
        ui_frame(x, y, w, h, 2, 1, COL_FAINT);
        return;
    }
    ui_rrect(x, y, w, h, 4, COL_SURFACE2);
    if (!failed)
        ui_spinner(x + w / 2, y + h / 2, 8, COL_FAINT);
}

/* A sentence with one button in it ("Hold %s while turning the console on"); returns its height. */
float btn_line(float x, float y, float w, float px, u32 color, const char *fmt, const char *key)
{
    const char *s = strstr(fmt, "%s");
    char part[200];
    if (!s) /* (a language that left the button out) */
        return ui_text_wrap(x, y, w, px, FONT_REG, color, fmt);
    snprintf(part, sizeof(part), "%.*s", (int)(s - fmt), fmt);
    const float ty = y + (14 - px * 1.3f) / 2;
    float cx = x + ui_text(x, ty, px, FONT_REG, color, part);
    cx += ui_btn(cx + 1, y, key, BTN_NORMAL) + 3;
    ui_text_wrap_lines(cx, ty, x + w - cx, px, FONT_REG, color, s + 2, 2);
    return 14;
}

/* A QR code's dark modules, centred in a `box` px square at x, y (its white card is the caller's):
   whole-pixel modules as large as fit in box - inset, the rest a quiet zone. */
void qr_modules(const u8 *qr, float x, float y, float box, float inset)
{
    const int n = qrcodegen_getSize(qr);
    const float m = (float)(int)((box - inset) / n), qx = x + (box - m * n) / 2, qy = y + (box - m * n) / 2;
    for (int yy = 0; yy < n; yy++)
        for (int xx = 0; xx < n; xx++)
            if (qrcodegen_getModule(qr, xx, yy))
                ui_rect(qx + xx * m, qy + yy * m, m, m, COL_BG);
}
