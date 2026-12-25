#include "gallery.h"
#include "prepare.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bmp.h"
#include "codec.h"
#include "huff.h"
#include "r3d_format.h"
#include "r3d_games.h"
#include "recfile.h"
#include "recorder.h"
#include "shots_core.h"
#include "titles.h"

#define MAX_ITEMS 1000
#define SCAN_LIMIT (8u << 20)      /* bytes read from the start looking for the first keyframes */
#define TAIL_SCAN (256u << 10)     /* bytes read from the end to estimate a cut-off file's length */
#define MAX_RECORD (512u << 10)    /* larger than any frame record: anything bigger is not one */

static Thread g_thread;
static LightLock g_lock;
static LightEvent g_wake;
static volatile bool g_quit, g_hold;
static u64 g_ownTid;                /* this app: not a game to name a recording after */

/* shared with the UI, under g_lock */
static GalList g_list;
static GalPreview g_preview;
static char g_want[32];
static char g_deleteName[32];
static bool g_deleteDone, g_deleteOk;

/* the thread's own */
static u16 *g_frame;               /* one decoded screen, column-major (400 x 240 words) */
static u16 *g_work[2];             /* tiled top / bottom being filled before a swap */

/* ------------------------------------------------------------------ pixels */

/* Index of pixel (x, y from the top) in a GPU tiled texture `w` wide (8 x 8 tiles, Morton order). */
static inline u32 tiled(u32 x, u32 y, u32 w)
{
    return (((y >> 3) * (w >> 3) + (x >> 3)) << 6) |
           ((x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3));
}

/* A screen as the recorder stores it (column-major, word 0 = bottom row) into a tiled texture. */
static void to_texture(const u16 *frame, u32 cols, u16 *tex)
{
    for (u32 x = 0; x < cols; x++) {
        const u16 *col = frame + x * 240;
        for (u32 y = 0; y < 240; y++)
            tex[tiled(x, y, GAL_TEX_W)] = col[239 - y];
    }
}

/* The top screen shrunk `k` x (400 x 240 -> 400/k x 240/k), box-averaged, into a tiled texture
   `texW` x `texH`: 8 x for the list (50 x 30), 4 x for the panel's last recording (100 x 60). */
static void to_thumb(const u16 *frame, u16 *thumb, u32 texW, u32 texH, u32 k)
{
    memset(thumb, 0, texW * texH * 2);
    const u32 n = k * k;
    for (u32 ty = 0; ty < 240 / k; ty++)
        for (u32 tx = 0; tx < 400 / k; tx++) {
            u32 r = 0, g = 0, b = 0;
            for (u32 dx = 0; dx < k; dx++)
                for (u32 dy = 0; dy < k; dy++) {
                    const u16 v = frame[(tx * k + dx) * 240 + 239 - (ty * k + dy)];
                    r += v >> 11;
                    g += (v >> 5) & 63;
                    b += v & 31;
                }
            thumb[tiled(tx, ty, texW)] = (u16)((r / n) << 11 | (g / n) << 5 | (b / n));
        }
}

/* ------------------------------------------------------------------ files */

static bool rec_at(const RecFile *r, u64 off, void *buf, u32 len)
{
    return recfile_read(r, off, buf, len) == len;
}

static bool read_at(Handle f, u64 off, void *buf, u32 len)
{
    u32 got = 0;
    return R_SUCCEEDED(FSFILE_Read(f, &got, off, buf, len)) && got == len;
}

static bool plausible(const R3dRecHeader *h)
{
    const u32 m = h->magic;
    return (m == R3D_MAGIC_YFRAME || m == R3D_MAGIC_HFRAME || m == R3D_MAGIC_DFRAME || m == R3D_MAGIC_QFRAME || m == R3D_MAGIC_CFRAME || m == R3D_MAGIC_XFRAME ||
            m == R3D_MAGIC_FRAME || m == R3D_MAGIC_AUDIO) &&
           h->len < MAX_RECORD && (h->screen & 0x3F) <= R3D_STREAM_AUDIO && h->timeUs < 6u * 3600u * 1000000u;
}

/* Header and end record; a file without R3DE: its length estimated from the last records found
   in its tail (records are 16-byte aligned, so a record header starts on one of those). */
