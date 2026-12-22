/* The Gallery and the screenshot viewer. */
#include "titles.h"
#include "app_int.h"

static const char *shot_screens(const GalItem *it, char *buf, size_t cap);

/* ------------------------------------------------------------------ gallery */

#define GAL_ROWS 5
static const Rect DEL_BTN[2] = {{30, 150, 124, 30}, {166, 150, 124, 30}}; /* cancel, delete */

static C3D_Tex g_galTex[2];                 /* the selected recording: top, bottom */
static C3D_Tex g_thumbTex[GAL_ROWS];
static const u16 *g_thumbSrc[GAL_ROWS];     /* which thumbnail each row's texture holds */
static bool g_galTexOk;

/* Several at once: SELECT marks an item, then A or a tap marks more, X deletes them all, B lets them
   go. Kept by name: the list is read again and gets shorter meanwhile. While they are being deleted
   (g_batch) the marks are the ones still to go. */
static char (*g_marks)[32];
static int g_nmarks, g_marksCap;
static int g_batch, g_batchDone, g_batchOk;

static int mark_find(const char *name)
{
    for (int i = 0; i < g_nmarks; i++)
        if (strcmp(g_marks[i], name) == 0)
            return i;
    return -1;
}

static void mark_drop(int i) { memmove(g_marks[i], g_marks[i + 1], (size_t)(--g_nmarks - i) * sizeof(*g_marks)); }

static void mark_toggle(const char *name)
{
    const int at = mark_find(name);
    if (at >= 0) {
        mark_drop(at);
        return;
    }
    if (g_nmarks == g_marksCap) {
        char(*m)[32] = realloc(g_marks, (size_t)(g_marksCap + 32) * sizeof(*m));
        if (!m)
            return;
        g_marks = m;
        g_marksCap += 32;
    }
    snprintf(g_marks[g_nmarks++], sizeof(*g_marks), "%s", name);
}

/* marks of items no longer in the list go (under gal_lock) */
static void marks_prune(const GalList *l)
{
    for (int i = g_nmarks - 1; i >= 0; i--) {
        bool there = false;
        for (int k = 0; k < l->count && !there; k++)
            there = strcmp(l->items[k].name, g_marks[i]) == 0;
        if (!there)
            mark_drop(i);
    }
}

/* "Selected: 3 · 1.2 GB" by the text `fmt` (under gal_lock) */
static void marks_text(const GalList *l, Str fmt, char *buf, size_t cap)
{
    u64 bytes = 0;
    for (int k = 0; k < l->count; k++)
        if (mark_find(l->items[k].name) >= 0)
            bytes += l->items[k].bytes;
    char size[24];
    if (bytes < 10u << 20)
        format_size(size, sizeof(size), bytes);
    else
        format_gb(size, sizeof(size), (u32)(bytes >> 20));
    snprintf(buf, cap, T(fmt), g_nmarks, size);
}

/* Changes when a clip was saved (it is in the list at once) or its copy finished. */
static u32 clips_seen(const App *a) { return prepare_clips_done() + a->st.clips; }

void open_gallery(App *a, const char *select)
{
    g_nmarks = g_batch = 0;
    a->galDeleting = false; /* a deletion left running when the gallery closed has ended with it */
    g_galTexOk = C3D_TexInit(&g_galTex[0], GAL_TEX_W, GAL_TEX_H, GPU_RGB565) &&
                 C3D_TexInit(&g_galTex[1], GAL_TEX_W, GAL_TEX_H, GPU_RGB565);
    for (int i = 0; i < GAL_ROWS && g_galTexOk; i++) {
        g_galTexOk = C3D_TexInit(&g_thumbTex[i], GAL_THUMB_W, GAL_THUMB_H, GPU_RGB565);
        g_thumbSrc[i] = NULL;
    }
    for (int i = 0; i < 2; i++)
        C3D_TexSetFilter(&g_galTex[i], GPU_LINEAR, GPU_LINEAR);
    a->galSel = a->galTop = 0;
    a->galVersion = a->galPreviewVersion = 0;
    a->galConfirm = false;
    snprintf(a->galOpen, sizeof(a->galOpen), "%s", select ? select : "");
    a->galAutoPlay = false;
    a->galClipsDone = clips_seen(a);
    a->galShotsSeen = a->st.shots;
    gal_start();
    go(a, SCR_GALLERY, 0);
}

static void close_gallery(App *a)
{
    gal_stop();
    for (int i = 0; i < 2; i++)
        C3D_TexDelete(&g_galTex[i]);
    for (int i = 0; i < GAL_ROWS; i++)
        C3D_TexDelete(&g_thumbTex[i]);
    g_galTexOk = false;
    refresh(a, true);
    go(a, SCR_PANEL, 1);
}

/* Returns true when the delete was confirmed. */
static bool update_gallery_confirm(App *a, const Input *in)
{
    const u32 d = in->down;
    if (d & (KEY_DLEFT | KEY_DRIGHT))
        a->galConfirmFocus ^= 1;
    bool del = (d & KEY_A) && a->galConfirmFocus == 1;
    bool cancel = (d & KEY_B) || ((d & KEY_A) && a->galConfirmFocus == 0) || hit(DEL_BTN[0], in);
    del = del || hit(DEL_BTN[1], in);
    if (del || cancel)
        a->galConfirm = false;
    return del;
}

static int *g_vis, g_visCap;
static const Rect GAL_FILTER[GF_COUNT] = {{136, 11, 50, 20}, {188, 11, 39, 20}, {229, 11, 39, 20}, {270, 11, 39, 20}};

static bool gal_pass(const GalItem *it, int filter)
{
    if (filter == GF_ALL)
        return true;
    if (gal_is_shot(it))
        return filter == GF_SHOTS;
    const bool clip = it->info && it->clip;
    return filter == GF_CLIPS ? clip : filter == GF_REC && !clip;
}

/* The list's rows (2.1): the shown items under a heading for each day (gallery_days=on), or the
   items alone. a->galTop is the first row on the screen; a day whose heading has scrolled away
   keeps it pinned at the top. */
#define GAL_LIST_Y 36
#define GAL_HEAD_H 16
#define GAL_ITEM_H 40   /* a 36 px card and the gap under it */
static GalRow *g_rows;
static int g_rowsCap, g_nrows, *g_days;

typedef struct {
    int row;        /* into g_rows */
    bool heading;
    Rect r;
} GalSlot;
#define GAL_SLOTS 9

