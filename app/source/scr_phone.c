/* Download (to a phone: the server, its QR code). */
#include "app_int.h"

/* ------------------------------------------------------------------ to phone */

static const Rect PH_STOP = {100, 200, 120, 30};
static u8 g_qr[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
static bool g_qrOk;
static u64 g_prepSeenAt;   /* the preparation's progress at the first look, for the time left */
static int g_prepSeen;
static u32 g_wakeUntil;    /* a->frame: just after the lid opened, a server with no Wi-Fi yet is tried every second */

static void phone_start(App *a)
{
    const char *shot[2] = {a->phoneShot[0], a->phoneShot[1]};
    const ServerState st = server_start(a->phoneName, a->phoneShot[0][0] ? shot : NULL, LANGS[a->cfg.lang].code, APP_VERSION, a->new3ds);
    g_qrOk = false;
    ServerStats ss;
    server_stats(&ss);
    static const char *const states[] = {"off", "no Wi-Fi", "failed", "running"};
    app_log("download: %s, server %s %s, prepare %d", a->phoneName, (unsigned)st < 4 ? states[st] : "?",
            ss.address,   /* not ss.url: its key stays out of app.log (it goes to the statistics) */
            (int)prepare_state(a->phoneName, NULL));
    if (st == SRV_RUNNING) {
        u8 tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
        g_qrOk = qrcodegen_encodeText(ss.url, tmp, g_qr, qrcodegen_Ecc_MEDIUM, 1, 6, qrcodegen_Mask_AUTO, true);
    }
}

/* From the gallery: offer this recording (the gallery stays open underneath). */
void open_phone(App *a, const char *name)
{
    a->phoneShot[0][0] = a->phoneShot[1][0] = 0;
    snprintf(a->phoneName, sizeof(a->phoneName), "%.31s", name);
    prepare_first(name); /* the MP4 for the phone: this recording next */
    g_prepSeen = -1;
    gal_hold(true); /* the SD card is the server's meanwhile */
    go(a, SCR_PHONE, 0);
    phone_start(a);
}

/* From the gallery or the viewer: a screenshot (its files: Rosalina's two, ours one). */
void open_phone_shot(App *a, const GalItem *it)
{
    snprintf(a->phoneName, sizeof(a->phoneName), "%.31s", it->name);
    for (int sc = 0; sc < 2; sc++)
        if (!((sc == 0 || it->kind != GAL_SHOT) && gal_shot_path(it, sc, a->phoneShot[sc], sizeof(a->phoneShot[sc]))))
            a->phoneShot[sc][0] = 0;
    if (!a->phoneShot[0][0]) { /* Rosalina's bottom screen alone */
        snprintf(a->phoneShot[0], sizeof(a->phoneShot[0]), "%s", a->phoneShot[1]);
        a->phoneShot[1][0] = 0;
    }
    a->phoneFromShot = false;
    gal_hold(true);
    go(a, SCR_PHONE, 0);
    phone_start(a);
}

void close_phone(App *a)
{
    prepare_hold(PREP_HOLD_SEND, false);
    server_stop();
    gal_hold(false);
    go(a, a->phoneFromShot ? SCR_SHOT : SCR_GALLERY, 0);
    a->phoneFromShot = false;
    if (a->screen == SCR_SHOT)
        a->shotHintUntil = a->frame + SHOT_HINT_FRAMES;
}

/* With the lid closed the Wi-Fi may have gone and come back: the server's socket can be dead
   while it still says "running" (the phone waited in vain, O3DS 2026-11-28). The key stays, so the
   page on the phone goes on by itself. Left running when nothing of that happened: no sleep, the
   same address, and the phone got through meanwhile or is downloading (a restart cut its download). */
void app_lid_opened(App *a)
{
    if (a->screen != SCR_PHONE)
        return;
    ServerStats ss;
    server_stats(&ss);
    u32 asks = 0;
    const bool slept = lid_last_closure(&asks);
    if (ss.state == SRV_RUNNING && !slept && (asks || ss.connections) && server_address_same()) {
        app_log("download: the lid opened, the server goes on (%lu asks meanwhile, %lu connections)", (unsigned long)asks,
                (unsigned long)ss.connections);
        return;
    }
    app_log("download: the lid opened, the server starts again (%s)", ss.state != SRV_RUNNING ? "it was not running"
            : slept ? "the console slept" : !server_address_same() ? "another address" : "the phone did not ask meanwhile");
    server_stop();
    g_wakeUntil = a->frame + 20 * 60;
    phone_start(a);
}

void update_phone(App *a, const Input *in)
{
    ServerStats ss;
    server_stats(&ss);
    /* while the MP4 goes to the phone, other recordings wait: the Wi-Fi needs the CPU */
    const bool sending = ss.connections > 0 && prepare_state(a->phoneName, NULL) == PS_READY;
    prepare_hold(PREP_HOLD_SEND, sending);
    /* not running (no Wi-Fi yet after the lid, a failed start): tried again every 5 s, and on A;
       in the first 20 s after the lid opened, a Wi-Fi still coming back every second */
    const u32 every = ss.state == SRV_NO_WIFI && a->frame < g_wakeUntil ? 60 : 300;
    static u32 retryAt;
    if (ss.state == SRV_RUNNING)
        retryAt = 0;
    else if (!retryAt || retryAt > a->frame + every)
        retryAt = a->frame + every;
    if (ss.state != SRV_RUNNING && ((in->down & KEY_A) || a->frame >= retryAt)) {
        retryAt = a->frame + every;
        server_stop();
        phone_start(a);
    }
    if ((in->down & KEY_B) || hit(BACK_BTN, in) || (ss.state == SRV_RUNNING && hit(PH_STOP, in)))
        close_phone(a);
}

/* one step of the way to the phone: a number (a check when done, ! when it went wrong), its name,
   what it is at on the right */
static void phone_step(float x, float y, float w, int n, int state, const char *label, const char *value)
{
    /* state: 0 waiting, 1 now, 2 done, 3 failed (the console's MP4: the phone gets the .r3d) */
    ui_rrect(x, y, w, 24, 6, state == 1 ? COL_SURFACE2 : COL_SURFACE);
    const u32 dot = state == 2 ? COL_OK_FILL : state == 3 ? COL_WARN_FILL : state == 1 ? COL_TEXT : COL_SURFACE2;
    ui_circle(x + 13, y + 12, 7.5f, dot);
    if (state == 2)
        ui_icon(ICON_CHECK, x + 13, y + 12, 10, COL_BG);
    else {
        char num[4];
        snprintf(num, sizeof(num), state == 3 ? "!" : "%d", n);
        ui_text_center(x + 13, y + 6.5f, 8, FONT_BOLD, state ? COL_BG : COL_MUTED, num);
    }
    ui_text_fit(x + 26, y + 6, w - 32 - (value ? ui_text_width(8.5f, FONT_BOLD, value) : 0), 9, FONT_BOLD,
                state ? COL_TEXT : COL_MUTED, label);
    if (value)
        ui_text_right(x + w - 7, y + 6.5f, 8.5f, FONT_BOLD, state == 1 ? COL_TEXT : COL_MUTED, value);
}

void draw_phone_top(App *a)
{
    ServerStats ss;
    server_stats(&ss);
    if (ss.state != SRV_RUNNING) { /* no Wi-Fi: say so, and offer the computer's way */
        const bool wifi = ss.state == SRV_NO_WIFI;
        ui_rrect(14, 18, 34, 34, 10, COL_SURFACE2);
        ui_icon(ICON_WARN, 31, 35, 18, COL_WARN_FILL);
        ui_text_wrap_lines(14, 60, 246, 15, FONT_BOLD, COL_TEXT, T(wifi ? S_PH_NO_WIFI : S_PH_FAILED), 2);
        ui_text_wrap_lines(14, 100, 246, 9.5f, FONT_REG, COL_SOFT, T(wifi ? S_PH_NO_WIFI_BODY : S_PH_FAILED_BODY), 7);
        ui_rect(276, 18, 1, 200, COL_SURFACE2);
        ui_text_center(336, 20, 8, FONT_BOLD, COL_DIM, T(S_PH_COMPUTER));
        draw_url_qr(CONVERTER_URL, 290, 36, 92);
        ui_text_center(336, 134, 8, FONT_REG, COL_MUTED, "bolgarmaxym97.github.io");
        ui_text_center(336, 145, 8, FONT_REG, COL_MUTED, "/3ds-recorder");
        ui_text_wrap_lines(286, 162, 100, 8, FONT_REG, COL_DIM, T(S_PH_COMPUTER_BODY), 5);
        ui_key_hint(14, 216, "A", T(S_PH_RETRY));
        return;
    }
    /* the code: white card, dark modules, quiet zone of 2 modules */
    const float box = 160, bx = 14, by = 40;
    ui_rrect(bx, by, box, box, 10, COL_WHITE);
    if (g_qrOk)
        qr_modules(g_qr, bx, by, box, 16);
    const float x = 188, w = 198;
    ui_text_fit(x, 16, w, 8, FONT_BOLD, COL_DIM, T(S_PH_EYEBROW));
    const float h = ui_text_wrap_lines(x, 28, w, 12, FONT_BOLD, COL_TEXT, T(S_PH_TITLE), 2);
    if (a->phoneShot[0][0]) { /* a screenshot: no MP4 to wait for; the phone, then the picture */
        const bool live = ss.connections > 0 || (u32)osGetTime() - ss.lastActivityMs < 5000;
        const bool sent = ss.file[0] && ss.fileSize && ss.fileDone >= ss.fileSize;
        const float y = 28 + h + 8;
        phone_step(x, y, w, 1, live || sent ? 2 : 1, T(live || sent ? S_PH_CONNECTED : S_PH_WAITING), NULL);
        phone_step(x, y + 28, w, 2, sent ? 2 : live ? 1 : 0, T(sent ? S_PH_READY : S_PH_SENDING), NULL);
        ui_text_wrap_lines(x, y + 60, w, 8.5f, FONT_REG, COL_MUTED, T(S_PH_SHOT_BODY), 5);
        return;
    }
    /* the three steps: the console's MP4, the phone, the sending */
    int pm = -1;
    const PrepareState ps = prepare_state(a->phoneName, &pm);
    const bool preparing = ps == PS_NONE || ps == PS_QUEUED || ps == PS_WORKING;
    const bool live = ss.connections > 0 || (u32)osGetTime() - ss.lastActivityMs < 5000;
    const bool sending = ss.file[0] && ss.fileSize, all = sending && ss.fileDone >= ss.fileSize;
    char v1[16] = "", v3[16] = "";
    if (preparing)
        snprintf(v1, sizeof(v1), "%d%%", pm > 0 ? pm / 10 : 0);
    if (sending && !all)
        snprintf(v3, sizeof(v3), "%d%%", (int)((ss.fileDone > ss.fileSize ? ss.fileSize : ss.fileDone) * 100 / ss.fileSize));
    float y = 28 + h + 8;
    phone_step(x, y, w, 1, preparing ? 1 : ps == PS_FAILED ? 3 : 2, T(ps == PS_FAILED ? S_GAL_PREP_FAILED : S_PH_PREPARING),
               v1[0] ? v1 : NULL);
    phone_step(x, y + 28, w, 2, live ? 2 : preparing ? 0 : 1, T(live ? S_PH_CONNECTED : S_PH_WAITING), NULL);
    phone_step(x, y + 56, w, 3, all ? 2 : sending ? 1 : 0, T(all ? S_PH_READY : S_PH_SENDING), v3[0] ? v3 : NULL);
    ui_text_wrap_lines(x, y + 88, w, 8.5f, FONT_REG, COL_MUTED, T(preparing ? S_PH_PREP_BODY : S_PH_BODY), 4);
}

void draw_phone_bottom(App *a)
{
    ServerStats ss;
    server_stats(&ss);
    navbar(T(S_TILE_PHONE));
    if (ss.state != SRV_RUNNING) {
        char sd[640];
        snprintf(sd, sizeof(sd), "%s %s", T(S_PH_SD), T(S_PH_SD_WEB));
        ui_card(12, 44, 296, ui_text_wrap_height(266, 9, FONT_REG, sd) + 14, 8, COL_SURFACE);
        ui_icon(ICON_SD, 24, 57, 12, COL_MUTED);
        ui_text_wrap(34, 51, 266, 9, FONT_REG, COL_SOFT, sd);
        return;
    }
    const bool live = ss.connections > 0 || (u32)osGetTime() - ss.lastActivityMs < 5000;
    (void)live;
    char buf[96], t[48];
    ui_card(12, 40, 296, 62, 8, COL_SURFACE);
    if (a->phoneShot[0][0]) { /* a screenshot: what it is, and whether the phone has it */
        gal_lock();
        const GalList *l = gal_list();
        const GalItem *it = l->loaded && a->galSel < l->count ? &l->items[a->galSel] : NULL;
        if (it)
            format_short(t, sizeof(t), it->stamp);
        else
            snprintf(t, sizeof(t), "%s", a->phoneName);
        gal_unlock();
        ui_icon(ICON_CAMERA, 30, 55, 14, COL_SHOT);
        ui_text(42, 48, 11, FONT_BOLD, COL_TEXT, t);
        const bool all = ss.file[0] && ss.fileSize && ss.fileDone >= ss.fileSize;
        ui_text_right(298, 49, 9, FONT_REG, all ? COL_OK : COL_MUTED, T(all ? S_PH_READY : S_PH_WAITING));
        ui_text_wrap_lines(22, 70, 276, 8.5f, FONT_REG, COL_MUTED, T(S_PH_SHOT_HINT), 2);
        return;
    }
    format_short(t, sizeof(t), a->phoneName);
    ui_text(22, 48, 11, FONT_BOLD, COL_TEXT, t);
    int pm = -1;
    const PrepareState ps = prepare_state(a->phoneName, &pm);
    if (ps == PS_NONE || ps == PS_QUEUED || ps == PS_WORKING) { /* the console makes the MP4 first */
        ui_text_right(298, 49, 9, FONT_REG, COL_MUTED, T(S_PH_PREPARING));
        const float frac = pm > 0 ? pm / 1000.0f : 0;
        ui_rrect(22, 68, 276, 5, 2.5f, COL_SURFACE2);
        ui_rrect(22, 68, 276 * frac, 5, 2.5f, COL_WARN_FILL);
        snprintf(buf, sizeof(buf), "%d%%", pm > 0 ? pm / 10 : 0);
        ui_text(22, 80, 9, FONT_REG, COL_MUTED, buf);
        const u64 now = osGetTime();
        if (g_prepSeen < 0 && pm >= 0) {
            g_prepSeen = pm;
            g_prepSeenAt = now;
        } else if (g_prepSeen >= 0 && pm > g_prepSeen + 10 && now > g_prepSeenAt) {
            const float perMs = (float)(pm - g_prepSeen) / (float)(now - g_prepSeenAt);
            const u32 mins = (u32)((1000 - pm) / perMs / 60000.0f) + 1;
            snprintf(t, sizeof(t), T(S_PH_LEFT), (unsigned)mins);
            ui_text_right(298, 80, 9, FONT_REG, COL_MUTED, t);
        }
    } else if (ss.file[0] && ss.fileSize) {
        const bool all = ss.fileDone >= ss.fileSize;
        ui_text_right(298, 49, 9, FONT_REG, all ? COL_OK : COL_MUTED, T(all ? S_PH_READY : S_PH_SENDING));
        const u64 done = ss.fileDone > ss.fileSize ? ss.fileSize : ss.fileDone;
        const float frac = (float)done / ss.fileSize;
        ui_rrect(22, 68, 276, 5, 2.5f, COL_SURFACE2);
        ui_rrect(22, 68, 276 * frac, 5, 2.5f, all ? COL_OK_FILL : COL_TEXT);
        snprintf(buf, sizeof(buf), "%.1f / %.1f %s", done / 1048576.0, ss.fileSize / 1048576.0, T(S_MB));
        for (char *c = buf; *c; c++) /* the language's decimal separator */
            if (*c == '.')
                *c = i18n_decimal();
        ui_text(22, 80, 9, FONT_REG, COL_MUTED, buf);
        if (ss.kbPerSec) {
            const u32 mins = (u32)((ss.fileSize - done) / 1024 / ss.kbPerSec / 60) + 1;
            snprintf(t, sizeof(t), T(S_PH_LEFT), (unsigned)mins);
            snprintf(buf, sizeof(buf), "%lu%c%02lu %s · %s", (unsigned long)(ss.kbPerSec / 1024), i18n_decimal(),
                     (unsigned long)(ss.kbPerSec % 1024 * 100 / 1024), T(S_MBS), t);
            ui_text_right(298, 80, 9, FONT_REG, COL_MUTED, buf);
        }
    } else
        ui_text_wrap(22, 68, 276, 9, FONT_REG, COL_MUTED, T(ps == PS_FAILED ? S_PH_PREP_FAILED : S_PH_IDLE));
    float y = 110;
    const bool preparing = ps == PS_NONE || ps == PS_QUEUED || ps == PS_WORKING;
    const char *note = T(preparing ? S_PH_PREP_BODY : S_PH_SLOW);
    const float h1 = ui_text_wrap_height(270, 9, FONT_REG, note) + 12;
    ui_card(12, y, 296, h1, 7, preparing ? COL_INFO_BG : COL_WARN_BG);
    ui_text_wrap(22, y + 6, 276, 9, FONT_REG, preparing ? COL_TEXT : COL_WARN, note);
    y += h1 + 6;
    /* without Wi-Fi: the SD card, and the converter in a browser */
    char sd[640];
    snprintf(sd, sizeof(sd), "%s %s", T(S_PH_SD), T(S_PH_SD_WEB));
    float h2 = ui_text_wrap_height(266, 8.5f, FONT_REG, sd) + 12;
    if (y + h2 > PH_STOP.y - 4) { /* a long language: the converter's address alone, it always shows */
        snprintf(sd, sizeof(sd), "%s", T(S_PH_SD_WEB));
        h2 = ui_text_wrap_height(266, 8.5f, FONT_REG, sd) + 12;
    }
    if (y + h2 <= PH_STOP.y - 4) {
        ui_card(12, y, 296, h2, 7, COL_SURFACE);
        ui_icon(ICON_SD, 24, y + 12, 12, COL_MUTED);
        ui_text_wrap(34, y + 6, 266, 8.5f, FONT_REG, COL_SOFT, sd);
    }
    button(PH_STOP, T(S_PH_STOP), 0, false);
}