static void read_info(GalItem *it)
{
    RecFile f;
    if (!recfile_open(&f, it->name))
        return;
    const R3dFileHeader fh = f.clip.fh;
    const u64 bytes = f.clip.size;   /* (a replay clip's file is larger: it->bytes, what it takes on the card) */
    it->readable = true;
    it->fps = fh.fps;
    it->both = fh.mode == R3D_MODE_FULL_BOTH;
    it->bottomOnly = fh.mode == R3D_MODE_FULL_BOTTOM;
    it->audio = fh.audioRate != 0;
    it->clip = (fh.flags & R3D_FILE_CLIP) != 0;
    it->inputs = (fh.flags & R3D_FILE_INPUT) != 0;
    struct {
        R3dRecHeader h;
        R3dEndInfo e;
    } end;
    if (bytes >= sizeof(fh) + sizeof(end) &&
        rec_at(&f, bytes - sizeof(end), &end, sizeof(end)) && end.h.magic == R3D_MAGIC_END &&
        end.h.len == sizeof(R3dEndInfo)) {
        it->ended = true;
        it->durationMs = end.h.timeUs / 1000;
        it->dropped = end.e.dropped;
    } else if (bytes > sizeof(fh) + 16) {
        u64 from = bytes > sizeof(fh) + TAIL_SCAN ? bytes - TAIL_SCAN : sizeof(fh);
        from = sizeof(fh) + ((from - sizeof(fh)) & ~15ull);
        const u32 len = (u32)((bytes - from) & ~15ull);
        u8 *buf = malloc(len);
        if (buf && rec_at(&f, from, buf, len)) {
            u32 last = 0;
            for (u32 p = 0; p + sizeof(R3dRecHeader) <= len; p += 16) {
                const R3dRecHeader *h = (const R3dRecHeader *)(buf + p);
                if (plausible(h) && h->timeUs > last)
                    last = h->timeUs;
            }
            it->durationMs = last / 1000;
        }
        free(buf);
    }
    /* the programs that ran: the list before the end record, else what the header names */
    R3dGame games[R3D_GAMES_MAX];
    u8 tail[R3D_GAMES_TAIL];
    u32 n = 0;
    const u64 body = it->ended ? bytes - sizeof(fh) - sizeof(end) : 0;
    const u32 take = body < sizeof(tail) ? (u32)body : (u32)sizeof(tail);
    if (take && rec_at(&f, bytes - sizeof(end) - take, tail, take))
        n = r3d_games_get(tail, take, games);
    if (!n)
        r3d_games_note(games, &n, fh.titleId, 0);
    it->gameCount = (u8)r3d_games_rank(games, n, it->durationMs * 1000u, g_ownTid, it->games, GAL_GAMES);
    recfile_close(&f);
}

/* Finds the first keyframe of the screens in `want` (bit 0 top, bit 1 bottom), decodes each into
   `frame` (400 x 240, column-major) and hands it to `got`. Returns the screens found. Looks only for
   screens the file has: the other one of a one-screen recording sent it through all of SCAN_LIMIT, a
   small read a record, and next to a join each waits for the card (the gallery did not close for 57 s,
   O3DS 2026-12-25). The gallery's own thread stops when the gallery closes. */