/* g_rows for the nv shown items (g_vis, under gal_lock) */
static int gal_rows(const App *a, const GalList *l, int nv)
{
    if (2 * nv > g_rowsCap) {
        GalRow *r = realloc(g_rows, (size_t)(2 * nv) * sizeof(GalRow));
        int *d = realloc(g_days, (size_t)nv * sizeof(int));
        if (r)
            g_rows = r;
        if (d)
            g_days = d;
        if (!r || !d)
            return g_nrows = 0;
        g_rowsCap = 2 * nv;
    }
    for (int i = 0; i < nv; i++)
        g_days[i] = shot_day(l->items[g_vis[i]].stamp);
    return g_nrows = gal_rows_build(g_days, nv, a->cfg.galDays, g_rows);
}

/* the row of shown item `pos` */
static int gal_row_of(int pos)
{
    for (int i = 0; i < g_nrows; i++)
        if (!g_rows[i].heading && g_rows[i].item == pos)
            return i;
    return 0;
}

/* What is on the screen from a->galTop down: headings and item cards. Returns how many. */
static int gal_slots(const App *a, GalSlot *out)
{
    int k = 0;
    float y = GAL_LIST_Y;
    const int top = a->galTop < g_nrows ? a->galTop : 0;
    if (top < g_nrows && !g_rows[top].heading && a->cfg.galDays) /* its day's heading, pinned */
        for (int h = top - 1; h >= 0; h--)
            if (g_rows[h].heading) {
                out[k++] = (GalSlot){h, true, {10, y, 300, GAL_HEAD_H}};
                y += GAL_HEAD_H;
                break;
            }
    for (int i = top; i < g_nrows && k < GAL_SLOTS; i++) {
        const bool head = g_rows[i].heading;
        /* a heading only with its first card under it */
        if (y + (head ? GAL_HEAD_H + GAL_ITEM_H - 4 : GAL_ITEM_H - 4) > SCREEN_H)
            break;
        out[k++] = (GalSlot){i, head, {10, y, 300, head ? GAL_HEAD_H : GAL_ITEM_H - 4}};
        y += head ? GAL_HEAD_H : GAL_ITEM_H;
    }
    return k;
}

/* a->galTop moved so shown item `pos` is on the screen (its heading too when it is the day's first) */
static void gal_scroll_to(App *a, int pos)
{
    const int r = gal_row_of(pos);
    if (r <= a->galTop || a->galTop >= g_nrows)
        a->galTop = r > 0 && g_rows[r - 1].heading ? r - 1 : r;
    GalSlot sl[GAL_SLOTS];
    for (int guard = 0; guard < g_nrows; guard++) {
        const int n = gal_slots(a, sl);
        bool seen = false;
        for (int i = 0; i < n && !seen; i++)
            seen = sl[i].row == r;
        if (seen)
            break;
        a->galTop++;
    }
}

/* today's yyyymmdd on the console's clock */
static int today_day(void)
{
    char st[16];
    shot_stamp_from_unix(osGetTime() / 1000u - 2208988800ull, st, sizeof(st)); /* 1900 -> 1970 */
    return shot_day(st);
}

/* a day's heading: Today, Yesterday, or its date; and how many */
static void day_heading(int day, int count, char *buf, size_t cap)
{
    if (!day) { /* an older Luma's name, the card gave no time */
        snprintf(buf, cap, "%s · %d", T(S_GAL_NO_DATE), count);
        return;
    }
    const long ago = shot_day_number(today_day()) - shot_day_number(day);
    char date[32];
    const char *name = ago == 0 ? T(S_GAL_TODAY) : ago == 1 ? T(S_GAL_YESTERDAY)
                                                  : i18n_date(day / 10000, day / 100 % 100, day % 100, ago > 300, date, sizeof(date));
    snprintf(buf, cap, "%s · %d", name, count);
}

/* fills g_vis with the indices the filter shows; returns how many (under gal_lock) */
static int gal_vis(const GalList *l, int filter)
{
    if (l->count > g_visCap) {
        int *v = realloc(g_vis, (size_t)l->count * sizeof(int));
        if (!v)
            return 0;
        g_vis = v;
        g_visCap = l->count;
    }
    int n = 0;
    for (int i = 0; i < l->count; i++)
        if (gal_pass(&l->items[i], filter))
            g_vis[n++] = i;
    return n;
}

static int gal_count(const GalList *l, int filter)
{
    int n = 0;
    for (int i = 0; i < l->count; i++)
        n += gal_pass(&l->items[i], filter);
    return n;
}

static int vis_pos(int nv, int sel)
{
    for (int i = 0; i < nv; i++)
        if (g_vis[i] == sel)
            return i;
    return 0;
}

static void delete_next_mark(App *a)
{
    char name[32];
    snprintf(name, sizeof(name), "%s", g_marks[0]);
    mark_drop(0);
    app_log("delete: %s", name);
    a->galDeleting = true;
    gal_delete(name);
}

