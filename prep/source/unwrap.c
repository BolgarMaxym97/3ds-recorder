/* See unwrap.h. */
#include "unwrap.h"

#include "clip.h"
#include "r3d_format.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

/* 1 MB at a time each way: reading and writing take turns on one card (clips took 1.6-2 MB/s with
   256 KB pieces on an Old 3DS, 2026-11-14) */
#define READ_BUF   (1024u * 1024u)
#define WRITE_BUF  (1024u * 1024u)
#define MAX_RECORD (512u * 1024u)
#define REPORT     (1024u * 1024u)
#ifndef UNWRAP_POINT_BYTES
#define UNWRAP_POINT_BYTES (32u * 1024u * 1024u)   /* a resume point each time this much more is written */
#endif

/* ---- resume points: "<dst>.pos", two slots, the newer valid one counts */

#define POINT_MAGIC 0x31505552u   /* "RUP1" */
typedef struct {
    uint32_t magic, seq;
    R3dRingInfo in;        /* the clip it belongs to */
    uint64_t at;           /* stream offset of the record to copy next */
    uint64_t written;      /* bytes of dst that hold what comes before it */
    uint32_t frames[2], lastUs;
    int32_t have[2];
    uint32_t sum;          /* of everything above: last */
} Point;

static uint32_t point_sum(const Point *p)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < offsetof(Point, sum); i++)
        h = (h ^ ((const uint8_t *)p)[i]) * 16777619u;
    return h;
}

static void point_path(char *out, size_t n, const char *dst) { snprintf(out, n, "%s.pos", dst); }

void r3d_unwrap_forget(const char *dst)
{
    char path[320];
    point_path(path, sizeof(path), dst);
    remove(path);
    remove(dst);
}

static int point_load(const char *dst, const R3dRingInfo *in, Point *best)
{
    char path[320];
    point_path(path, sizeof(path), dst);
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    Point p;
    int found = 0;
    while (fread(&p, 1, sizeof(p), f) == sizeof(p))
        if (p.magic == POINT_MAGIC && p.sum == point_sum(&p) && memcmp(&p.in, in, sizeof(*in)) == 0 &&
            (!found || p.seq > best->seq)) {
            *best = p;
            found = 1;
        }
    fclose(f);
    return found;
}