static int scan_keys(const char *name, int want, u16 *frame, void (*got)(int screen, const u16 *frame, void *ctx),
                     void *ctx)
{
    RecFile f;
    if (!recfile_open(&f, name))
        return 0;
    const u32 mode = f.clip.fh.mode;
    want &= mode == R3D_MODE_FULL_BOTH ? 3 : mode == R3D_MODE_FULL_BOTTOM ? 2 : 1;
    const bool ours = frame == g_frame;
    int found = 0;
    u8 *payload = NULL;
    u64 off = sizeof(R3dFileHeader);
    while (found != want && off < SCAN_LIMIT && !(ours && g_quit)) {
        R3dRecHeader h;
        if (!rec_at(&f, off, &h, sizeof(h)))
            break;
        clip_rec(&f.clip, off, &h);
        off += sizeof(h);
        const u32 m = h.magic;
        const bool delta = m == R3D_MAGIC_YFRAME || m == R3D_MAGIC_HFRAME || m == R3D_MAGIC_DFRAME || m == R3D_MAGIC_QFRAME || m == R3D_MAGIC_CFRAME || m == R3D_MAGIC_XFRAME;
        if (m == R3D_MAGIC_PAD || m == R3D_MAGIC_AUDIO || m == R3D_MAGIC_DSPMEM || m == R3D_MAGIC_INPUT || m == R3D_MAGIC_VOICE ||
            (m != R3D_MAGIC_FRAME && !delta && m != R3D_MAGIC_END && r3d_skippable(m, h.len))) {   /* the buttons, a newer type */
            off += h.len;
            continue;
        }
        const u32 sc = h.screen & 0x3F;
        if ((m != R3D_MAGIC_FRAME && !delta) || sc > 1 || h.len > MAX_RECORD)
            break;
        const u32 stored = delta ? (h.len + 15) & ~15u : h.len;
        const u32 cols = sc == 0 ? 400 : 320, words = cols * 240;
        const bool key = m == R3D_MAGIC_FRAME || (h.screen & R3D_SCREEN_KEY);
        if (key && m != R3D_MAGIC_DFRAME && (want & (1 << sc)) && !(found & (1 << sc)) && h.cols == cols) {
            if (!payload && !(payload = malloc(MAX_RECORD)))
                break;
            int bad = !rec_at(&f, off, payload, h.len);
            if (!bad) {
                if (m == R3D_MAGIC_FRAME) {
                    bad = h.len < words * 2;
                    if (!bad)
                        memcpy(frame, payload, words * 2);
                } else if (m == R3D_MAGIC_YFRAME)
                    bad = codec_xr32_decode(payload, h.len, frame, words, 1);
                else if (m == R3D_MAGIC_QFRAME)
                    bad = codec_q565_decode(payload, h.len, frame, words);
                else if (m == R3D_MAGIC_CFRAME)
                    bad = codec_c420_decode(payload, h.len, frame, cols, 240);
                else if (m == R3D_MAGIC_HFRAME) {
                    static HuffTables tables;   /* the gallery's thread only */
                    bad = huff_xr32_decode(payload, h.len, frame, words, 1, &tables);
                }
                else
                    bad = codec_xrle_decode(payload, h.len, frame, words, 1);
            }
            if (!bad) {
                if (sc == 1)   /* what the buffer held to the right of the narrower screen */
                    memset(frame + words, 0, (400 * 240 - words) * 2);
                got((int)sc, frame, ctx);
                found |= 1 << sc;
            }
        }
        off += stored;
    }
    free(payload);
    recfile_close(&f);
    return found;
}

static int g_thumbScreen;   /* the screen the list thumbnail shows (1: a bottom-screen-only recording) */

static void got_preview(int screen, const u16 *frame, void *thumb)
{
    to_texture(frame, screen == 0 ? 400 : 320, g_work[screen]);
    if (screen == g_thumbScreen && thumb)
        to_thumb(frame, thumb, GAL_THUMB_W, GAL_THUMB_H, 8);
}

static void got_thumb(int screen, const u16 *frame, void *thumb)
{
    (void)screen;
    to_thumb(frame, thumb, GAL_THUMB_W, GAL_THUMB_H, 8);
}

/* The selected recording: g_work[0] / [1] (tiled) and its list thumbnail. */
static int read_frames(const char *name, int want, u16 *thumb)
{
    g_thumbScreen = want == 2 ? 1 : 0;
    return scan_keys(name, want, g_frame, got_preview, thumb);
}

static void got_last(int screen, const u16 *frame, void *thumb)
{
    (void)screen;
    to_thumb(frame, thumb, GAL_LAST_W, GAL_LAST_H, 4);
}

bool gal_last_thumb(const char *name, u16 *thumb)
{
    u16 *frame = malloc(400 * 240 * 2);
    const bool ok = frame && (scan_keys(name, 1, frame, got_last, thumb) == 1 ||
                              scan_keys(name, 2, frame, got_last, thumb) == 2);   /* bottom screen only */
    free(frame);
    return ok;
}

/* ------------------------------------------------------------------ screenshots */

bool gal_shot_path(const GalItem *it, int screen, char *path, size_t cap)
{
    if (it->kind == GAL_SHOT) {
        snprintf(path, cap, SHOT_FILES_FS "/%s", it->name);
        return true;
    }
    if (!(it->parts & (1 << screen)))
        return false;
    char file[48];
    shot_luma_file(it->kind == GAL_LUMA ? SHOT_LUMA : SHOT_LUMA_OLD, it->name, screen ? SHOT_PART_BOTTOM : SHOT_PART_TOP, file,
                   sizeof(file));
    snprintf(path, cap, LUMA_SHOTS_FS "/%s", file);
    return true;
}