void update_gallery(App *a, const Input *in)
{
    bool ok;
    if (gal_take_deleted(&ok)) {
        a->galDeleting = false;
        if (g_batch) { /* one of several: the next one, or how it went */
            g_batchDone++;
            g_batchOk += ok;
            char text[96];
            snprintf(text, sizeof(text), T(S_DELETED_N), g_batchOk, g_batch);
            if (g_nmarks) {
                snprintf(a->msg, sizeof(a->msg), "%s", text); /* (say() would log each one) */
                a->msgUntil = a->frame + 240;
                delete_next_mark(a);
            } else {
                app_log("delete: %d asked for, %d tried, %d deleted", g_batch, g_batchDone, g_batchOk);
                g_batch = 0;
                say(a, text);
                refresh(a, true);
            }
        } else {
            say(a, T(ok ? S_DELETED : S_DEL_FAILED));
            refresh(a, true);
        }
    }
    /* a replay clip became a recording: the list is read again, the selection stays on its recording */
    if ((clips_seen(a) != a->galClipsDone || a->st.shots != a->galShotsSeen) && !a->galConfirm && !a->galDeleting) {
        a->galClipsDone = clips_seen(a);
        a->galShotsSeen = a->st.shots;
        gal_lock();
        const GalList *old = gal_list();
        if (old->loaded && a->galSel < old->count)
            snprintf(a->galOpen, sizeof(a->galOpen), "%s", old->items[a->galSel].name);
        gal_unlock();
        gal_stop();
        for (int i = 0; i < GAL_ROWS; i++)
            g_thumbSrc[i] = NULL;
        a->galVersion = a->galPreviewVersion = 0;
        gal_start();
        refresh(a, true);
    }
    gal_lock();
    const GalList *l = gal_list();
    if (l->version != a->galVersion) {
        a->galVersion = l->version;
        for (int i = 0; l->loaded && a->galOpen[0] && i < l->count; i++)
            if (strcmp(l->items[i].name, a->galOpen) == 0)
                a->galSel = i;
        if (l->loaded) {
            a->galOpen[0] = 0;
            const bool marked = g_nmarks > 0;
            marks_prune(l);
            if (marked && !g_nmarks) /* asked about them: not about the current item instead */
                a->galConfirm = false;
        }
    }
    const int n = l->count;
    if (a->galSel >= n)
        a->galSel = n ? n - 1 : 0;
    const GalItem *it = n ? &l->items[a->galSel] : NULL;
    const u32 d = in->down;
    char del[32] = "", want[32] = "";
    bool delMarks = false;
    if (a->galConfirm && it) {
        const bool yes = update_gallery_confirm(a, in);
        if (yes && g_nmarks)
            delMarks = true;
        else if (yes)
            snprintf(del, sizeof(del), "%s", it->name);
    } else {
        a->galConfirm = false;
        int filter = a->galFilter;
        if (d & KEY_DLEFT)
            filter = (filter + GF_COUNT - 1) % GF_COUNT;
        if (d & KEY_DRIGHT)
            filter = (filter + 1) % GF_COUNT;
        for (int f = 0; f < GF_COUNT; f++)
            if (hit(GAL_FILTER[f], in))
                filter = f;
        int nv = gal_vis(l, filter);
        int pos = vis_pos(nv, a->galSel);
        if (filter != a->galFilter) { /* the selection stays where it is, if the filter shows it */
            a->galFilter = filter;
            a->galTop = 0;
            if (!g_batch)
                g_nmarks = 0; /* nothing is deleted that is not in sight */
        }
        gal_rows(a, l, nv);
        if (d & KEY_DUP)
            pos--;
        if (d & KEY_DDOWN)
            pos++;
        if (d & KEY_L)
            pos -= GAL_ROWS - 1;
        if (d & KEY_R)
            pos += GAL_ROWS - 1;
        const bool marking = g_nmarks > 0 && !g_batch;
        bool play = (d & KEY_A) && !marking, mark = !a->galDeleting && ((d & KEY_SELECT) || ((d & KEY_A) && marking));
        GalSlot sl[GAL_SLOTS];
        const int ns = gal_slots(a, sl);
        for (int i = 0; i < ns; i++)
            if (!sl[i].heading && hit(sl[i].r, in)) {
                const int p = g_rows[sl[i].row].item;
                if (marking)
                    mark = !a->galDeleting;
                else
                    play = play || g_vis[p] == a->galSel; /* a second tap opens it */
                pos = p;
            }
        pos = pos < 0 ? 0 : pos >= nv ? (nv ? nv - 1 : 0) : pos;
        a->galSel = nv ? g_vis[pos] : 0;
        it = nv ? &l->items[a->galSel] : NULL;
        if (mark && it)
            mark_toggle(it->name);
        if (it && it->info && a->galAutoPlay && !a->galOpen[0]) { /* Y on the panel: the last recording only */
            a->galAutoPlay = false;
            play = it->readable && !gal_is_shot(it);
        }
        /* not while a deletion runs: the player (or the phone) would hold the file it is deleting,
           and the delete fails ("Could not delete", field logs 2026-12-04: X, then A on the same one) */
        if (play && it && it->info && it->readable && !a->galDeleting) {
            GalItem copy = *it;
            gal_unlock();
            if (gal_is_shot(&copy))
                open_shot(a);
            else
                open_player(a, &copy);
            return;
        }
        if ((d & KEY_X) && it && !a->galDeleting) { /* one deletion at a time: it can take seconds */
            a->galConfirm = true;
            a->galConfirmFocus = 0;
        }
        if ((d & KEY_Y) && it && it->info && it->readable && !a->galDeleting && !g_nmarks) {
            GalItem copy = *it;
            gal_unlock();
            if (gal_is_shot(&copy))
                open_phone_shot(a, &copy);
            else
                open_phone(a, copy.name);
            return;
        }
        if ((d & KEY_B) && g_nmarks) /* the marks go; of several being deleted, the ones not begun stay */
            g_nmarks = 0;
        else if ((d & KEY_B) || hit(BACK_BTN, in)) {
            gal_unlock();
            close_gallery(a);
            return;
        }
    }
    const int nv = gal_vis(l, a->galFilter), pos = vis_pos(nv, a->galSel);
    gal_rows(a, l, nv);
    if (nv)
        gal_scroll_to(a, pos);
    if (n && nv && a->galSel < n)   /* (a filter that shows nothing: no preview of a hidden one) */
        snprintf(want, sizeof(want), "%s", l->items[a->galSel].name);
    gal_unlock();
    /* both take the gallery lock themselves */
    if (want[0])
        gal_want_preview(want);
    if (delMarks) {
        g_batch = g_nmarks;
        g_batchDone = g_batchOk = 0;
        say(a, T(S_DELETING));
        delete_next_mark(a);
    }
    if (del[0]) {
        app_log("delete: %s", del);
        a->galDeleting = true;
        say(a, T(S_DELETING)); /* stopping its conversion first can take a few seconds */
        gal_delete(del);
    }
}

#ifdef UI_TOUR
/* tour.c: the first `n` items marked */
void gal_tour_marks(int n)
{
    g_nmarks = 0;
    gal_lock();
    const GalList *l = gal_list();
    for (int i = 0; l->loaded && i < l->count && i < n; i++)
        mark_toggle(l->items[i].name);
    gal_unlock();
}
#endif

void open_shot(App *a)
{
    a->shotHintUntil = a->frame + SHOT_HINT_FRAMES;
    go(a, SCR_SHOT, 0);
}

/* the next screenshot in the shown list, `dir` 1 or -1; false: none that way */
static bool shot_step(App *a, int dir)
{
    gal_lock();
    const GalList *l = gal_list();
    const int nv = gal_vis(l, a->galFilter);
    char want[32] = "";
    for (int p = vis_pos(nv, a->galSel) + dir; p >= 0 && p < nv && !want[0]; p += dir)
        if (gal_is_shot(&l->items[g_vis[p]]) && l->items[g_vis[p]].readable) {
            a->galSel = g_vis[p];
            snprintf(want, sizeof(want), "%s", l->items[a->galSel].name);
        }
    gal_unlock();
    if (want[0])
        gal_want_preview(want); /* (it takes the gallery's lock itself) */
    return want[0] != 0;
}

