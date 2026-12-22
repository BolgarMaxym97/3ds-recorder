#ifndef CLIP_H
#define CLIP_H
/*
 * A recording to read, whichever way the card has it: a .r3d as it is, or a replay clip (.rpl, the
 * recorder's ring file: r3d_format.h R3dRingInfo) as the .r3d r3d_unwrap would make of it, without
 * making it. Portable C99; the gallery, the player and the MP4 preparation read through it.
 *
 * A clip is seen as: a file header, the stream from the clip's first record on, an end record. The
 * records are the recorder's own, so each header read goes through clip_rec: it counts the time
 * from the clip's start and turns what r3d_unwrap leaves out into padding of the same length, which
 * every reader steps over. (Left to the reader: frames of a screen that got no key frame in the
 * clip's first seconds, up to its first one.) The end record has no frame counts.
 */
#include <stdint.h>

#include "r3d_format.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `n` bytes of the file at `off`; returns the bytes read (fewer at the file's end, or on an error). */
typedef uint32_t (*ClipReadAt)(void *ctx, uint64_t off, void *buf, uint32_t n);

typedef struct {
    R3dFileHeader fh;      /* the recording's header (a clip's: startTimeMs its start, R3D_FILE_CLIP) */
    uint64_t size;         /* bytes to read through clip_read */
    int ring;              /* a replay clip */
    uint32_t endUs;        /* the end record's time (the recording's length); 0: none, not closed
                              (r3d_time_damaged) */
    /* the rest: a clip's */
    R3dRingInfo in;
    uint64_t from;         /* stream offset of its first record */
    uint64_t keyAt[2];     /* a screen's frames before this are left out */
    int have[2];           /* the screen has a key frame in the clip's first seconds */
    uint32_t base;         /* recorder time of the clip's time 0 */
    struct {
        R3dRecHeader h;
        R3dEndInfo e;
    } end;
    ClipReadAt read;
    void *ctx;
} R3dClip;

enum { CLIP_OK = 0, CLIP_BAD = -1 /* no recording, or a clip with no frame to keep */, CLIP_IO = -2 };

/* A ClipReadAt over a file descriptor (ctx: int *): whole requests to the card, no stdio buffer between. */
uint32_t clip_read_fd(void *ctx, uint64_t off, void *buf, uint32_t n);

/* `fileSize`: the file's size. Reads the header; of a clip also its first records. */
int clip_open(R3dClip *c, ClipReadAt read, void *ctx, uint64_t fileSize);

/* Bytes [off, off + n) of the recording; returns the bytes read. Safe from several threads when
   `read` is. */
uint32_t clip_read(const R3dClip *c, uint64_t off, void *buf, uint32_t n);

/* The header of the record at `off`, as read: put right for the reader (a .r3d's: as it is). */
void clip_rec(const R3dClip *c, uint64_t off, R3dRecHeader *h);

/* The record's bytes after its header. */
static inline int clip_is_video(uint32_t m)
{
    return m == R3D_MAGIC_FRAME || m == R3D_MAGIC_XFRAME || m == R3D_MAGIC_YFRAME || m == R3D_MAGIC_HFRAME ||
           m == R3D_MAGIC_DFRAME || m == R3D_MAGIC_QFRAME || m == R3D_MAGIC_CFRAME;
}
static inline uint32_t clip_stored(const R3dRecHeader *h)
{
    return clip_is_video(h->magic) && h->magic != R3D_MAGIC_FRAME ? (h->len + 15u) & ~15u : h->len;
}
/* The header starts a record a clip may hold. */
int clip_known(const R3dRecHeader *h);

#ifdef __cplusplus
}
#endif
#endif