static Handle open_path(const char *path)
{
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, recorder_archive(), fsMakePath(PATH_ASCII, path), FS_OPEN_READ, 0)))
        return 0;
    return f;
}

/* A BMP's header: which screens it holds (bmp_layout), 0 when it is not a screenshot. */
static int shot_header(Handle f, BmpInfo *bi, BmpRegion reg[2])
{
    u8 h[BMP_HEADER];
    return read_at(f, 0, h, sizeof(h)) && bmp_parse(h, sizeof(h), bi) ? bmp_layout(bi, reg) : 0;
}

#define SHOT_CHUNK 24   /* rows read at a time */

/* One screen of a screenshot into `frame` (column-major, as a recording's: 240 words a column,
   word 0 the bottom row; the columns past a 320-wide screen black). */
static bool decode_shot(const GalItem *it, int screen, u16 *frame)
{
    char path[96];
    if (!gal_shot_path(it, screen, path, sizeof(path)))
        return false;
    Handle f = open_path(path);
    if (!f)
        return false;
    BmpInfo bi;
    BmpRegion reg[2];
    bool ok = (shot_header(f, &bi, reg) & (1 << screen)) != 0;
    u8 *rows = ok ? malloc((size_t)bi.rowBytes * SHOT_CHUNK) : NULL;
    ok = ok && rows;
    if (ok) {
        memset(frame, 0, 400 * 240 * 2);
        u16 *fr[2] = {screen == 0 ? frame : NULL, screen == 1 ? frame : NULL};
        const u32 y0 = reg[screen].y0;
        for (u32 y = y0; ok && y < y0 + BMP_ROWS; y += SHOT_CHUNK) {
            /* the chunk's rows y .. y + n - 1 (from the top) as stored: bottom-up, the last one first */
            const u32 n = y0 + BMP_ROWS - y < SHOT_CHUNK ? y0 + BMP_ROWS - y : SHOT_CHUNK;
            const u32 first = bi.topDown ? y : bi.h - (y + n);
            ok = read_at(f, bi.offset + (u64)first * bi.rowBytes, rows, n * bi.rowBytes);
            for (u32 i = 0; ok && i < n; i++)
                bmp_row_to_frames(&bi, reg, y + i, rows + (size_t)(bi.topDown ? i : n - 1 - i) * bi.rowBytes, fr);
        }
    }
    free(rows);
    FSFILE_Close(f);
    return ok;
}

/* scan_keys' counterpart: the screens in `want` a screenshot has, each handed to got() */
static int scan_shot(const GalItem *it, int want, u16 *frame, void (*got)(int screen, const u16 *frame, void *ctx), void *ctx)
{
    int found = 0;
    for (int sc = 0; sc < 2; sc++)
        if ((want & (1 << sc)) && decode_shot(it, sc, frame)) {
            got(sc, frame, ctx);
            found |= 1 << sc;
        }
    return found;
}

/* a screenshot's details: its screens (ours: from the header), readable */
static void read_shot_info(GalItem *it)
{
    if (it->kind != GAL_SHOT) {
        it->readable = it->parts != 0;
        it->both = (it->parts & 3) == 3;
        it->bottomOnly = it->parts == 2;
        return;
    }
    char path[96];
    gal_shot_path(it, 0, path, sizeof(path));
    Handle f = open_path(path);
    if (!f)
        return;
    BmpInfo bi;
    BmpRegion reg[2];
    it->parts = (u8)shot_header(f, &bi, reg);
    FSFILE_Close(f);
    it->readable = it->parts != 0;
    it->both = it->parts == 3;
    it->bottomOnly = it->parts == 2;
}

static int cmp_newest(const void *a, const void *b)
{
    const GalItem *x = a, *y = b;
    const int c = strcmp(y->stamp, x->stamp);
    return c ? c : strcmp(y->name, x->name);
}

static void ascii_name(const FS_DirectoryEntry *e, char *out, size_t cap)
{
    size_t k = 0;
    for (; k + 1 < cap && e->name[k]; k++)
        out[k] = e->name[k] < 0x80 ? (char)e->name[k] : '?';
    out[k] = 0;
}

/* The screenshots of one folder into items[n..]: ours one file each, Rosalina's one item a stem
   (its _top / _bot files; the 3D right eye left out). Returns the new count. */