void update_shot(App *a, const Input *in)
{
    const u32 d = in->down;
    if (d || in->tapped)
        a->shotHintUntil = a->frame + SHOT_HINT_FRAMES;
    int dir = (d & (KEY_DRIGHT | KEY_R)) ? 1 : (d & (KEY_DLEFT | KEY_L)) ? -1 : 0;
    if (in->tapped && in->tap_y < 200) /* a side of the bottom screen */
        dir = in->tap_x < 100 ? -1 : in->tap_x >= 220 ? 1 : 0;
    if (dir)
        shot_step(a, dir);
    gal_lock();
    const GalList *l = gal_list();
    GalItem it = {0};
    const bool have = l->loaded && a->galSel < l->count;
    if (have)
        it = l->items[a->galSel];
    gal_unlock();
    if ((d & KEY_B) || !have) {
        go(a, SCR_GALLERY, 0);
        return;
    }
    if ((d & KEY_Y) && !a->galDeleting) {   /* (as in the Gallery: not a file being deleted) */
        open_phone_shot(a, &it);
        a->phoneFromShot = true;
        return;
    }
    if ((d & KEY_X) && !a->galDeleting) { /* asked in the Gallery, on this one */
        go(a, SCR_GALLERY, 0);
        a->galConfirm = true;
        a->galConfirmFocus = 0;
    }
}

/* the keys, a slim bar at the foot of the bottom screen while they show */
static void shot_keys(App *a, int pos, int n)
{
    if (a->frame >= a->shotHintUntil)
        return;
    char buf[24];
    ui_rect(0, 214, BOTTOM_W, 26, RGBA(0x0A, 0x0C, 0x10, 0xD8));
    float x = 8;
    ui_icon(ICON_BACK, x + 5, 227, 9, COL_SOFT);
    ui_icon(ICON_NEXT, x + 17, 227, 9, COL_SOFT);
    snprintf(buf, sizeof(buf), "%d / %d", pos, n);
    x += 26 + ui_text(x + 26, 221, 8.5f, FONT_BOLD, COL_TEXT, buf) + 10;
    x += ui_key_hint(x, 220, "Y", T(S_PH_HINT)) + 8;
    x += ui_key_hint(x, 220, "X", T(S_DELETE)) + 8;
    ui_key_hint(x, 220, "B", T(S_BACK));
}

/* a screen the screenshot does not have: what it is instead */
static void shot_info_card(App *a, const GalItem *it, float cx, float w)
{
    char buf[96], size[24], scr[48];
    const float x = cx - w / 2;
    ui_card(x, 60, w, 96, 10, COL_SURFACE);
    ui_rrect(x + 12, 72, 26, 26, 7, it->kind == GAL_SHOT ? COL_SHOT_BG : COL_SURFACE2);
    ui_icon(ICON_CAMERA, x + 25, 85, 13, it->kind == GAL_SHOT ? COL_SHOT : COL_SOFT);
    format_name(buf, sizeof(buf), it->stamp);
    ui_text_fit(x + 46, 74, w - 56, 10.5f, FONT_BOLD, COL_TEXT, buf);
    ui_text_fit(x + 46, 89, w - 56, 8.5f, FONT_REG, COL_MUTED, T(it->kind == GAL_SHOT ? S_TILE_RECORDER : S_GAL_ROSALINA));
    format_size(size, sizeof(size), it->bytes);
    snprintf(buf, sizeof(buf), "%s · %s", shot_screens(it, scr, sizeof(scr)), size);
    ui_text_fit(x + 12, 112, w - 24, 9, FONT_REG, COL_SOFT, buf);
    (void)a;
}

void draw_shot_screen(App *a, int screen)
{
    ui_rect(0, 0, screen ? BOTTOM_W : TOP_W, SCREEN_H, RGBA(0, 0, 0, 0xFF));
    gal_lock();
    const GalList *l = gal_list();
    const GalPreview *p = gal_preview();
    if (!l->loaded || a->galSel >= l->count) {
        gal_unlock();
        return;
    }
    const GalItem it = l->items[a->galSel];
    if (screen == 0 && g_galTexOk && p->version != a->galPreviewVersion) {
        a->galPreviewVersion = p->version;
        upload(&g_galTex[0], p->top, GAL_TEX_W * GAL_TEX_H * 2);
        upload(&g_galTex[1], p->bottom, GAL_TEX_W * GAL_TEX_H * 2);
    }
    const bool mine = g_galTexOk && strcmp(p->name, it.name) == 0;
    const bool hasTop = mine && p->ok && p->hasTop && !it.bottomOnly, hasBottom = mine && p->hasBottom;
    const int nv = gal_vis(l, a->galFilter);
    int pos = 0, n = 0;
    for (int i = 0; i < nv; i++)
        if (gal_is_shot(&l->items[g_vis[i]])) {
            n++;
            if (g_vis[i] == a->galSel)
                pos = n;
        }
    gal_unlock();
    if (screen == 0) {
        if (hasTop)
            ui_tex(&g_galTex[0], 400, 240, 0, 0, 1);
        else if (!mine)
            ui_spinner(200, 120, 14, COL_FAINT);
        else
            shot_info_card(a, &it, 200, 300);
        return;
    }
    if (hasBottom)
        ui_tex(&g_galTex[1], 320, 240, 0, 0, 1);
    else if (mine) {
        shot_info_card(a, &it, 160, 280);
        a->shotHintUntil = a->frame + SHOT_HINT_FRAMES; /* nothing to cover: the keys stay */
    }
    shot_keys(a, pos, n);
}

/* 125000 ms -> "02:05", over an hour "1:02:05"; "≈ " when estimated */
static void format_duration(char *buf, size_t cap, const GalItem *it)
{
    const u32 t = it->durationMs / 1000;
    const char *about = it->ended ? "" : "≈ ";
    if (t >= 3600)
        snprintf(buf, cap, "%s%lu:%02lu:%02lu", about, (unsigned long)(t / 3600), (unsigned long)(t / 60 % 60),
                 (unsigned long)(t % 60));
    else
        snprintf(buf, cap, "%s%02lu:%02lu", about, (unsigned long)(t / 60), (unsigned long)(t % 60));
}

