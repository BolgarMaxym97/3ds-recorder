/* See clip.h. */
#include "clip.h"

#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#define MAX_RECORD (512u * 1024u)   /* the largest record is a raw or XR32 top-screen frame, ~200 KB */
#define SCAN_US    15000000u   /* a screen with no key frame this far into the clip is not waited for */
#define SCAN_BUF   4096u   /* record headers only: the frames between them are not read (28 MB of them in 15 s once) */

int clip_known(const R3dRecHeader *h)
{
    const uint32_t m = h->magic;
    /* the buttons (R3DI) and a newer record type are kept as they are (len a multiple of 16) */
    if (m != R3D_MAGIC_PAD && m != R3D_MAGIC_DSPMEM && m != R3D_MAGIC_AUDIO && !clip_is_video(m) &&
        (m == R3D_MAGIC_END || !r3d_skippable(m, h->len)))
        return 0;
    return h->len <= MAX_RECORD && !(clip_is_video(m) && (h->screen & 0x3Fu) > 1u);
}

uint32_t clip_read_fd(void *ctx, uint64_t off, void *buf, uint32_t n)
{
    const int fd = *(const int *)ctx;
    uint32_t done = 0;
    if (lseek(fd, (off_t)off, SEEK_SET) < 0)
        return 0;
    while (done < n) {
        const ssize_t got = read(fd, (uint8_t *)buf + done, n - done);
        if (got <= 0)
            break;
        done += (uint32_t)got;
    }
    return done;
}

/* `n` bytes of the stream at `at`, through the ring. */
static uint32_t ring_read(const R3dClip *c, uint64_t at, void *buf, uint32_t n)
{
    uint32_t done = 0;
    while (done < n) {
        const uint64_t in = (at + done) % c->in.ringBytes, left = c->in.ringBytes - in;
        const uint32_t want = left < n - done ? (uint32_t)left : n - done;
        const uint32_t got = c->read(c->ctx, c->in.dataOff + in, (uint8_t *)buf + done, want);
        done += got < want ? got : want;
        if (got != want)
            break;
    }
    return done;
}

/* The clip's first seconds: each screen's key frames up to the point where every screen has had
   one. Time 0 is the last one found (the later screen's first), and the other screen starts at its
   last key frame before it. A screen still without one is not waited for: the clip then starts at
   the other's first key frame. */
static int find_start(R3dClip *c)
{
    const R3dRingInfo *in = &c->in;
    const int want[2] = {in->file.mode != R3D_MODE_FULL_BOTTOM, in->file.mode != R3D_MODE_FULL_TOP};
    uint64_t firstAt[2] = {0, 0};
    uint32_t keyUs[2] = {0, 0}, firstUs[2] = {0, 0};   /* counted from in->startUs */
    uint8_t *buf = malloc(SCAN_BUF);
    if (!buf)
        return CLIP_IO;
    uint64_t pos = 0;
    uint32_t len = 0;
    int all = 0;
    for (uint64_t at = in->start; !all && at + sizeof(R3dRecHeader) <= in->end;) {
        if (at < pos || at + sizeof(R3dRecHeader) > pos + len) {
            const uint32_t n = in->end - at < SCAN_BUF ? (uint32_t)(in->end - at) : SCAN_BUF;
            if (ring_read(c, at, buf, n) != n) {
                free(buf);
                return CLIP_IO;
            }
            pos = at;
            len = n;
        }
        R3dRecHeader h;
        memcpy(&h, buf + (at - pos), sizeof(h));
        if (!clip_known(&h) || at + sizeof(h) + clip_stored(&h) > in->end)
            break;
        if (clip_is_video(h.magic)) {
            const uint32_t sc = h.screen & 0x3Fu, rel = h.timeUs - in->startUs;
            if (rel > SCAN_US && rel < 0x80000000u && (c->have[0] || c->have[1]))
                break;
            if ((h.screen & R3D_SCREEN_KEY) || h.magic == R3D_MAGIC_FRAME) {
                const uint32_t us = rel < 0x80000000u ? rel : 0u;
                if (!c->have[sc]) {
                    firstAt[sc] = at;
                    firstUs[sc] = us;
                }
                c->have[sc] = 1;
                c->keyAt[sc] = at;
                keyUs[sc] = us;
                all = (c->have[0] || !want[0]) && (c->have[1] || !want[1]);
            }
        }
        at += sizeof(h) + clip_stored(&h);
    }
    free(buf);
    if (!c->have[0] && !c->have[1])
        return CLIP_BAD;
    uint32_t zero;
    if (all && c->have[0] && c->have[1])
        zero = keyUs[0] > keyUs[1] ? keyUs[0] : keyUs[1];
    else {
        const int sc = c->have[0] ? 0 : 1;
        c->keyAt[sc] = firstAt[sc];
        zero = firstUs[sc];
    }
    c->base = in->startUs + zero;
    c->from = c->have[0] && (!c->have[1] || c->keyAt[0] < c->keyAt[1]) ? c->keyAt[0] : c->keyAt[1];
    c->fh = in->file;
    c->fh.startTimeMs += zero / 1000u;
    c->fh.flags |= R3D_FILE_CLIP;
    return CLIP_OK;
}

