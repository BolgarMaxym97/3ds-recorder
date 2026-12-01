/* Updates and uninstall. */
#include "app_int.h"

/* Uninstall dialog */
static const Rect UN_CHECK = {24, 128, 272, 24};
static const Rect UN_BTN[2] = {{24, 168, 132, 28}, {164, 168, 132, 28}};

/* ------------------------------------------------------------------ updates (update.h) */

#define UPD_RELEASES_URL "https://github.com/BolgarMaxym97/3ds-recorder/releases"
static const Rect UPD_BTN[2] = {{12, 200, 144, 28}, {164, 200, 144, 28}};   /* Later, the main action */
enum { UF_AUTO, UF_LATER, UF_MAIN };   /* the focus on the update screen */
typedef enum { UB_NONE, UB_UPDATE, UB_CHECK, UB_CANCEL, UB_RESTART, UB_CLOSE } UpdButton;

/* a newer version to offer: the dot on the panel's Settings, the App group and its row */
bool update_shown(void)
{
    const UpdPhase p = update_phase();
    return p == UPD_AVAILABLE || p == UPD_FAILED || p == UPD_DOWNLOADING || p == UPD_INSTALLING;
}

/* why the update cannot start now; S_COUNT when it can */
static Str update_block(const App *a)
{
    if (a->st.running && a->st.state == REC_STATE_RECORDING)
        return S_UPD_BLOCK_REC;   /* the new app restarts the recorder */
    if (lid_battery_low())
        return S_UPD_BLOCK_BATTERY;
    return S_COUNT;
}

static UpdButton update_main_button(void)
{
    switch (update_phase()) {
    case UPD_AVAILABLE:
    case UPD_FAILED: return UB_UPDATE;
    case UPD_DOWNLOADING: return UB_CANCEL;
    case UPD_INSTALLING: return UB_NONE;
    case UPD_DONE: return envIsHomebrew() ? UB_CLOSE : UB_RESTART;
    default: return update_check() == UPD_CHK_RUNNING ? UB_NONE : UB_CHECK;
    }
}

static bool update_later_shown(void) { return update_phase() == UPD_AVAILABLE || update_phase() == UPD_FAILED; }

static void update_auto(App *a, bool on)
{
    if (on == a->cfg.updates)
        return;
    apply_setting(a, "updates", on ? "on" : "off");
    update_set_enabled(on);
}

static void update_press(App *a, UpdButton b)
{
    switch (b) {
    case UB_UPDATE: {
        const Str why = update_block(a);
        if (why != S_COUNT) {
            say(a, T(why));
            return;
        }
        update_begin();
        break;
    }
    case UB_CHECK: update_check_now(); break;
    case UB_CANCEL: update_cancel(); break;
    case UB_RESTART:   /* into the new version: libctru starts this title again when the app ends */
        app_log("update: restart into %s", update_info()->version);
        aptSetChainloaderToSelf();
        a->quit = true;
        break;
    case UB_CLOSE: a->quit = true; break;
    default: break;
    }
}

void update_update(App *a, const Input *in)
{
    const u32 d = in->down;
    const UpdButton main = update_main_button();
    const bool later = update_later_shown();
    if (d & KEY_DUP)
        a->focus = UF_AUTO;
    if (d & KEY_DDOWN && a->focus == UF_AUTO)
        a->focus = UF_MAIN;
    if (d & KEY_DLEFT && a->focus == UF_MAIN && later)
        a->focus = UF_LATER;
    if (d & KEY_DRIGHT && a->focus == UF_LATER)
        a->focus = UF_MAIN;
    if (a->focus == UF_LATER && !later)
        a->focus = UF_MAIN;
    bool back = (d & KEY_B) || hit(SET_BACK, in);
    if ((d & KEY_A) && a->focus == UF_AUTO)
        update_auto(a, !a->cfg.updates);
    else if ((d & KEY_A) && a->focus == UF_LATER)
        back = true;
    else if ((d & KEY_A) && a->focus == UF_MAIN)
        update_press(a, main);
    if (hit(set_row(0), in)) {
        a->focus = UF_AUTO;
        update_auto(a, !a->cfg.updates);
    }
    if (later && hit(UPD_BTN[0], in))
        back = true;
    if (main != UB_NONE && hit(UPD_BTN[1], in)) {
        a->focus = UF_MAIN;
        update_press(a, main);
    }
    if (back && !update_busy())   /* the download is shown to its end (Cancel stops it) */
        open_group_at(a, GRP_APP, ROW_UPDATES);
}