/* "Compacting clip 42%" / "Joining recordings 42%" for a recording whose file is being made; false: none */
static bool work_text(const GalItem *it, char *buf, size_t cap, int *permille, bool *join)
{
    const PrepareWork w = gal_is_shot(it) ? PW_NONE : prepare_work(it->name, permille);
    if (w == PW_NONE)
        return false;
    *join = w == PW_JOIN;
    snprintf(buf, cap, T(*join ? S_JOIN_PCT : S_CLIP_PCT), *permille / 10);
    return true;
}

static void work_bar(float x, float y, float w, float h, int permille, bool join)
{
    ui_rrect(x, y, w, h, h / 2, COL_BG);
    if (permille > 10)
        ui_rrect(x, y, w * permille / 1000.0f, h, h / 2, join ? COL_WARN_FILL : COL_REPLAY);
}

/* The games of a recording: the one that ran longest whose name is known, *more the others' number
   (0: none). NULL: no name. */
static const char *gal_game(const GalItem *it, int *more)
{
    *more = it->gameCount ? it->gameCount - 1 : 0;
    for (int i = 0; it->info && i < it->gameCount; i++) {
        const char *name = titles_name(it->games[i]);
        if (name)
            return name;
    }
    return NULL;
}

/* "Mario Kart 7 · Zelda +1": every name known, then how many are not. False: none known. */
static bool gal_games(const GalItem *it, char *buf, size_t cap)
{
    size_t n = 0;
    int unknown = 0;
    buf[0] = 0;
    for (int i = 0; it->info && i < it->gameCount; i++) {
        const char *name = titles_name(it->games[i]);
        if (name && n + strlen(name) + 8 < cap)
            n += (size_t)snprintf(buf + n, cap - n, "%s%s", n ? " · " : "", name);
        else
            unknown++;
    }
    if (n && unknown)
        snprintf(buf + n, cap - n, " +%d", unknown);
    return n != 0;
}

static void gal_keys(float x, Str open, bool marking)
{
    x += ui_key_hint(x, 216, "A", T(marking ? S_GAL_SELECT : open)) + 10;
    if (!marking)
        x += ui_key_hint(x, 216, "Y", T(S_PH_HINT)) + 10;
    x += ui_key_hint(x, 216, "X", T(S_DELETE)) + 10;
    if (marking)
        ui_key_hint(x, 216, "B", T(S_CANCEL));
}