int clip_open(R3dClip *c, ClipReadAt read, void *ctx, uint64_t fileSize)
{
    memset(c, 0, sizeof(*c));
    c->read = read;
    c->ctx = ctx;
    R3dRingInfo in;
    const uint32_t got = read(ctx, 0, &in, sizeof(in));
    if (got < sizeof(R3dFileHeader))
        return CLIP_BAD;
    if (in.magic != R3D_MAGIC_RING) {
        memcpy(&c->fh, &in, sizeof(c->fh));
        c->size = fileSize;
        if (c->fh.magic != R3D_MAGIC_FILE)
            return CLIP_BAD;
        struct {
            R3dRecHeader h;
            R3dEndInfo e;
        } end;   /* a closed recording's last record (r3d_format.h) */
        if (fileSize >= sizeof(R3dFileHeader) + sizeof(end) &&
            read(ctx, fileSize - sizeof(end), &end, sizeof(end)) == sizeof(end) && end.h.magic == R3D_MAGIC_END &&
            end.h.len == sizeof(R3dEndInfo))
            c->endUs = end.h.timeUs;
        return CLIP_OK;
    }
    if (got != sizeof(in) || in.version != R3D_RING_VERSION || in.file.magic != R3D_MAGIC_FILE || in.dataOff < sizeof(in) ||
        !in.ringBytes || in.ringBytes > 0xFFFFFFFFu - in.dataOff || in.start >= in.end || in.end - in.start > in.ringBytes)
        return CLIP_BAD;
    c->ring = 1;
    c->in = in;
    const int rc = find_start(c);
    if (rc != CLIP_OK)
        return rc;
    /* the clip's length: up to when it was saved (a still picture stays to the end) */
    const int32_t endT = (int32_t)(in.endUs - c->base);
    c->end.h.magic = R3D_MAGIC_END;
    c->end.h.len = sizeof(R3dEndInfo);
    c->end.h.timeUs = endT > 0 ? (uint32_t)endT : 0u;
    c->endUs = c->end.h.timeUs;
    c->size = sizeof(R3dFileHeader) + (in.end - c->from) + sizeof(c->end);
    return CLIP_OK;
}

uint32_t clip_read(const R3dClip *c, uint64_t off, void *buf, uint32_t n)
{
    if (!c->ring)
        return c->read(c->ctx, off, buf, n);
    const uint64_t body = sizeof(R3dFileHeader), tail = c->size - sizeof(c->end);
    uint8_t *o = buf;
    uint32_t done = 0;
    while (done < n && off < c->size) {
        const uint64_t end = off < body ? body : off < tail ? tail : c->size;
        const uint32_t want = end - off < n - done ? (uint32_t)(end - off) : n - done;
        uint32_t got = want;
        if (off < body)
            memcpy(o + done, (const uint8_t *)&c->fh + off, want);
        else if (off < tail)
            got = ring_read(c, c->from + (off - body), o + done, want);
        else
            memcpy(o + done, (const uint8_t *)&c->end + (off - tail), want);
        done += got;
        off += got;
        if (got != want)
            break;
    }
    return done;
}

void clip_rec(const R3dClip *c, uint64_t off, R3dRecHeader *h)
{
    if (!c->ring || h->magic == R3D_MAGIC_END)
        return;
    if (h->magic == R3D_MAGIC_PAD || h->magic == R3D_MAGIC_DSPMEM) {
        h->timeUs = 0;
        return;
    }
    const int32_t t = (int32_t)(h->timeUs - c->base);
    int keep;
    if (clip_is_video(h->magic)) {
        const uint32_t sc = h->screen & 0x3Fu;
        keep = sc > 1u || !c->have[sc] || c->from + (off - sizeof(R3dFileHeader)) >= c->keyAt[sc];
    } else
        keep = t >= 0;   /* sound (and buttons) from before the clip's start */
    if (!keep) {
        h->len = clip_stored(h);
        h->magic = R3D_MAGIC_PAD;
        h->timeUs = 0;
    } else
        h->timeUs = t < 0 ? 0u : (uint32_t)t;
}
