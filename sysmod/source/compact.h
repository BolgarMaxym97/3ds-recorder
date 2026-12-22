#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* Default: 384 stereo blocks (~1.88 s). Two bottom BGR8 slots
   instead of one cost 152 KiB. Allow that trade only on a measured
   system-core profile, with ~740 ms of audio and the full mirror. */
#define COMPACT_BGR_QUEUE 152u
#define COMPACT_QUEUE 384u
#define COMPACT_REF (320u * 240u * 2u)
static inline bool compact_budget(uint32_t left, uint32_t item, bool audio, uint32_t ring, uint32_t queue)
{
    uint32_t ref = (COMPACT_REF + 4095u) & ~4095u;
    if (left < ring || left - ring < ref) return false;
    return !audio || (item && queue && queue <= ((left - ring - ref) & ~4095u) / item);
}

static inline bool compact_fits(uint32_t left, uint32_t item, bool audio, uint32_t ring)
{
    return compact_budget(left, item, audio, ring, COMPACT_QUEUE);
}

/* Only repay a throttle after the writer actually drains the queue.
   Avoid overreacting to the normal sawtooth of 128 KiB block writes. */
static inline int compact_step(unsigned fill, bool rising, unsigned blocked, unsigned cut)
{
    if (fill > 80) return 48;
    if (fill > 65) return 24;
    if (fill > 45 && rising && blocked >= 16) return 12;
    if (fill < 26 && !blocked && cut >= 24) return -24;
    if (fill < 30) return -12;
    if (fill < 50 && !rising) return -4;
    return 0;
}

/* A C420 frame is independent. XR32 must restart with a key after it.
   Avoid a large new key on a busy card, or for only one quiet frame. */
typedef struct {
    uint32_t calm, quiet, cooldown, switches, bytes, frames, keys, rejected;
    uint32_t waitKey, waitBusy, probes, first, samples;
} Compact;

/* Keep scene evidence separate from the decision to spend a keyframe.
   Resetting calm on every busy sample can prevent the first key even
   when almost nothing changes across a whole fight. */
static inline bool compact_choose(Compact *c, bool tracking, unsigned change,
                                  bool tight, bool busy, bool bgr)
{
    ++c->samples;
    if (c->cooldown) { --c->cooldown; c->quiet = c->calm = 0; return false; }
    if (change >= 25) { c->quiet = c->calm = 0; return false; }
    if (tracking) return !tight;
    if (change > (bgr ? 16u : 10u)) { c->quiet = c->calm = 0; return false; }
    if (change <= 2) { if (c->quiet < 12) ++c->quiet; }
    else c->quiet = 0;
    if (c->calm < 12) ++c->calm;
    if (c->quiet < 3 && c->calm < 5) return false;
    if (tight) { ++c->waitKey; return false; }
    if (busy && c->quiet < 6) { ++c->waitBusy; return false; }
    ++c->probes;
    if (!c->first) c->first = c->samples;
    return true;
}

static inline bool compact_delta(Compact *c, bool tracking, unsigned change, bool tight, bool busy)
{
    return compact_choose(c,tracking,change,tight,busy,false);
}

/* Match the bits retained by the XR32 BGR8 -> RGB565 conversion.
   Sampling only selects a codec. No sampled comparison can skip pixels. */
static inline unsigned compact_sample565(uint32_t *samples, const uint8_t *src,
                                          unsigned stride, bool first)
{
    unsigned n = 0, changed = 0;
    for (unsigned x = 0; x < 320; x += 4) {
        const uint8_t *col = src + (size_t)x * stride;
        for (unsigned y = 3; y < 240; y += 8) {
            const uint8_t *p = col + 3*y;
            const uint32_t v = (p[0] >> 3) | ((p[1] & 252u) << 3) | ((p[2] & 248u) << 8);
            changed += samples[n] != v;
            samples[n++] = v;
        }
    }
    return first ? 100u : changed * 100u / n;
}

static inline bool compact_bgr(Compact *c, bool tracking, unsigned change, bool tight, bool busy)
{
    return compact_choose(c,tracking,change,tight,busy,true);
}

/* The exact room check in EncodeSlot is mandatory even for tiny predicted
   deltas. At 46% fill a 768 KiB ring still has room for a worst-case
   bottom key, the audio reserve and another full C420 primary frame. */
static inline bool compact_key_blocked(const Compact *c, uint32_t fill, uint32_t size)
{
    return fill > (c->quiet >= 2 || c->calm >= 5 ? size / 100u * 46u : size / 3u);
}

static inline void compact_result(Compact *c, unsigned bytes, bool key)
{
    c->keys += key;
    c->frames++;
    c->bytes += bytes;
    /* A bad sample estimate must not double bandwidth on every frame. */
    if (!key && bytes >= 76800u) {
        c->cooldown = 30;
        c->calm = 0;
        c->rejected++;
    }
}

/* Reserve the primary display when the writer has not made progress
   through two or more refreshes. The existing pacer still limits both. */
static inline unsigned compact_cap(unsigned fill, unsigned blockedMs)
{
    if (fill >= 68 || (fill >= 52 && blockedMs >= 60)) return 64;
    if (fill >= 55 || (fill >= 40 && blockedMs >= 48)) return 128;
    if (fill >= 32 && blockedMs >= 36) return 192;
    return 256;
}
/* A drained block and three small deltas allow a faster return to the
   requested rate. Never raise the limit above the current safety cap. */
static inline unsigned compact_restore(unsigned current, unsigned cap, unsigned fill,
                                        unsigned blocked, unsigned light, unsigned waiting)
{
    if (cap <= current) return cap;
    if (fill >= 35 && (fill >= 48 || blocked)) return current;
    unsigned step = light >= 3 && !waiting && !blocked && fill < 32 ? 96 : 32;
    return current + step < cap ? current + step : cap;
}

static inline bool compact_settled(uint64_t elapsed, unsigned swaps, bool quiet, bool launch)
{
    return !quiet && !launch && elapsed >= 30000 && swaps >= 2;
}
static inline uint32_t stream_end(uint32_t stop, uint32_t video0, uint32_t video1, uint32_t other)
{
    uint32_t end = video0 > video1 ? video0 : video1;
    if (other > end) end = other;
    return stop > end ? stop : end;
}
