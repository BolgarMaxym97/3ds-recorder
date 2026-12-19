#pragma once
#include <stdbool.h>
#include <stdint.h>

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
typedef struct { uint32_t calm, quiet, cooldown, switches, bytes, frames, keys, rejected; } Compact;
static inline bool compact_delta(Compact *c, bool tracking, unsigned change, bool tight, bool busy)
{
    if (c->cooldown) { c->cooldown--; return false; }
    if (change >= 25 || tight) {
        c->calm = 0;
        return false;
    }
    if (tracking) return true;
    if (busy || change > 10) { c->calm = 0; return false; }
    if (c->calm < 5) c->calm++;
    return c->calm >= 5;
}

/* Some BGR8 menus alternate motion with long static displays. Allow
   an earlier key after three clean samples. Always encode the full
   pixels: the sample is only a codec hint, never a repeat decision. */
static inline bool compact_bgr(Compact *c, bool tracking, unsigned change, bool tight, bool busy)
{
    if (tracking || change || tight || busy || c->cooldown) c->quiet = 0;
    else if (c->quiet < 3) ++c->quiet;
    if (c->quiet == 3) c->calm = 4;
    return compact_delta(c, tracking, change, tight, busy);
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
