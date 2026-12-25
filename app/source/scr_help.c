/* Help and Support the project. */
#include "app_int.h"

#define HELP_SUPPORT HELP_TOPICS   /* "Support the project": only with links (support.c) */
#define HELP_TOP 34.0f
#define HELP_VIEW (240.0f - HELP_TOP)
float g_helpScroll;         /* px of the list above the top */
static int help_count(void);
static float help_row_h(void) { return help_count() > HELP_TOPICS ? HELP_VIEW / 10.5f : 20.4f; }
static float help_scroll_max(void)
{
    const float m = help_count() * help_row_h() + 2 - HELP_VIEW;
    return m > 0 ? m : 0;
}
static Rect help_row(int i)
{
    const float h = help_row_h();
    return (Rect){12, HELP_TOP + i * h - g_helpScroll, 296, h - 1.4f};
}
static int help_count(void) { return HELP_TOPICS + (support_count() > 0); }

void open_help(App *a, Screen back)
{
    a->back = back;
    a->backFocus = a->focus;
    a->helpTopic = 0;
    g_helpScroll = 0;
    support_fetch(); /* the support topic joins the list when its links arrive */
    go(a, SCR_HELP, 0);
}

static void help_scroll_clamp(void)
{
    if (g_helpScroll > help_scroll_max())
        g_helpScroll = help_scroll_max();
    if (g_helpScroll < 0)
        g_helpScroll = 0;
}

/* the focused topic wholly on screen */
void help_scroll_to(int topic)
{
    const Rect r = help_row(topic);
    if (r.y < HELP_TOP)
        g_helpScroll -= HELP_TOP - r.y;
    if (r.y + r.h > 240 - 2)
        g_helpScroll += r.y + r.h - (240 - 2);
    help_scroll_clamp();
}

void update_help(App *a, const Input *in)
{
    static bool dragging;
    static int dragY;
    static float dragFrom;
    const u32 d = in->down;
    const int n = help_count();
    if (d & KEY_DUP && a->helpTopic > 0)
        a->helpTopic--;
    if (d & KEY_DDOWN && a->helpTopic < n - 1)
        a->helpTopic++;
    if (d & (KEY_DUP | KEY_DDOWN))
        help_scroll_to(a->helpTopic);
    /* a finger dragged over the list scrolls it */
    if (in->touching && !dragging) {
        dragging = true;
        dragY = in->touch_y;
        dragFrom = g_helpScroll;
    } else if (in->touching) {
        g_helpScroll = dragFrom - (in->touch_y - dragY);
    } else {
        dragging = false;
    }
    help_scroll_clamp();
    for (int i = 0; i < n; i++) {
        const Rect r = help_row(i);
        if (r.y >= HELP_TOP - r.h / 2 && hit(r, in))
            a->helpTopic = i;
    }
    if ((d & (KEY_B | KEY_SELECT)) || hit(BACK_BTN, in))
        go(a, a->back, a->backFocus);
    if (d & KEY_Y)
        open_guide(a, SCR_HELP);
}

static const Str HELP_TITLE[HELP_TOPICS] = {S_H1, S_H2, S_H3, S_H4, S_H5, S_H6, S_H7, S_H8, S_H9, S_H10, S_H11, S_H12, S_H13};
static const Str HELP_BODY[HELP_TOPICS] = {S_H1_BODY, S_H2_BODY, S_H3_BODY, S_H4_BODY, S_H5_BODY, S_H6_BODY, S_H7_BODY, S_H8_BODY, S_H9_BODY, S_H10_BODY, S_H11_BODY, S_H12_BODY, S_H13_BODY};
#define HELP_COMPUTER 10   /* "On a computer": the converter's address as a code to scan */

/* The author's Telegram channel (news, questions), opposite "Y How to use". */
static void help_channel(void)
{
    ui_text_right(386, 219.5f, 9, FONT_BOLD, COL_SOFT, "Telegram · t.me/side_quest_ua");
}