void update_uninstall(App *a, const Input *in)
{
    const u32 d = in->down;
    if (d & KEY_DUP)
        a->focus = 0;
    if (d & KEY_DDOWN && a->focus == 0)
        a->focus = 1;
    if (d & KEY_DLEFT && a->focus == 2)
        a->focus = 1;
    if (d & KEY_DRIGHT && a->focus == 1)
        a->focus = 2;
    int act = -1;
    if (d & KEY_A)
        act = a->focus;
    if (hit(UN_CHECK, in))
        act = 0;
    if (hit(UN_BTN[0], in))
        act = 1;
    if (hit(UN_BTN[1], in))
        act = 2;
    if (d & KEY_B)
        act = 1;
    if (act == 0) {
        a->focus = 0;
        a->deleteRecordings = !a->deleteRecordings;
    } else if (act == 1)
        open_group_at(a, GRP_APP, ROW_UNINSTALL);
    else if (act == 2) {
        a->pending = ACT_UNINSTALL;
        a->busy = T(S_UN_WORKING);
    }
}

/* what an uninstall does to one thing: a red cross when it goes, a green check when it stays */
static void removal_row(float y, bool goes, const char *label, const char *value)
{
    ui_card(14, y, 372, 26, 7, goes ? COL_SURFACE : COL_OK_BG);
    ui_icon(goes ? ICON_CROSS : ICON_CHECK, 28, y + 13, 12, goes ? COL_ERR : COL_OK);
    ui_text(42, y + 6, 10, FONT_REG, COL_TEXT, label);
    ui_text_right(378, y + 7, 9, goes ? FONT_REG : FONT_BOLD, goes ? COL_MUTED : COL_OK, value);
}

void draw_uninstall_top(App *a)
{
    char cnt[64], n[32], gb[24];
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, T(S_UN_EYEBROW));
    ui_text(14, 25, 17, FONT_BOLD, COL_TEXT, T(S_UN_TITLE));
    removal_row(60, true, T(S_UN_MODULE), T(S_UN_MODULE_SUB));
    removal_row(91, true, T(S_UN_SETTINGS), "config.ini, recorder.log");
    removal_row(122, true, T(S_UN_APP), envIsHomebrew() ? "3ds-recorder.3dsx" : T(S_UN_APP_CIA));
    format_gb(gb, sizeof(gb), (u32)(a->files.bytes >> 20));
    snprintf(cnt, sizeof(cnt), "%s · %s", i18n_recordings(a->files.count, n, sizeof(n)), gb);
    removal_row(153, a->deleteRecordings, T(S_UN_RECORDINGS), a->deleteRecordings ? cnt : T(S_UN_RECORDINGS_KEEP));
}

/* "What's new" in the language on, in English when its font lacks a character of it (notes are
   written after this app's fonts were made) */
static int update_lines(const App *a, char lines[][UPD_NOTE_LEN])
{
    int n = update_notes(LANGS[a->cfg.lang].code, lines, UPD_NOTES_MAX);
    for (int i = 0; i < n; i++)
        if (!ui_has_glyphs(lines[i]))
            return update_notes("en", lines, UPD_NOTES_MAX);
    return n;
}

static u8 g_updQr[qrcodegen_BUFFER_LEN_FOR_VERSION(4)];
static int g_updQrOk;   /* 0 not made yet, 1 made, -1 failed */