void draw_gallery_top(App *a)
{
    char buf[96], v[48];
    gal_lock();
    const GalList *l = gal_list();
    const GalPreview *p = gal_preview();
    if (g_galTexOk && p->version != a->galPreviewVersion) {
        a->galPreviewVersion = p->version;
        upload(&g_galTex[0], p->top, GAL_TEX_W * GAL_TEX_H * 2);
        upload(&g_galTex[1], p->bottom, GAL_TEX_W * GAL_TEX_H * 2);
    }
    if (!l->loaded || !l->count) {
        ui_text(14, 13, 15, FONT_BOLD, COL_TEXT, T(S_TILE_GALLERY));
        if (!l->loaded)
            ui_text(14, 40, 10, FONT_REG, COL_MUTED, T(S_GAL_LOADING));
        else {
            char hk[48], hint[96];
            hk_label(hk_mask(a->cfg.hotkey), hk, sizeof(hk));
            snprintf(hint, sizeof(hint), T(S_NO_RECORDINGS_HINT), hk);
            ui_text(14, 40, 11, FONT_BOLD, COL_TEXT, T(S_NO_RECORDINGS));
            ui_text(14, 58, 9, FONT_REG, COL_MUTED, hint);
        }
        gal_unlock();
        return;
    }
    const GalItem *it = &l->items[a->galSel];
    const bool mine = strcmp(p->name, it->name) == 0 && g_galTexOk;
    const bool failed = mine && !p->ok;
    char work[96];
    int workPm = 0;
    bool workJoin = false;
    const bool working = work_text(it, work, sizeof(work), &workPm, &workJoin);   /* this one's card tells it */
    if (it->info && it->bottomOnly)   /* the bottom screen in the top one's place */
        frame_box(27, 14, 120, 90, &g_galTex[1], 320, mine && p->hasBottom, failed || (mine && !p->hasBottom));
    else {
        frame_box(12, 14, 150, 90, &g_galTex[0], 400, mine && p->ok && p->hasTop, failed || (mine && p->ok && !p->hasTop));
        if (!it->info || it->both)
            frame_box(27, 112, 120, 90, &g_galTex[1], 320, mine && p->hasBottom, failed || (mine && !p->hasBottom));
    }
    if (failed)
        ui_text_center(87, 54, 9, FONT_REG, COL_MUTED, T(S_UNREADABLE));

    const float x = 176, w = (388 - x - 6) / 2;
    const bool marking = g_nmarks > 0 && !g_batch;
    if (marking) {
        char some[96];
        marks_text(l, S_GAL_SELECTED, some, sizeof(some));
        ui_text_fit(12, 218, 156, 9.5f, FONT_BOLD, COL_TEXT, some);
    } else if (!g_batch)
        ui_key_hint(12, 216, "SELECT", T(S_GAL_SELECT));
    {   /* "Recording 2 of 6 · 445 MB in all" (the filter's), or the clips being saved */
        const int nv = gal_vis(l, a->galFilter);
        char nth[64], tot[48];
        snprintf(nth, sizeof(nth), T(a->galFilter == GF_ALL ? S_GAL_NTH_ALL : a->galFilter == GF_SHOTS ? S_GAL_NTH_SHOT : S_GAL_NTH),
                 vis_pos(nv, a->galSel) + 1, nv);
        format_gb(v, sizeof(v), (u32)(l->bytes >> 20));
        snprintf(tot, sizeof(tot), T(S_GAL_TOTAL), v);
        char line[192];
        if (working || !clips_text(line, sizeof(line)))
            snprintf(line, sizeof(line), "%s · %s", nth, tot);
        ui_text_fit(x, 13, 388 - x, 9, FONT_REG, COL_MUTED, line);
    }
    format_name(buf, sizeof(buf), it->stamp);
    ui_text(x, 26, 13, FONT_BOLD, COL_TEXT, buf);
    char games[256];
    if (gal_games(it, games, sizeof(games))) { /* what was played, in the file name's place */
        ui_name_font(games);
        ui_text_fit(x, 44, 388 - x, 10, FONT_REG, COL_TEXT, games);
        ui_name_font(NULL);
    } else
        ui_text(x, 45, 8, FONT_REG, COL_FAINT, it->kind == GAL_REC || it->kind == GAL_SHOT ? it->name : LUMA_SHOTS_FS);
    format_gb(v, sizeof(v), (u32)(it->bytes >> 20));
    if (gal_is_shot(it)) { /* a screenshot: whose, how big, which screens */
        char size[24], scr[48];
        format_size(size, sizeof(size), it->bytes);
        stat_card(x, 62, w, T(S_SHOT_SOURCE), T(it->kind == GAL_SHOT ? S_TILE_RECORDER : S_GAL_ROSALINA), NULL);
        stat_card(x + w + 6, 62, w, T(S_SIZE), size, NULL);
        stat_card(x, 118, w * 2 + 6, T(S_SCREENS), it->info && it->readable ? shot_screens(it, scr, sizeof(scr)) : "—", NULL);
        if (it->info && !it->readable)
            ui_text_wrap(x, 176, 212, 9, FONT_REG, COL_WARN, T(S_UNREADABLE));
        gal_keys(x, S_SHOT_VIEW, marking);
        gal_unlock();
        return;
    }
    if (it->info && it->readable) {
        char dur[24], prof[32], drop[16];
        format_duration(dur, sizeof(dur), it);
        snprintf(prof, sizeof(prof), "%s · %u", T(it->clip ? S_GAL_CLIP : S_PROFILE_STD), (unsigned)it->fps);
        if (it->ended)
            snprintf(drop, sizeof(drop), "%lu", (unsigned long)it->dropped);
        else
            snprintf(drop, sizeof(drop), "—");
        stat_card(x, 62, w, T(S_DURATION), dur, NULL);
        stat_card(x + w + 6, 62, w, T(S_SIZE), v, NULL);
        stat_card(x, 118, w, T(S_PROFILE), prof, NULL);
        stat_card(x + w + 6, 118, w, T(S_DROPPED), drop, NULL);
        snprintf(buf, sizeof(buf), "%s · %s%s%s", T(it->audio ? S_WITH_SOUND : S_NO_SOUND),
                 T(it->both ? S_BOTH_SCREENS : it->bottomOnly ? S_BOTTOM_SCREEN : S_TOP_SCREEN), it->inputs ? " · " : "",
                 it->inputs ? T(S_WITH_BUTTONS) : "");
        ui_text(x, 176, 9, FONT_REG, COL_SOFT, buf);
        if (working) {
            ui_card(x, 188, 212, 25, 6, COL_SURFACE);
            ui_spinner(x + 12, 197, 4, workJoin ? COL_WARN : COL_REPLAY_SOFT);
            ui_text_fit(x + 22, 192, 182, 8.5f, FONT_BOLD, workJoin ? COL_WARN : COL_REPLAY_SOFT, work);
            work_bar(x + 8, 206, 196, 3, workPm, workJoin);
        } else if (it->ended && it->ring && prepare_clip_waits(it->name)) { /* a clip whose copy is to come */
            ui_card(x, 188, 212, 25, 6, COL_REPLAY_BG);
            ui_spinner(x + 12, 200.5f, 4.5f, COL_REPLAY_SOFT);
            ui_text_wrap_lines(x + 24, 190, 184, 8, FONT_REG, COL_REPLAY_SOFT, T(S_GAL_QUEUE_NOTE), 2);
        } else if (!it->ended) { /* cut off (power, a crash): hard to miss */
            ui_card(x, 188, 212, 25, 6, COL_WARN_BG);
            ui_icon(ICON_WARN, x + 12, 200.5f, 12, COL_WARN_FILL);
            ui_text_wrap(x + 24, 191, 184, 8.5f, FONT_BOLD, COL_WARN, T(S_NOT_CLOSED));
        } else if (it->durationMs > 10 * 60 * 1000 || (!a->cfg.convertAuto && prepare_state(it->name, NULL) != PS_READY)) {
            /* a long one, or one left as .r3d: the converter on a computer is quicker */
            ui_card(x, 188, 212, 25, 6, COL_INFO_BG);
            ui_icon(ICON_INFO, x + 12, 200.5f, 11, COL_INFO);
            ui_text_wrap_lines(x + 24, 190, 184, 8, FONT_REG, COL_INFO, T(S_GAL_FASTER), 2);
        }
    } else if (it->info) {
        stat_card(x, 62, w, T(S_SIZE), v, NULL);
        ui_text_wrap(x, 120, 212, 9, FONT_REG, COL_WARN, T(S_UNREADABLE));
    } else {
        stat_card(x, 62, w, T(S_SIZE), v, NULL);
        ui_spinner(x + w + 6 + w / 2, 87, 8, COL_FAINT);
    }
    gal_keys(x, S_PLAY, marking);
    gal_unlock();
}

/* an item's title: its time under a day's heading, else its date and time */
static void gal_when(const App *a, const GalItem *it, char *buf, size_t cap)
{
    int h = 0, mi = 0;
    if (!shot_day(it->stamp)) /* no date: its number (top_0001) */
        snprintf(buf, cap, "Rosalina %s", it->name);
    else if (a->cfg.galDays && sscanf(it->stamp + 9, "%2d%2d", &h, &mi) == 2)
        snprintf(buf, cap, "%02d:%02d", h, mi);
    else
        format_short(buf, cap, it->stamp);
}

/* the list thumbnail into its texture (when it changed) and on the card */
static void gal_thumb(const GalItem *it, Rect r, int slot)
{
    if (it->thumb && g_galTexOk) {
        if (g_thumbSrc[slot] != it->thumb) {
            upload(&g_thumbTex[slot], it->thumb, GAL_THUMB_W * GAL_THUMB_H * 2);
            g_thumbSrc[slot] = it->thumb;
        }
        ui_tex(&g_thumbTex[slot], GAL_THUMB_DRAWN_W, GAL_THUMB_DRAWN_H, r.x + 4, r.y + 3, 1);
    } else
        ui_rrect(r.x + 4, r.y + 3, GAL_THUMB_DRAWN_W, GAL_THUMB_DRAWN_H, 3, COL_BG);
}

/* a screenshot's screens: "Top + Bottom", "Top", "Bottom" */
static const char *shot_screens(const GalItem *it, char *buf, size_t cap)
{
    const int p = it->parts & 3;
    if (p == 3)
        snprintf(buf, cap, "%s + %s", T(S_TOP), T(S_BOTTOM));
    else
        snprintf(buf, cap, "%s", T(p == 2 ? S_BOTTOM : S_TOP));
    return buf;
}

