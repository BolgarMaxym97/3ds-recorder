/* The language list. */
#include "app_int.h"

/* the language list: first run (a Continue button under it) or from Settings. Two columns, so
   every language is on screen at once (10 today); more rows than fit scroll, with a bar. */
#define LANG_COLS 2
#define LANG_ROWS_SHOWN 5
#define LANG_ROWS ((LANG_COUNT + LANG_COLS - 1) / LANG_COLS)
static Rect lang_cell(int i, int firstRow, bool first)
{
    const int row = i / LANG_COLS - firstRow, col = i % LANG_COLS;
    return (Rect){10 + col * 153.0f, (first ? 12 : 34) + row * 35.0f, 147, 31};
}
static const Rect LANG_GO = {12, 196, 296, 32};
static int g_langFirst; /* the language list's top row shown */
static Lang g_langSaved; /* lang= in config.ini when the list opened from Settings */

void lang_scroll_to(int lang)
{
    const int row = lang / LANG_COLS;
    g_langFirst = row > LANG_ROWS_SHOWN - 1 ? row - (LANG_ROWS_SHOWN - 1) : 0;
}

/* the texts and the font of a->cfg.lang (Japanese, Chinese: their own font, loaded here) */
void apply_language(App *a)
{
    i18n_set_lang(a->cfg.lang);
    const u64 t0 = osGetTime();
    if (!ui_set_script(LANGS[a->cfg.lang].script))
        app_log("font for %s: not loaded", LANGS[a->cfg.lang].code);
    else if (LANGS[a->cfg.lang].script != SCRIPT_LATIN)
        app_log("font for %s: %llu ms", LANGS[a->cfg.lang].code, osGetTime() - t0);
}

static void set_language(App *a, int lang)
{
    if ((unsigned)lang >= LANG_COUNT || a->cfg.lang == (Lang)lang)
        return;
    a->cfg.lang = (Lang)lang;
    apply_language(a);
    config_set("lang", LANGS[lang].code);
}

/* X on the first screens: the next language, without the list */
void next_language(App *a) { set_language(a, (a->cfg.lang + 1) % LANG_COUNT); }

void open_languages(App *a, Screen back, int backFocus)
{
    a->langFirst = false;
    g_langSaved = a->cfg.lang;
    lang_scroll_to(a->cfg.lang);
    a->langBack = back;
    a->langBackFocus = backFocus;
    go(a, SCR_LANG, a->cfg.lang);
}

/* ------------------------------------------------------------------ language list */

void update_lang(App *a, const Input *in)
{
    const u32 d = in->down;
    const bool first = a->langFirst;
    int f = a->focus;
    if ((d & KEY_DUP) && f >= LANG_COLS)
        f -= LANG_COLS;
    if ((d & KEY_DDOWN) && f + LANG_COLS < LANG_COUNT)
        f += LANG_COLS;
    if ((d & KEY_DLEFT) && f % LANG_COLS)
        f--;
    if ((d & KEY_DRIGHT) && f % LANG_COLS < LANG_COLS - 1 && f + 1 < LANG_COUNT)
        f++;
    if (f / LANG_COLS < g_langFirst)
        g_langFirst = f / LANG_COLS;
    if (f / LANG_COLS > g_langFirst + LANG_ROWS_SHOWN - 1)
        g_langFirst = f / LANG_COLS - (LANG_ROWS_SHOWN - 1);
    for (int i = g_langFirst * LANG_COLS; i < LANG_COUNT && i < (g_langFirst + LANG_ROWS_SHOWN) * LANG_COLS; i++)
        if (hit(lang_cell(i, g_langFirst, first), in))
            f = i;
    if (f != a->focus) { /* the screens switch at once, so the choice shows itself; saved on leaving */
        a->focus = f;
        a->cfg.lang = (Lang)f;
        i18n_set_lang(a->cfg.lang);
    }
    if (first) {
        if ((d & KEY_A) || hit(LANG_GO, in)) {
            a->cfg.langSet = true;
            config_set("lang", LANGS[a->cfg.lang].code);
            apply_language(a);
            go(a, SCR_GUIDE, 0);
        }
        return;
    }
    if ((d & (KEY_A | KEY_B)) || hit(SET_BACK, in)) {
        if (a->cfg.lang != g_langSaved)
            config_set("lang", LANGS[a->cfg.lang].code);
        apply_language(a);
        go(a, a->langBack, a->langBackFocus);
    }
}

/* "Мова · Language": the way back for someone who picked a language they cannot read */
const char *language_label(void)
{
    static char buf[64];
    if (i18n_lang() == LANG_EN)
        return T(S_LANGUAGE);
    snprintf(buf, sizeof(buf), "%s · Language", T(S_LANGUAGE));
    return buf;
}

void draw_lang_top(App *a)
{
    (void)a;
    ui_circle(200, 62, 22, COL_SURFACE);
    ui_circle(200, 62, 7, COL_ACCENT);
    ui_text_center(200, 98, 9, FONT_REG, COL_MUTED, "3DS Recorder");
    ui_text_center(200, 136, 19, FONT_BOLD, COL_TEXT, T(S_LANG_CHOOSE)); /* in the language in focus */
}

void draw_lang_bottom(App *a)
{
    const bool first = a->langFirst;
    if (!first) {
        ui_rrect(SET_BACK.x, SET_BACK.y, SET_BACK.w, SET_BACK.h, 6, COL_SURFACE);
        ui_icon(ICON_BACK, SET_BACK.x + 10.5f, SET_BACK.y + 10.5f, 12, COL_TEXT);
        ui_text(38, 8, 11, FONT_BOLD, COL_TEXT, language_label());
    }
    for (int i = g_langFirst * LANG_COLS; i < LANG_COUNT && i < (g_langFirst + LANG_ROWS_SHOWN) * LANG_COLS; i++) {
        const Rect r = lang_cell(i, g_langFirst, first);
        const bool sel = a->cfg.lang == (Lang)i;
        ui_card(r.x, r.y, r.w, r.h, 8, sel ? COL_SURFACE2 : COL_SURFACE);
        ui_flag_sized(r.x + 9, r.y + (r.h - 24 * 13 / 21.0f) / 2, 24, i);
        ui_text_fit(r.x + 41, r.y + 9, r.w - 41 - (sel ? 24 : 8), 10.5f, FONT_BOLD, COL_TEXT, LANGS[i].name);
        if (sel)
            ui_icon(ICON_CHECK, r.x + r.w - 14, r.y + r.h / 2, 12, COL_ACCENT);
        if (a->focus == i)
            focus_ring(r, 8);
    }
    if (LANG_ROWS > LANG_ROWS_SHOWN) { /* more languages than fit: a scroll bar on the right */
        const Rect top = lang_cell(0, 0, first);
        const float h = LANG_ROWS_SHOWN * 35.0f - 4, thumb = h * LANG_ROWS_SHOWN / LANG_ROWS;
        ui_rrect(313, top.y, 3, h, 1.5f, COL_SURFACE);
        const int range = LANG_ROWS - LANG_ROWS_SHOWN > 0 ? LANG_ROWS - LANG_ROWS_SHOWN : 1;
        ui_rrect(313, top.y + (h - thumb) * g_langFirst / range, 3, thumb, 1.5f, COL_SOFT);
    }
    if (first)
        button(LANG_GO, T(S_LANG_CONTINUE), 1, false);
}