void draw_update_top(App *a)
{
    static char lines[UPD_NOTES_MAX][UPD_NOTE_LEN];
    char buf[160], size[24];
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, "3DS Recorder " APP_VERSION);
    const UpdPhase p = update_phase();
    const UpdManifest *m = update_info();
    if (p == UPD_NONE) {
        const UpdCheck c = update_check();
        const Str title = c == UPD_CHK_RUNNING ? S_UPD_CHECKING : c == UPD_CHK_LATEST ? S_UPD_LATEST
                          : c == UPD_CHK_NO_WIFI ? S_UPD_NO_WIFI : c == UPD_CHK_FAILED ? S_UPD_CHECK_FAILED
                                                                                        : S_UPD_NOT_CHECKED;
        float x = 14;
        if (c == UPD_CHK_LATEST) {
            ui_icon(ICON_CHECK, 24, 35, 18, COL_OK);
            x = 40;
        } else if (c == UPD_CHK_NO_WIFI || c == UPD_CHK_FAILED) {
            ui_icon(ICON_WARN, 24, 35, 18, COL_WARN);
            x = 40;
        }
        const float h = ui_text_wrap(x, 25, 386 - x, 17, FONT_BOLD, COL_TEXT, T(title));
        ui_text_wrap(14, 25 + h + 12, 372, 10, FONT_REG, COL_SOFT, T(S_UPD_NOTE));
        return;
    }
    if (p == UPD_DONE) {
        snprintf(buf, sizeof(buf), T(S_UPD_DONE), m->version);
        ui_icon(ICON_CHECK, 24, 35, 18, COL_OK);
        ui_text(40, 25, 17, FONT_BOLD, COL_TEXT, buf);
        ui_text_wrap(14, 58, 372, 10, FONT_REG, COL_SOFT, T(envIsHomebrew() ? S_UPD_DONE_3DSX : S_UPD_DONE_CIA));
        return;
    }
    snprintf(buf, sizeof(buf), T(S_UPD_NEW), m->version);
    ui_text(14, 25, 17, FONT_BOLD, COL_TEXT, buf);
    format_mb1(size, sizeof(size), update_size());
    snprintf(buf, sizeof(buf), T(S_UPD_HAVE), APP_VERSION, size);
    ui_text(14, 50, 9.5f, FONT_REG, COL_MUTED, buf);
    if (p == UPD_FAILED) {   /* what went wrong, and the way by hand: the releases page */
        const UpdError e = update_error();
        if (e == UPD_ERR_SPACE) {
            char need[24];
            format_mb1(need, sizeof(need), update_size() + 8u * 1024 * 1024);
            snprintf(buf, sizeof(buf), T(S_UPD_ERR_SPACE), need);
        } else if (e == UPD_ERR_INSTALL)
            snprintf(buf, sizeof(buf), T(S_UPD_ERR_INSTALL), (unsigned long)update_result());
        else
            snprintf(buf, sizeof(buf), "%s", T(e == UPD_ERR_CHECK ? S_UPD_ERR_CHECK : e == UPD_ERR_SERVER ? S_UPD_ERR_SERVER : S_UPD_ERR_NET));
        const float th = ui_text_wrap_height(334, 10, FONT_REG, buf), ch = th + 18;
        ui_card(14, 72, 372, ch, 8, COL_ERR_BG);
        ui_icon(ICON_WARN, 30, 72 + ch / 2, 14, COL_ERR);
        ui_text_wrap(46, 81, 334, 10, FONT_REG, COL_ERR, buf);
        if (!g_updQrOk) {
            u8 tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(4)];
            g_updQrOk = qrcodegen_encodeText(UPD_RELEASES_URL, tmp, g_updQr, qrcodegen_Ecc_MEDIUM, 1, 4, qrcodegen_Mask_AUTO, true) ? 1 : -1;
        }
        const float box = 96, by = 72 + ch + 10;
        if (g_updQrOk > 0 && by + box <= SCREEN_H - 6) {
            ui_rrect(14, by, box, box, 8, COL_WHITE);
            qr_modules(g_updQr, 14, by, box, 10);
            ui_text_wrap(122, by + 4, 264, 9.5f, FONT_REG, COL_SOFT, T(S_UPD_MANUAL));
            ui_text_wrap(122, by + box - 22, 264, 9, FONT_REG, COL_MUTED, "github.com/BolgarMaxym97/3ds-recorder/releases");
        }
        return;
    }
    const int n = update_lines(a, lines);
    if (!n)
        return;
    ui_text(14, 74, 10, FONT_BOLD, COL_TEXT, T(S_UPD_WHATS_NEW));
    float y = 94;
    for (int i = 0; i < n && y < SCREEN_H - 20; i++) {
        ui_circle(19, y + 7, 2, COL_OK_FILL);
        const int left = (int)((SCREEN_H - 8 - y) / (9.5f * 1.3f));
        y += ui_text_wrap_lines(28, y, 358, 9.5f, FONT_REG, COL_SOFT, lines[i], left < 1 ? 1 : left) + 5;
    }
}

void draw_uninstalled_top(App *a)
{
    ui_text(14, 13, 9, FONT_REG, COL_MUTED, "3DS Recorder");
    ui_text(14, 25, 17, FONT_BOLD, a->uninstallOk ? COL_TEXT : COL_WARN, T(a->uninstallOk ? S_UN_DONE : S_UN_PARTIAL));
    ui_text_wrap(14, 58, 372, 10, FONT_REG, COL_SOFT, T(a->uninstallOk ? S_UN_DONE_BODY : S_UN_PARTIAL_BODY));
}