/* The support topic's codes, made once when the links arrive (support.c) */
static u8 g_supQr[SUPPORT_MAX][qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
static int g_supQrOk[SUPPORT_MAX]; /* 0 not made, 1 made, -1 too long */

static void draw_support_top(void)
{
    const float th = ui_text_wrap(14, 50, 372, 10, FONT_REG, COL_SOFT, T(S_H_SUPPORT_BODY));
    const int n = support_count();
    /* the cards between the text and the footer (labels under them, 30 px) */
    const float y = 50 + th + 8, room = 214 - 30 - y, gap = 28;
    float box = n == 1 ? 120 : n == 2 ? 112 : 100;
    if (box > room)
        box = room;
    const float total = n * box + (n - 1) * gap;
    for (int i = 0; i < n; i++) {
        const SupportLink *l = support_link(i);
        const float bx = 200 - total / 2 + i * (box + gap);
        if (!g_supQrOk[i]) {
            u8 tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
            g_supQrOk[i] = qrcodegen_encodeText(l->url, tmp, g_supQr[i], qrcodegen_Ecc_MEDIUM, 1, 6, qrcodegen_Mask_AUTO, true) ? 1 : -1;
        }
        ui_rrect(bx, y, box, box, 10, COL_WHITE);
        if (g_supQrOk[i] > 0) { /* dark modules, a quiet zone of at least 2 */
            qr_modules(g_supQr[i], bx, y, box, 12);
        }
        const float cx = bx + box / 2, w = box + gap - 6;
        ui_text_center(cx, y + box + 4, 10, FONT_BOLD, COL_TEXT, fit_text(l->label, w, 10, FONT_BOLD));
        const char *url = strncmp(l->url, "https://", 8) ? l->url : l->url + 8;
        ui_text_center(cx, y + box + 17, 8, FONT_REG, COL_MUTED, fit_text(url, w, 8, FONT_REG));
    }
}

/* A QR code of `url` in a white box `box` wide (made once for each address, kept for the next). */
void draw_url_qr(const char *url, float x, float y, float box)
{
    static char made[96];
    static u8 qr[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
    static int ok;
    if (strcmp(made, url) != 0) {
        u8 tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
        snprintf(made, sizeof(made), "%s", url);
        ok = qrcodegen_encodeText(url, tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 5, qrcodegen_Mask_AUTO, true) ? 1 : -1;
    }
    if (ok < 0)
        return;
    ui_rrect(x, y, box, box, 8, COL_WHITE);
    qr_modules(qr, x, y, box, 10);
}

void draw_help_top(App *a)
{
    char buf[48];
    snprintf(buf, sizeof(buf), T(S_HELP_OF), a->helpTopic + 1, help_count());
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, buf);
    if (a->helpTopic == HELP_SUPPORT) {
        ui_text(14, 25, 15, FONT_BOLD, COL_TEXT, T(S_H_SUPPORT));
        draw_support_top();
        ui_key_hint(14, 218, "Y", T(S_GUIDE_OPEN));
        help_channel();
        return;
    }
    ui_text(14, 25, 15, FONT_BOLD, COL_TEXT, T(HELP_TITLE[a->helpTopic]));
    if (a->helpTopic == 1) { /* the LED: coloured lamps next to the lines */
        /* the lamps in the colours LED Studio has (1.7's by default); an event switched off: empty */
        enum { LINES = LED_EV_COUNT + 2, LOW_SPACE = LED_EV_ERROR + 1 };
        u32 lamp[LINES];   /* the lines' order: the events' (ledcfg.h), "low space" after the error, "no light" last */
        for (int i = 0; i < LINES; i++) {
            const int ev = i == LOW_SPACE ? LED_EV_ERROR : i > LOW_SPACE ? i - 1 : i;
            const LedEvent *o = ev < LED_EV_COUNT ? &a->cfg.ledEv[ev] : NULL;
            lamp[i] = !o || !o->on ? COL_SURFACE2
                      : i == LOW_SPACE ? RGBA(LEDCFG_LOW_R, LEDCFG_LOW_G, LEDCFG_LOW_B, 0xFF) : RGBA(o->r, o->g, o->b, 0xFF);
        }
        const char *p = T(S_H2_BODY);
        float y = 50;
        for (int i = 0; i < LINES && *p; i++) {
            const char *e = strchr(p, '\n');
            char line[320];
            size_t n = e ? (size_t)(e - p) : strlen(p);
            if (n >= sizeof(line))
                n = sizeof(line) - 1;
            memcpy(line, p, n);
            line[n] = 0;
            ui_circle(22, y + 7, 5, lamp[i]);
            y += ui_text_wrap(36, y, 350, 10, FONT_REG, COL_SOFT, line) + 3;
            p = e ? e + 1 : p + n;
        }
        ui_key_hint(14, 218, "Y", T(S_GUIDE_OPEN));
        help_channel();
        return;
    }
    if (a->helpTopic == HELP_COMPUTER) {
        ui_text_wrap_lines(14, 54, 262, 10, FONT_REG, COL_SOFT, T(S_H11_BODY), 12);
        draw_url_qr(CONVERTER_URL, 290, 54, 96);
        ui_text_center(338, 156, 8, FONT_REG, COL_MUTED, "bolgarmaxym97.github.io");
        ui_text_center(338, 167, 8, FONT_REG, COL_MUTED, "/3ds-recorder");
        ui_key_hint(14, 218, "Y", T(S_GUIDE_OPEN));
        help_channel();
        return;
    }
    /* the hotkeys as they are set now: "how to record" the recording one (twice), Replay its clip
       one, Screenshots theirs, "Hotkeys and limits" all three (recording, clip, screenshot) */
    char rec[48], clip[48], shot[48], body[2560];
    hk_label(hk_mask(a->cfg.hotkey), rec, sizeof(rec));
    hk_label(hk_mask(a->cfg.replayHotkey), clip, sizeof(clip));
    hk_label(hk_mask(a->cfg.shotHotkey), shot, sizeof(shot));
    const Str topic = HELP_BODY[a->helpTopic];
    if (topic == S_H5_BODY) {
        const int n = snprintf(body, sizeof(body), T(topic), rec, clip, shot);
        if (n > 0 && n < (int)sizeof(body))
            snprintf(body + n, sizeof(body) - (size_t)n, "\n%s", T(S_HK_SCREENS_NOTE));
    } else {
        const char *hk = topic == S_H8_BODY ? clip : topic == S_H12_BODY ? shot : rec;
        snprintf(body, sizeof(body), T(topic), hk, hk);
    }
    /* a long topic (a long language) gets a smaller size rather than running into the footer */
    float px = 10;
    while (px > 8.5f && ui_text_wrap_height(372, px, FONT_REG, body) > 212 - 54)
        px -= 0.5f;
    ui_text_wrap(14, 54, 372, px, FONT_REG, COL_SOFT, body);
    ui_key_hint(14, 218, "Y", T(S_GUIDE_OPEN));
    help_channel();
}

void draw_help_bottom(App *a)
{
    navbar(T(S_HELP_TITLE));
    const int n = help_count();
    for (int i = 0; i < n; i++) {
        Rect r = help_row(i);
        if (r.y < HELP_TOP - 2 || r.y > 240) /* above the list (under the bar) or below the screen */
            continue;
        char num[12];
        snprintf(num, sizeof(num), "%d", i + 1);
        const bool support = i == HELP_SUPPORT;
        const float by = r.y + (r.h - 17) / 2;
        if (i == a->helpTopic)
            ui_rrect(r.x, r.y, r.w, r.h, 7, COL_SURFACE);
        ui_rrect(r.x + 7, by, 17, 17, 4, support ? COL_ACCENT : COL_SURFACE2);
        ui_text_center(r.x + 15.5f, by + 2, 8, FONT_BOLD, support ? COL_BG : COL_SOFT, num);
        ui_text(r.x + 32, by + 1, 10, FONT_BOLD, COL_TEXT, T(support ? S_H_SUPPORT : HELP_TITLE[i]));
        if (i == a->helpTopic)
            focus_ring(r, 7);
    }
    const float max = help_scroll_max();
    if (max > 0) { /* a scroll bar on the right, as in the language list */
        const float h = HELP_VIEW - 4, thumb = h * HELP_VIEW / (HELP_VIEW + max);
        ui_rrect(313, HELP_TOP, 3, h, 1.5f, COL_SURFACE);
        ui_rrect(313, HELP_TOP + (h - thumb) * g_helpScroll / max, 3, thumb, 1.5f, COL_SOFT);
    }
}
