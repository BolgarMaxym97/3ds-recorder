/*
 * Gallery data: the recordings on the SD card, their details and preview frames. A background
 * thread does all SD work (listing, reading each file's header and R3DE end record, decoding the
 * first keyframes, deleting); the UI reads the results under gal_lock().
 */
#ifndef GALLERY_H
#define GALLERY_H

#include <3ds.h>
#include <stdbool.h>

#define GAL_THUMB_W 64   /* list thumbnails: a 64 x 32 RGB565 texture, 50 x 30 of it drawn */
#define GAL_THUMB_H 32
#define GAL_THUMB_DRAWN_W 50
#define GAL_THUMB_DRAWN_H 30
#define GAL_LAST_W 128   /* the panel's last recording: 128 x 64, 100 x 60 of it drawn */
#define GAL_LAST_H 64
#define GAL_TEX_W 512    /* full frames: 512 x 256 RGB565 textures (400 or 320 x 240 used) */
#define GAL_TEX_H 256

#define GAL_GAMES 8

/* what an item is (2.1): a recording (or a clip), a screenshot of ours, Rosalina's */
enum { GAL_REC, GAL_SHOT, GAL_LUMA, GAL_LUMA_OLD };

typedef struct {
    char name[32];        /* yyyymmdd_hhmmss.r3d; a screenshot: yyyymmdd_hhmmss.bmp, Rosalina's its stem (shots_core.h) */
    char stamp[16];       /* yyyymmdd_hhmmss: the list's order and days */
    u8 kind;              /* GAL_* */
    u8 parts;             /* a screenshot's screens: bit 0 top, bit 1 bottom (Rosalina's: its files; ours: once read) */
    u64 bytes;
    /* filled in by the thread; read only when `info` is set */
    bool info;
    bool ended;           /* has its R3DE end record: closed properly */
    bool readable;        /* header valid */
    bool audio, both, bottomOnly;
    bool clip;            /* a replay clip (the last seconds), not a recording the user started and stopped */
    bool ring;            /* still the recorder's ring file (.rpl): prepare.c has yet to copy it (set with the list) */
    bool inputs;          /* the buttons pressed were kept (R3D_FILE_INPUT) */
    u8 fps;
    u32 durationMs;       /* from R3DE, or estimated from the file's last records */
    u32 dropped;
    u64 games[GAL_GAMES]; /* the programs it went through, the one that ran longest first (titles.h names them) */
    u8 gameCount;
    /* list thumbnail, GPU tiled RGB565 (GAL_THUMB_W x GAL_THUMB_H); NULL until decoded */
    u16 *thumb;
    bool thumbFailed;
} GalItem;

typedef struct {
    bool loaded;          /* the directory has been read */
    int count;
    GalItem *items;       /* newest first */
    u64 bytes;
    u32 version;          /* bumps on each change, so the UI knows to re-read */
} GalList;

/* The selected recording's first frames, GPU tiled (GAL_TEX_W x GAL_TEX_H each). */
typedef struct {
    char name[32];        /* which recording; empty: none yet */
    bool ok;              /* decoded; false: could not be read */
    bool hasTop, hasBottom;   /* that screen was decoded this time (else its buffer is an older one's) */
    u16 *top, *bottom;
    u32 version;
} GalPreview;

void gal_start(void);     /* starts the thread, which reads the list */
void gal_stop(void);
void gal_lock(void);
void gal_unlock(void);
const GalList *gal_list(void);          /* under gal_lock() */
const GalPreview *gal_preview(void);    /* under gal_lock() */
void gal_want_preview(const char *name);
/* Deletes a recording (asynchronous); gal_take_deleted() then reports how it went. */
void gal_delete(const char *name);
bool gal_take_deleted(bool *ok);
/* The panel's last recording, any thread (it reads the SD card): its first top frame shrunk to
   100 x 60 in a tiled GAL_LAST_W x GAL_LAST_H texture. */
bool gal_last_thumb(const char *name, u16 *thumb);
static inline bool gal_is_shot(const GalItem *it) { return it->kind != GAL_REC; }
/* a screenshot's file for one screen (Rosalina's: one a screen; ours: the same file); false: none */
bool gal_shot_path(const GalItem *it, int screen, char *path, size_t cap);
/* Fills in it->readable ... dropped from the file named it->name (it->bytes set); any thread. */
void gal_read_info(GalItem *it);
/* Holds the thread's SD work (while the player reads the card). */
void gal_hold(bool hold);

#endif