static int read_shots(GalItem *items, int n, u64 *bytes, bool ours)
{
    Handle dir = 0;
    const char *folder = ours ? SHOT_FILES_FS : LUMA_SHOTS_FS;
    if (R_FAILED(FSUSER_OpenDirectory(&dir, recorder_archive(), fsMakePath(PATH_ASCII, folder))))
        return n;
    const int first = n;
    static FS_DirectoryEntry e[16];
    u32 got = 0;
    while (n < MAX_ITEMS && R_SUCCEEDED(FSDIR_Read(dir, &got, 16, e)) && got > 0)
        for (u32 i = 0; i < got && n < MAX_ITEMS; i++) {
            if (e[i].attributes & FS_ATTRIBUTE_DIRECTORY)
                continue;
            char file[64];
            ShotName sn;
            ascii_name(&e[i], file, sizeof(file));
            if (!shot_parse(file, ours, &sn) || sn.part == SHOT_PART_RIGHT)
                continue;
            *bytes += e[i].fileSize;
            GalItem *it = NULL;
            for (int j = first; j < n && !it && !ours; j++)
                if (strcmp(items[j].name, sn.stem) == 0)
                    it = &items[j];
            if (!it) {
                it = &items[n++];
                memset(it, 0, sizeof(*it));   /* (a removed item's copy may be left in this slot) */
                snprintf(it->name, sizeof(it->name), "%s", sn.stem);
                it->kind = ours ? GAL_SHOT : sn.kind == SHOT_LUMA ? GAL_LUMA : GAL_LUMA_OLD;
                if (sn.stamp[0])
                    snprintf(it->stamp, sizeof(it->stamp), "%s", sn.stamp);
                else { /* the older Luma names have no date: the file's */
                    char path[96];
                    u64 mtime = 0;
                    snprintf(path, sizeof(path), "sdmc:" LUMA_SHOTS_FS "/%s", file);
                    if (archive_getmtime(path, &mtime) == 0 && mtime >= 1293840000ull) /* (2011: the 3DS) */
                        shot_stamp_from_unix(mtime, it->stamp, sizeof(it->stamp));
                    else
                        snprintf(it->stamp, sizeof(it->stamp), "00000000_000000");
                }
            }
            it->bytes += e[i].fileSize;
            if (sn.part != SHOT_PART_ALL)
                it->parts |= sn.part == SHOT_PART_TOP ? 1 : 2;
        }
    FSDIR_Close(dir);
    return n;
}

static void read_list(void)
{
    GalItem *items = calloc(MAX_ITEMS, sizeof(GalItem));
    int n = 0;
    u64 bytes = 0;
    Handle dir = 0;
    /* continuations waiting to be joined to the recording they go on from (prepare.c, join.h):
       not shown on their own; their part appears in that recording once joined */
    static char joins[MAX_ITEMS][16];
    int nj = 0;
    if (items && R_SUCCEEDED(FSUSER_OpenDirectory(&dir, recorder_archive(), fsMakePath(PATH_ASCII, REC_FILES_FS)))) {
        static FS_DirectoryEntry e[16];
        u32 got = 0;
        int oldest = -1;   /* full: the oldest recording kept, which a newer one takes the place of */
        while (R_SUCCEEDED(FSDIR_Read(dir, &got, 16, e)) && got > 0)
            for (u32 i = 0; i < got; i++) {
                if (!(e[i].attributes & FS_ATTRIBUTE_DIRECTORY) && strcmp(e[i].shortExt, "JOI") == 0) {
                    if (nj >= MAX_ITEMS)
                        continue;
                    u32 k = 0;
                    for (; k < 15 && e[i].name[k]; k++)
                        joins[nj][k] = (char)e[i].name[k];
                    joins[nj][k] = 0;
                    if (k == 15 && e[i].name[15] == '.')
                        nj++;
                    continue;
                }
                char name[20];
                bool clip;
                if (!recfile_entry(&e[i], name, &clip))
                    continue;
                if (clip) {   /* its copy is there too (prepare.c was stopped between the two): one item */
                    char path[96];
                    snprintf(path, sizeof(path), REC_FILES_FS "/%s", name);
                    Handle made = open_path(path);
                    if (made) {
                        FSFILE_Close(made);
                        continue;
                    }
                }
                bytes += e[i].fileSize;   /* (the card's use: every recording, shown or not) */
                /* more than MAX_ITEMS: the newest are shown (the folder's order is not the time's once
                   files were deleted; a new recording must not be missing) */
                if (n >= MAX_ITEMS) {
                    if (oldest < 0)
                        for (int k = oldest = 0; k < n; k++)
                            if (strcmp(items[k].name, items[oldest].name) < 0)
                                oldest = k;
                    if (strcmp(name, items[oldest].name) <= 0)
                        continue;
                }
                GalItem *it;
                if (n >= MAX_ITEMS) {
                    it = &items[oldest];
                    oldest = -1;
                } else
                    it = &items[n++];
                memset(it, 0, sizeof(*it));
                snprintf(it->name, sizeof(it->name), "%s", name);
                it->ring = clip;
                snprintf(it->stamp, sizeof(it->stamp), "%.15s", it->name);
                it->bytes = e[i].fileSize;
            }
        FSDIR_Close(dir);
    }
    for (int i = 0; i < n;) {
        bool waiting = false;
        for (int j = 0; j < nj && !waiting; j++)
            waiting = strncmp(items[i].name, joins[j], 15) == 0 && !prepare_join_failed(items[i].name);
        if (!waiting) {
            i++;
            continue;
        }
        bytes -= items[i].bytes;
        items[i] = items[--n];
    }
    if (items) {
        n = read_shots(items, n, &bytes, true);
        n = read_shots(items, n, &bytes, false);
    }
    if (n)
        qsort(items, n, sizeof(GalItem), cmp_newest);
    LightLock_Lock(&g_lock);
    g_list.items = items;
    g_list.count = n;
    g_list.bytes = bytes;
    g_list.loaded = true;
    g_list.version++;
    LightLock_Unlock(&g_lock);
}