/* dst's bytes first, all the way to the card, then the point that counts on them. */
static void point_save(const char *dst, FILE *out, Point *p)
{
    if (fflush(out) || fsync(fileno(out)))
        return;
    char path[320];
    point_path(path, sizeof(path), dst);
    FILE *f = fopen(path, "r+b");
    if (!f)
        f = fopen(path, "w+b");
    if (!f)
        return;   /* no point: a stop costs more, nothing else */
    p->magic = POINT_MAGIC;
    p->seq++;
    p->sum = point_sum(p);
    if (fseek(f, (long)((p->seq & 1u) * sizeof(*p)), SEEK_SET) == 0)
        fwrite(p, 1, sizeof(*p), f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

/* ---- */

typedef struct {
    FILE *f;        /* (read through its descriptor only) */
    int fd;
    R3dClip c;
    uint8_t *buf;
    uint64_t pos;   /* stream offset of buf[0] */
    uint32_t len;
} Src;

/* `n` bytes of the stream at `at` (inside [start, end)). */
static int src_read(Src *s, uint64_t at, void *out, uint32_t n)
{
    uint8_t *o = out;
    while (n) {
        if (at < s->pos || at >= s->pos + s->len) {
            const uint64_t left = s->c.in.end - at;
            const uint32_t chunk = left < READ_BUF ? (uint32_t)left : READ_BUF;
            if (!chunk || clip_read(&s->c, sizeof(R3dFileHeader) + (at - s->c.from), s->buf, chunk) != chunk)
                return -1;
            s->pos = at;
            s->len = chunk;
        }
        const uint32_t have = (uint32_t)(s->pos + s->len - at), take = n < have ? n : have;
        memcpy(o, s->buf + (at - s->pos), take);
        o += take;
        at += take;
        n -= take;
    }
    return 0;
}

/* The record at `at`: its header and the bytes it takes after the header. 0: a record of the
   stream; 1: the stream ends here (its end, or bytes that are no record); -1: read error. */
static int record_at(Src *s, uint64_t at, R3dRecHeader *h, uint32_t *stored)
{
    if (at + sizeof(*h) > s->c.in.end)
        return 1;
    if (src_read(s, at, h, sizeof(*h)))
        return -1;
    if (!clip_known(h))
        return 1;
    *stored = clip_stored(h);
    return at + sizeof(*h) + *stored > s->c.in.end ? 1 : 0;
}

static int finish(Src *s, FILE *out, uint8_t *copy, const char *dst, int rc)
{
    if (out && fclose(out) && rc == UNWRAP_OK)
        rc = UNWRAP_IO;
    if (s->f)
        fclose(s->f);
    free(s->buf);
    free(copy);
    if (rc == UNWRAP_OK) {   /* the point only: dst is the recording */
        char path[320];
        point_path(path, sizeof(path), dst);
        remove(path);
    } else if (rc != UNWRAP_STOPPED)
        r3d_unwrap_forget(dst);
    return rc;
}

int r3d_unwrap(const char *src, const char *dst, UnwrapProgress progress, void *ctx)
{
    Src s;
    memset(&s, 0, sizeof(s));
    s.f = fopen(src, "rb");
    if (!s.f)
        return UNWRAP_IO;
    s.fd = fileno(s.f);
    const int opened = clip_open(&s.c, clip_read_fd, &s.fd, 0);
    if (opened != CLIP_OK || !s.c.ring)
        return finish(&s, NULL, NULL, dst, opened == CLIP_IO ? UNWRAP_IO : UNWRAP_BAD);
    const R3dRingInfo *in = &s.c.in;
    s.buf = malloc(READ_BUF);
    uint8_t *copy = malloc(MAX_RECORD);
    if (!s.buf || !copy)
        return finish(&s, NULL, copy, dst, UNWRAP_IO);

    /* from the last resume point when there is one and dst holds what it counts on; what dst has
       beyond it is the same bytes again */
    Point p;
    memset(&p, 0, sizeof(p));
    FILE *out = NULL;
    if (point_load(dst, in, &p) && (out = fopen(dst, "r+b")) != NULL &&
        (fseeko(out, 0, SEEK_END) || (uint64_t)ftello(out) < p.written || fseeko(out, (off_t)p.written, SEEK_SET))) {
        fclose(out);
        out = NULL;
    }
    if (out)
        setvbuf(out, NULL, _IOFBF, WRITE_BUF);
    else {
        memset(&p, 0, sizeof(p));
        p.in = *in;
        p.at = s.c.from;
        p.written = sizeof(R3dFileHeader);
        p.have[0] = s.c.have[0];
        p.have[1] = s.c.have[1];
        out = fopen(dst, "wb");
        if (!out)
            return finish(&s, NULL, copy, dst, UNWRAP_IO);
        setvbuf(out, NULL, _IOFBF, WRITE_BUF);
        if (fwrite(&s.c.fh, 1, sizeof(s.c.fh), out) != sizeof(s.c.fh))
            return finish(&s, out, copy, dst, UNWRAP_IO);
    }

    const uint64_t total = in->end - s.c.from;
    uint64_t reported = p.at - s.c.from, saved = p.written;
    for (;;) {
        R3dRecHeader h;
        uint32_t stored = 0;
        const int r = record_at(&s, p.at, &h, &stored);
        if (r < 0)
            return finish(&s, out, copy, dst, UNWRAP_IO);
        if (r)
            break;
        if (progress && p.at - s.c.from >= reported + REPORT) {
            reported = p.at - s.c.from;
            if (progress(ctx, reported, total)) {
                point_save(dst, out, &p);
                return finish(&s, out, copy, dst, UNWRAP_STOPPED);
            }
        }
        if (p.written - saved >= UNWRAP_POINT_BYTES) {
            point_save(dst, out, &p);
            saved = p.written;
        }
        const uint64_t recAt = p.at;
        p.at += sizeof(h) + stored;
        clip_rec(&s.c, sizeof(R3dFileHeader) + (recAt - s.c.from), &h);
        if (h.magic == R3D_MAGIC_PAD || h.magic == R3D_MAGIC_DSPMEM)
            continue;
        if (clip_is_video(h.magic)) {
            const uint32_t sc = h.screen & 0x3Fu;
            if (!p.have[sc]) {   /* a screen whose first key frame comes late in the clip */
                if (!(h.screen & R3D_SCREEN_KEY) && h.magic != R3D_MAGIC_FRAME)
                    continue;
                p.have[sc] = 1;
            }
            p.frames[sc]++;
        }
        if (r3d_time_damaged(h.timeUs, p.lastUs, s.c.endUs))
            h.timeUs = p.lastUs;   /* the copy gets a time that can be (r3d_format.h) */
        if (h.timeUs > p.lastUs)
            p.lastUs = h.timeUs;
        if (src_read(&s, recAt + sizeof(h), copy, stored))
            return finish(&s, out, copy, dst, UNWRAP_IO);
        if (fwrite(&h, 1, sizeof(h), out) != sizeof(h) || fwrite(copy, 1, stored, out) != stored)
            return finish(&s, out, copy, dst, UNWRAP_IO);
        p.written += sizeof(h) + stored;
    }
    if (!p.frames[0] && !p.frames[1])
        return finish(&s, out, copy, dst, UNWRAP_BAD);
    struct {
        R3dRecHeader h;
        R3dEndInfo e;
    } end;
    memcpy(&end, &s.c.end, sizeof(end));
    if (p.lastUs > end.h.timeUs)
        end.h.timeUs = p.lastUs;
    end.e.framesTop = p.frames[0];
    end.e.framesBottom = p.frames[1];
    if (fwrite(&end, 1, sizeof(end), out) != sizeof(end) || fflush(out))
        return finish(&s, out, copy, dst, UNWRAP_IO);
    if (progress)
        progress(ctx, total, total);
    return finish(&s, out, copy, dst, UNWRAP_OK);
}