/* A screenshot's card: its tag (ours in violet, Rosalina's grey), screens and size. */
static void draw_shot_item(App *a, const GalItem *it, Rect r, int slot, bool sel)
{
    char buf[96], scr[48], size[24];
    ui_card(r.x, r.y, r.w, r.h, 7, sel ? COL_SURFACE2 : COL_SURFACE);
    gal_thumb(it, r, slot);
    gal_when(a, it, buf, sizeof(buf));
    ui_text(r.x + 62, r.y + 4, 11, FONT_BOLD, COL_TEXT, buf);
    const bool ours = it->kind == GAL_SHOT;
    const char *tag = T(ours ? S_GAL_SHOT : S_GAL_ROSALINA);
    const float tw = ui_text_width(8, FONT_BOLD, tag) + (ours ? 12 : 0);
    ui_rrect(r.x + 62, r.y + 19.5f, tw + 10, 13, 4, ours ? COL_SHOT_BG : COL_SURFACE2);
    if (ours)
        ui_icon(ICON_CAMERA, r.x + 72, r.y + 26, 9, COL_SHOT_SOFT);
    ui_text(r.x + 67 + (ours ? 12 : 0), r.y + 21, 8, FONT_BOLD, ours ? COL_SHOT_SOFT : COL_SOFT, tag);
    format_size(size, sizeof(size), it->bytes);
    if (it->info && !it->readable)
        snprintf(buf, sizeof(buf), "%s · %s", T(S_UNREADABLE), size);
    else if (it->info)
        snprintf(buf, sizeof(buf), "%s · %s", shot_screens(it, scr, sizeof(scr)), size);
    else
        snprintf(buf, sizeof(buf), "%s", size);
    const float lx = r.x + 62 + tw + 15;
    ui_text_fit(lx, r.y + 20, r.x + r.w - 8 - lx, 9, FONT_REG, COL_MUTED, buf);
    if (sel)
        focus_ring(r, 7);
}

/* One card of the Gallery's list: thumbnail, when, what it is; `slot` its thumbnail texture. */
static void draw_gal_item(App *a, const GalItem *it, Rect r, int slot, bool sel)
{
    char buf[192], gb[24];
    if (slot >= GAL_ROWS)
        return;
    if (gal_is_shot(it)) {
        draw_shot_item(a, it, r, slot, sel);
        return;
    }
    ui_card(r.x, r.y, r.w, r.h, 7, sel ? COL_SURFACE2 : COL_SURFACE);
    gal_thumb(it, r, slot);
    gal_when(a, it, buf, sizeof(buf));
    const float whenW = ui_text(r.x + 62, r.y + 4, 11, FONT_BOLD, COL_TEXT, buf);
    format_gb(gb, sizeof(gb), (u32)(it->bytes >> 20));
    const bool cut = it->info && it->readable && !it->ended;
    if (it->info && !it->readable)
        snprintf(buf, sizeof(buf), "%s · %s", T(S_UNREADABLE), gb);
    else
        snprintf(buf, sizeof(buf), "%s · %s", T(cut ? S_GAL_CUT : S_PROFILE_STD), gb);
    /* the MP4 for the phone, on the right; the line on the left gets what is left of the row */
    int pm = -1;
    const PrepareState ps = prepare_state(it->name, &pm);
    char st[96] = "";
    u32 stCol = COL_SOFT;
    int workPm = 0;
    bool workJoin = false;
    const bool working = work_text(it, st, sizeof(st), &workPm, &workJoin);
    if (working) /* its file is being made: that first, the MP4 after it */
        stCol = workJoin ? COL_WARN : COL_REPLAY_SOFT;
    else if (ps == PS_READY)
        snprintf(st, sizeof(st), "%s", T(S_GAL_PREP_READY)), stCol = COL_OK;
    else if (ps == PS_FAILED)
        snprintf(st, sizeof(st), "%s", T(S_GAL_PREP_FAILED)), stCol = COL_FAINT;
    else if (ps == PS_WORKING || (ps == PS_QUEUED && pm > 0 && a->cfg.convertAuto)) { /* manual: a paused job waits for a Download */
        snprintf(st, sizeof(st), T(S_GAL_PREP_PCT), pm / 10);
        stCol = ps == PS_WORKING ? COL_WARN : COL_FAINT;
    }
    /* a clip with work to come: a clock before what its MP4 is at, "In queue" when that is nothing yet */
    const bool queued = !working && it->ring && prepare_clip_waits(it->name);
    const bool spin = working || (queued && !st[0]);   /* (the clock: the MP4's state is told, the copy is to come) */
    if (queued && !st[0])
        snprintf(st, sizeof(st), "%s", T(S_GAL_QUEUED)), stCol = COL_REPLAY_SOFT;
    const float right = r.x + r.w - 8, stW = st[0] ? ui_text_width(9, FONT_REG, st) + (queued || spin ? 18 : 6) : 0;
    if (spin)
        ui_spinner(right - stW + 9, r.y + 26, 4, stCol);
    else if (queued)
        ui_icon(ICON_CLOCK, right - stW + 9, r.y + 26, 9, COL_REPLAY_SOFT);
    if (st[0])
        ui_text_right(right, r.y + 20, 9, FONT_REG, stCol, st);
    if (cut)
        ui_icon(ICON_WARN, r.x + 67, r.y + 26, 10, COL_WARN);
    if (it->info && it->readable && it->clip && !cut) {
        /* a replay clip: a tag in the replay LED's blue instead of the profile's name */
        const float tw = ui_text_width(8, FONT_BOLD, T(S_GAL_CLIP));
        ui_rrect(r.x + 62, r.y + 19.5f, tw + 10, 13, 4, COL_REPLAY_BG);
        ui_text(r.x + 67, r.y + 21, 8, FONT_BOLD, COL_REPLAY_SOFT, T(S_GAL_CLIP));
        ui_text_fit(r.x + 62 + tw + 15, r.y + 20, right - stW - (r.x + 62 + tw + 15), 9, FONT_REG, COL_MUTED, gb);
    } else {
        const float lx = r.x + (cut ? 76 : 62);
        ui_text_fit(lx, r.y + 20, right - stW - lx, 9, cut ? FONT_BOLD : FONT_REG, cut ? COL_WARN : COL_MUTED, buf);
    }
    if (it->info && it->readable) {
        format_duration(buf, sizeof(buf), it);
        ui_text_right(right, r.y + 4, 11, FONT_BOLD, COL_TEXT, buf);
        int more;
        const char *game = gal_game(it, &more);
        if (game) { /* the game, between the time and the length; "+1": another one too */
            char plus[8] = "";
            if (more)
                snprintf(plus, sizeof(plus), " +%d", more);
            const float gx = r.x + 62 + whenW + 7, end = right - ui_text_width(11, FONT_BOLD, buf) - 8,
                        pw = ui_text_width(10, FONT_REG, plus);
            ui_name_font(game);
            const float gw = ui_text_fit(gx, r.y + 5, end - pw - gx, 10, FONT_REG, COL_SOFT, game);
            ui_name_font(NULL);
            if (more)
                ui_text(gx + gw, r.y + 5, 10, FONT_REG, COL_MUTED, plus);
        }
    }
    if (working)
        work_bar(r.x + 62, r.y + r.h - 3, r.w - 70, 2, workPm, workJoin);
    if (sel)
        focus_ring(r, 7);
}