static GalItem *find(const char *name)
{
    for (int i = 0; i < g_list.count; i++)
        if (strcmp(g_list.items[i].name, name) == 0)
            return &g_list.items[i];
    return NULL;
}

/* ------------------------------------------------------------------ thread */

static bool do_delete(void)
{
    char name[32];
    LightLock_Lock(&g_lock);
    snprintf(name, sizeof(name), "%s", g_deleteName);
    g_deleteName[0] = 0;
    LightLock_Unlock(&g_lock);
    if (!name[0])
        return false;
    LightLock_Lock(&g_lock);
    const GalItem *was = find(name);
    GalItem item = was ? *was : (GalItem){.kind = GAL_REC};
    LightLock_Unlock(&g_lock);
    bool ok;
    if (gal_is_shot(&item)) { /* a screenshot: its files (Rosalina's: both screens and the 3D right eye) */
        char path[96];
        ok = true;
        for (int sc = 0; sc < 2; sc++)
            if ((sc == 0 || item.kind != GAL_SHOT) && gal_shot_path(&item, sc, path, sizeof(path)) &&
                R_FAILED(FSUSER_DeleteFile(recorder_archive(), fsMakePath(PATH_ASCII, path)))) {
                Handle probe = open_path(path);
                if (probe) {
                    FSFILE_Close(probe);
                    ok = false;
                }
            }
        if (item.kind != GAL_SHOT) {
            char file[48];
            shot_luma_file(item.kind == GAL_LUMA ? SHOT_LUMA : SHOT_LUMA_OLD, item.name, SHOT_PART_RIGHT, file, sizeof(file));
            snprintf(path, sizeof(path), LUMA_SHOTS_FS "/%s", file);
            FSUSER_DeleteFile(recorder_archive(), fsMakePath(PATH_ASCII, path));
        }
    } else {
        prepare_forget(name); /* the MP4 made from it (and a half-made one) goes too */
        static const char *const ext[2] = {"r3d", "rpl"};   /* a replay clip, its copy, or both */
        ok = true;
        for (int i = 0; i < 2; i++) {
            char path[96];
            snprintf(path, sizeof(path), REC_FILES_FS "/%.15s.%s", name, ext[i]);
            if (R_SUCCEEDED(FSUSER_DeleteFile(recorder_archive(), fsMakePath(PATH_ASCII, path))))
                continue;
            Handle probe = open_path(path);   /* not there (or deleted twice): that is what was asked */
            if (probe) {
                FSFILE_Close(probe);
                ok = false;
            }
        }
    }
    LightLock_Lock(&g_lock);
    GalItem *it = ok ? find(name) : NULL;
    if (it) {
        free(it->thumb);
        g_list.bytes -= it->bytes;
        const int i = (int)(it - g_list.items);
        memmove(it, it + 1, (size_t)(g_list.count - i - 1) * sizeof(GalItem));
        g_list.count--;
        g_list.version++;
    }
    g_deleteDone = true;
    g_deleteOk = ok;
    LightLock_Unlock(&g_lock);
    return true;
}