void draw_uninstall_bottom(App *a)
{
    char also[96], gb[24];
    ui_rect(0, 0, BOTTOM_W, SCREEN_H, COL_SCRIM);
    ui_card(12, 30, 296, 178, 10, COL_SURFACE);
    ui_text(24, 42, 12, FONT_BOLD, COL_TEXT, T(S_UN_ASK));
    ui_text_wrap(24, 62, 272, 9, FONT_REG, COL_SOFT, T(S_UN_ASK_BODY));
    format_gb(gb, sizeof(gb), (u32)(a->files.bytes >> 20));
    char n[40];
    snprintf(also, sizeof(also), T(S_UN_ALSO), i18n_recordings(a->files.count, n, sizeof(n)), gb);
    Rect c = UN_CHECK;
    ui_rrect(c.x + 2, c.y + 4, 16, 16, 3, a->deleteRecordings ? COL_ACCENT : COL_TRACK);
    if (a->deleteRecordings)
        ui_icon(ICON_CHECK, c.x + 10, c.y + 12, 12, COL_WHITE);
    ui_text(c.x + 26, c.y + 5, 9, FONT_REG, COL_TEXT, also);
    if (a->focus == 0)
        focus_ring(c, 5);
    button(UN_BTN[0], T(S_CANCEL), 0, a->focus == 1);
    button(UN_BTN[1], T(S_UNINSTALL), 2, a->focus == 2);
}

void draw_update_bottom(App *a)
{
    char buf[96];
    settings_header(T(S_UPDATES));
    const Rect row = set_row(0);
    ui_card(row.x, row.y, row.w, row.h, 6, COL_SURFACE);
    ui_text(row.x + 9, row.y + 7, 9.5f, FONT_BOLD, COL_TEXT, T(S_UPD_AUTO));
    ui_toggle_c(row.x + row.w - 38, row.y + 4, a->cfg.updates, COL_OK_FILL);
    if (a->focus == UF_AUTO)
        focus_ring(row, 6);

    const UpdPhase p = update_phase();
    if (p == UPD_DOWNLOADING || p == UPD_INSTALLING) {
        const float f = update_progress();
        if (p == UPD_DOWNLOADING)
            snprintf(buf, sizeof(buf), T(S_UPD_DOWNLOADING), (unsigned)(f * 100));
        else
            snprintf(buf, sizeof(buf), "%s", T(S_UPD_INSTALLING));
        ui_text(12, 82, 11, FONT_BOLD, COL_TEXT, buf);
        ui_rrect(12, 104, 296, 8, 4, COL_SURFACE2);
        ui_rrect(12, 104, p == UPD_INSTALLING ? 296 : 296 * f, 8, 4, COL_OK_FILL);
        ui_text_wrap(12, 124, 296, 9, FONT_REG, COL_MUTED, T(S_UPD_KEEP_ON));
        if (p == UPD_INSTALLING)
            ui_spinner(160, 172, 9, COL_FAINT);
    } else if (p == UPD_AVAILABLE || p == UPD_FAILED) {
        const Str why = update_block(a);
        if (why != S_COUNT) {
            const float h = ui_text_wrap_height(262, 9.5f, FONT_REG, T(why)) + 14;
            ui_rrect(12, 76, 296, h, 7, COL_WARN_BG);
            ui_icon(ICON_WARN, 27, 76 + h / 2, 13, COL_WARN);
            ui_text_wrap(42, 83, 262, 9.5f, FONT_REG, COL_WARN, T(why));
        }
    } else if (p == UPD_NONE && update_check() == UPD_CHK_RUNNING) {
        ui_spinner(160, 120, 10, COL_FAINT);
    }

    const UpdButton main = update_main_button();
    if (update_later_shown())
        button(UPD_BTN[0], T(S_LATER), 0, a->focus == UF_LATER);
    if (main != UB_NONE) {
        static const Str LABEL[] = {[UB_UPDATE] = S_UPD_UPDATE, [UB_CHECK] = S_UPD_CHECK_NOW, [UB_CANCEL] = S_CANCEL,
                                    [UB_RESTART] = S_UPD_RESTART, [UB_CLOSE] = S_UPD_CLOSE};
        const Str label = main == UB_UPDATE && p == UPD_FAILED ? S_PH_RETRY : LABEL[main];
        const bool blocked = main == UB_UPDATE && update_block(a) != S_COUNT;
        const int style = blocked ? 3 : main == UB_CANCEL || main == UB_CHECK ? 0 : 1;
        button(UPD_BTN[1], T(label), style, a->focus == UF_MAIN);
    }
}

void draw_uninstalled_bottom(App *a)
{
    (void)a;
    button((Rect){12, 200, 296, 28}, T(S_EXIT), 1, true);
}