void draw_gallery_bottom(App *a)
{
    char buf[192], gb[24]; /* UTF-8 Ukrainian: two bytes a letter */
    gal_lock();
    const GalList *l = gal_list();
    navbar(T(S_TILE_GALLERY));
    if (l->loaded) { /* the filter: All n · ● recordings · ↺ clips · camera screenshots */
        ui_rrect(GAL_FILTER[0].x - 2, GAL_FILTER[0].y - 2, GAL_FILTER[GF_COUNT - 1].x + GAL_FILTER[GF_COUNT - 1].w - GAL_FILTER[0].x + 4,
                 GAL_FILTER[0].h + 4, 7, COL_SURFACE);
        for (int f = 0; f < GF_COUNT; f++) {
            const Rect c = GAL_FILTER[f];
            const bool on = f == a->galFilter;
            const u32 ink = on ? COL_BG : COL_MUTED;
            if (on)
                ui_rrect(c.x, c.y, c.w, c.h, 5, COL_TEXT);
            char num[12];
            snprintf(num, sizeof(num), "%d", gal_count(l, f));
            snprintf(buf, sizeof(buf), "%s", num);
            if (f == GF_ALL) {
                char all[64];
                snprintf(all, sizeof(all), "%s %s", T(S_GAL_ALL), num);
                ui_text_center(c.x + c.w / 2, c.y + 4, 8.5f, FONT_BOLD, ink, all);
            } else {
                const float tw = ui_text_width(8.5f, FONT_BOLD, buf), x0 = c.x + (c.w - tw - 12) / 2;
                if (f == GF_REC)
                    ui_circle(x0 + 4, c.y + c.h / 2, 3, on ? COL_BG : COL_REC);
                else
                    ui_icon(f == GF_SHOTS ? ICON_CAMERA : ICON_REPLAY, x0 + 4, c.y + c.h / 2, 9,
                            on ? COL_BG : f == GF_SHOTS ? COL_SHOT : COL_REPLAY);
                ui_text(x0 + 12, c.y + 4, 8.5f, FONT_BOLD, ink, buf);
            }
        }
    } else
        ui_spinner(296, 21, 7, COL_FAINT);
    const int nv = gal_vis(l, a->galFilter);
    if (l->loaded && !nv) {
        if (a->galFilter == GF_SHOTS) { /* how to take one */
            char hk[48];
            hk_label(hk_mask(a->cfg.shotHotkey), hk, sizeof(hk));
            snprintf(buf, sizeof(buf), T(S_NO_SHOTS_HINT), hk);
            ui_icon(ICON_CAMERA, 160, 92, 22, COL_SHOT);
            ui_text_center(160, 110, 10, FONT_BOLD, COL_TEXT, T(S_NO_SHOTS));
            ui_text_center(160, 128, 8.5f, FONT_REG, COL_MUTED, buf);
        } else
            ui_text_center(160, 110, 10, FONT_REG, COL_MUTED, T(S_NO_RECORDINGS));
    }
    gal_rows(a, l, nv);
    GalSlot sl[GAL_SLOTS];
    const int ns = gal_slots(a, sl);
    int thumbSlot = 0;
    for (int s = 0; s < ns; s++) {
        const GalRow *row = &g_rows[sl[s].row];
        const Rect r = sl[s].r;
        if (sl[s].heading) {
            day_heading(row->day, row->count, buf, sizeof(buf));
            ui_text(r.x + 2, r.y + 2, 8.5f, FONT_BOLD, COL_SOFT, buf);
            continue;
        }
        const int idx = g_vis[row->item];
        const GalItem *it = &l->items[idx];
        draw_gal_item(a, it, r, thumbSlot++, idx == a->galSel);
        if (g_nmarks && mark_find(it->name) >= 0) { /* on its thumbnail */
            ui_rrect(r.x + 4, r.y + 3, GAL_THUMB_DRAWN_W, GAL_THUMB_DRAWN_H, 3, COL_SCRIM);
            ui_circle(r.x + 4 + GAL_THUMB_DRAWN_W / 2.0f, r.y + 3 + GAL_THUMB_DRAWN_H / 2.0f, 9, COL_TEXT);
            ui_icon(ICON_CHECK, r.x + 4 + GAL_THUMB_DRAWN_W / 2.0f, r.y + 3 + GAL_THUMB_DRAWN_H / 2.0f, 11, COL_BG);
        }
    }
    if (a->galConfirm && l->count) {
        const GalItem *it = &l->items[a->galSel];
        char when[48];
        const bool shot = gal_is_shot(it);
        format_name(when, sizeof(when), it->stamp);
        if (shot)
            format_size(gb, sizeof(gb), it->bytes);
        else
            format_gb(gb, sizeof(gb), (u32)(it->bytes >> 20));
        /* Rosalina's: its files in /luma/screenshots go, both screens (and 3D's right eye) */
        snprintf(buf, sizeof(buf), T(!shot ? S_DEL_BODY : it->kind == GAL_SHOT ? S_DEL_SHOT_BODY : S_DEL_LUMA_BODY), when, gb);
        if (g_nmarks)
            marks_text(l, S_DEL_N_BODY, buf, sizeof(buf));
        ui_rect(0, 0, BOTTOM_W, SCREEN_H, COL_SCRIM);
        ui_card(20, 60, 280, 132, 10, COL_SURFACE);
        ui_text(34, 72, 12, FONT_BOLD, COL_TEXT, T(g_nmarks ? S_DEL_N_TITLE : shot ? S_DEL_SHOT_TITLE : S_DEL_TITLE));
        ui_text_wrap(34, 94, 252, 9, FONT_REG, COL_SOFT, buf);
        button(DEL_BTN[0], T(S_CANCEL), 0, a->galConfirmFocus == 0);
        button(DEL_BTN[1], T(S_DEL_BTN), 2, a->galConfirmFocus == 1);
    }
    gal_unlock();
}