static bool do_preview(void)
{
    char name[32];
    int want = 1;   /* screens to read: bit 0 top, bit 1 bottom */
    LightLock_Lock(&g_lock);
    const bool need = g_want[0] && strcmp(g_want, g_preview.name) != 0;
    snprintf(name, sizeof(name), "%s", g_want);
    GalItem *it = need ? find(name) : NULL;
    GalItem copy = {0};
    if (it) {
        want = !it->info || it->both ? 3 : it->bottomOnly ? 2 : 1;
        copy = *it;
    }
    LightLock_Unlock(&g_lock);
    if (!need)
        return false;
    u16 *thumb = malloc(GAL_THUMB_W * GAL_THUMB_H * 2);
    int got = 0;
    if (it && gal_is_shot(&copy)) {
        g_thumbScreen = want == 2 ? 1 : 0;
        got = scan_shot(&copy, want, g_frame, got_preview, thumb);
    } else if (it)
        got = read_frames(name, want, thumb);
    const int primary = want == 2 ? 2 : 1;   /* the screen the thumbnail comes from */
    LightLock_Lock(&g_lock);
    snprintf(g_preview.name, sizeof(g_preview.name), "%s", name);
    /* (details not read yet: a screen it has is enough, a bottom-only one too) */
    g_preview.ok = (got & primary) != 0 || (it && !copy.info && got);
    g_preview.hasTop = (got & 1) != 0;
    g_preview.hasBottom = (got & 2) != 0;
    for (int s = 0; s < 2; s++) { /* the decoded buffers become the shown ones */
        u16 *shown = s ? g_preview.bottom : g_preview.top;
        if (s)
            g_preview.bottom = g_work[1];
        else
            g_preview.top = g_work[0];
        g_work[s] = shown;
    }
    g_preview.version++;
    it = find(name);
    if (it && (got & primary) && !it->thumb) {
        it->thumb = thumb;
        thumb = NULL;
        g_list.version++;
    }
    LightLock_Unlock(&g_lock);
    free(thumb);
    return true;
}

/* One item still missing its details, then its thumbnail, from the top of the list. */
static bool do_next_item(void)
{
    char name[32] = "";
    bool needInfo = false;
    LightLock_Lock(&g_lock);
    for (int i = 0; i < g_list.count && !name[0]; i++)
        if (!g_list.items[i].info) {
            snprintf(name, sizeof(name), "%s", g_list.items[i].name);
            needInfo = true;
        }
    GalItem copy = {0};
    for (int i = 0; i < g_list.count && !name[0]; i++) {
        const GalItem *it = &g_list.items[i];
        if (!it->thumb && !it->thumbFailed && it->readable) {
            snprintf(name, sizeof(name), "%s", it->name);
            copy = *it;
        }
    }
    if (needInfo) {   /* found under the same lock (a NULL here would be a list changed underneath) */
        const GalItem *found = find(name);
        if (found)
            copy = *found;
        else
            name[0] = 0;
    }
    LightLock_Unlock(&g_lock);
    if (!name[0])
        return false;
    if (needInfo) {
        if (gal_is_shot(&copy))
            read_shot_info(&copy);
        else
            read_info(&copy);
        for (int i = 0; i < copy.gameCount; i++)
            titles_learn(copy.games[i]);
        LightLock_Lock(&g_lock);
        GalItem *it = find(name);
        if (it) {
            it->readable = copy.readable;
            it->ended = copy.ended;
            it->audio = copy.audio;
            it->both = copy.both;
            it->bottomOnly = copy.bottomOnly;
            it->clip = copy.clip;
            it->inputs = copy.inputs;
            it->fps = copy.fps;
            it->durationMs = copy.durationMs;
            it->dropped = copy.dropped;
            it->parts = copy.parts;
            memcpy(it->games, copy.games, sizeof(it->games));
            it->gameCount = copy.gameCount;
            it->info = true;
            g_list.version++;
        }
        LightLock_Unlock(&g_lock);
        return true;
    }
    u16 *thumb = malloc(GAL_THUMB_W * GAL_THUMB_H * 2);
    const int shotWant = copy.parts & 1 ? 1 : 2;   /* a screenshot: its top screen, else its bottom one */
    const int got = !thumb ? 0 : gal_is_shot(&copy) ? scan_shot(&copy, shotWant, g_frame, got_thumb, thumb) != 0
                                                      : scan_keys(name, copy.bottomOnly ? 2 : 1, g_frame, got_thumb, thumb);
    LightLock_Lock(&g_lock);
    GalItem *it = find(name);
    if (it) {
        if (got) {
            it->thumb = thumb;
            thumb = NULL;
        } else
            it->thumbFailed = true;
        g_list.version++;
    }
    LightLock_Unlock(&g_lock);
    free(thumb);
    return true;
}

static void thread_main(void *arg)
{
    (void)arg;
    read_list();
    while (!g_quit) {
        /* deleting and the selected preview go first, between the background items */
        if (!g_hold && (do_delete() || do_preview() || do_next_item()))
            continue;
        LightEvent_Wait(&g_wake);
    }
}

/* ------------------------------------------------------------------ API */

void gal_start(void)
{
    if (g_thread)
        return;
    LightLock_Init(&g_lock);
    LightEvent_Init(&g_wake, RESET_ONESHOT);
    memset(&g_list, 0, sizeof(g_list));
    memset(&g_preview, 0, sizeof(g_preview));
    g_want[0] = g_deleteName[0] = 0;
    g_deleteDone = false;
    g_quit = g_hold = false;
    titles_retry();
    if (R_FAILED(APT_GetProgramID(&g_ownTid)))
        g_ownTid = 0;
    g_frame = malloc(400 * 240 * 2);
    g_work[0] = malloc(GAL_TEX_W * GAL_TEX_H * 2);
    g_work[1] = malloc(GAL_TEX_W * GAL_TEX_H * 2);
    g_preview.top = malloc(GAL_TEX_W * GAL_TEX_H * 2);
    g_preview.bottom = malloc(GAL_TEX_W * GAL_TEX_H * 2);
    if (!g_frame || !g_work[0] || !g_work[1] || !g_preview.top || !g_preview.bottom) {
        gal_stop();
        g_list.loaded = true; /* shows an empty list instead of waiting forever */
        return;
    }
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    g_thread = threadCreate(thread_main, NULL, 16 * 1024, prio + 1, -2, false);
    if (!g_thread)
        read_list(); /* no thread: at least the list, without details */
}

void gal_stop(void)
{
    if (g_thread) {
        g_quit = true;
        LightEvent_Signal(&g_wake);
        threadJoin(g_thread, U64_MAX);
        threadFree(g_thread);
        g_thread = NULL;
    }
    for (int i = 0; i < g_list.count; i++)
        free(g_list.items[i].thumb);
    free(g_list.items);
    g_list.items = NULL;
    g_list.count = 0;
    free(g_frame);
    free(g_work[0]);
    free(g_work[1]);
    free(g_preview.top);
    free(g_preview.bottom);
    g_frame = g_work[0] = g_work[1] = g_preview.top = g_preview.bottom = NULL;
}

void gal_lock(void) { LightLock_Lock(&g_lock); }
void gal_unlock(void) { LightLock_Unlock(&g_lock); }
const GalList *gal_list(void) { return &g_list; }
const GalPreview *gal_preview(void) { return &g_preview; }

void gal_want_preview(const char *name)
{
    LightLock_Lock(&g_lock);
    const bool changed = strcmp(g_want, name) != 0;
    if (changed)
        snprintf(g_want, sizeof(g_want), "%s", name);
    LightLock_Unlock(&g_lock);
    if (changed)
        LightEvent_Signal(&g_wake);
}

void gal_delete(const char *name)
{
    LightLock_Lock(&g_lock);
    snprintf(g_deleteName, sizeof(g_deleteName), "%s", name);
    g_deleteDone = false;
    LightLock_Unlock(&g_lock);
    LightEvent_Signal(&g_wake);
}

bool gal_take_deleted(bool *ok)
{
    LightLock_Lock(&g_lock);
    const bool done = g_deleteDone;
    if (done) {
        *ok = g_deleteOk;
        g_deleteDone = false;
    }
    LightLock_Unlock(&g_lock);
    return done;
}

void gal_hold(bool hold)
{
    g_hold = hold;
    if (!hold)
        LightEvent_Signal(&g_wake);
}

void gal_read_info(GalItem *it) { read_info(it); }
