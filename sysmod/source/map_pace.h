#pragma once
#include <stdint.h>
#include <stdbool.h>

/* 2.1.12 spent 2.89 s packing 23 MiB in 80 s. Retain opt-in
   comparisons and decoding support for existing recordings. */
#ifndef REC_MAP_PATCH
#define REC_MAP_PATCH 0
#endif

typedef struct {
    uint32_t reasons[6], activity[4], runs, sparse, columns, full, us[2], n[2];
    bool disabled, candidate;
} SparseTrial;

static inline unsigned sparse_mode(const SparseTrial *s)
{
    return (s->n[0] >= 24 && s->n[1] >= 24) || (s->runs & 1u);
}
static inline void sparse_measure(SparseTrial *s, unsigned mode, unsigned bytes, unsigned equal, unsigned us)
{
    ++s->runs;
    s->sparse += mode;
    s->columns += equal;
    s->full += equal == 320;
    /* Only compare actual identical frames, never keys, changed scenes
       or a long preemption. Fall back on this recording if slower. */
    if (bytes == 4 && us && us < 33000 && s->n[mode] < 24) {
        s->us[mode] += us;
        ++s->n[mode];
        if (s->n[0] == 24 && s->n[1] == 24)
            s->disabled = s->us[1] > s->us[0];
    }
}

typedef struct {
    uint32_t late, baseline, low, good, guarded, forecast, shifted;
    uint32_t cadence, quiet, pressure, transitions, firstGuard, recovered;
    bool protect;
} MapPace;

/* Count actual swaps independent of the number of frames we keep.
   Discard loading stops and windows with missed polls. Two slow seconds
   engage protection. Require two healthy seconds before releasing it. */
static inline void play_speed(MapPace *s, unsigned sec, unsigned hz, bool smash, unsigned late)
{
    bool was = s->protect;
    bool valid = smash ? s->baseline >= 57 && s->baseline <= 61 : s->baseline >= 29 && s->baseline <= 31;
    if (!valid || hz < (smash ? 30u : 20u) || hz > (smash ? 62u : 32u) || late > 5) {
        s->low = s->good = 0;
        s->protect = false;
    } else if (hz < (smash ? 55u : 28u)) {
        s->good = 0;
        if (++s->low >= 2) s->protect = true;
    } else {
        s->low = 0;
        if (hz < (smash ? 57u : 29u)) s->good = 0;
        else if (++s->good >= 2) s->protect = false;
    }
    if (was != s->protect) ++s->transitions;
    if (s->protect && !s->firstGuard) s->firstGuard = sec;
    s->guarded += s->protect;
}

/* Use the most recent successful DMA submission, not the previous
   opportunity. No accumulated credit, no second fractional throttle.
   Accept jitter around 2, 3 or 4 source periods of 33.43 ms. */
static inline bool play_take(MapPace *s, uint64_t gap, unsigned fill, unsigned cap,
                             unsigned cut, unsigned repeats, bool smash)
{
    if (fill >= 80 || ((cap < 96 || fill >= 68 || cut >= 240) && gap < 124000)) {
        ++s->pressure;
        return false;
    }
    if (gap < 57000) { ++s->cadence; return false; }
    if (gap < 90000) {
        if (fill >= 55 || cap < 128 || cut >= 144) { ++s->pressure; return false; }
        if (!smash && repeats >= 20) { ++s->quiet; return false; }
        if (!smash && s->protect) { ++s->cadence; return false; }
    }
    if (gap >= 90000) ++s->recovered;
    return true;
}

/* Reserve room for a primary frame, a possible second frame and audio.
   Never weaken the existing emergency cut. A write that has only just
   begun is normal, not an SD stall. */
static inline unsigned map_cap(unsigned cap, unsigned fillKB, unsigned blocked,
                               unsigned bottom, bool protect)
{
    if (bottom < 32768) return cap;
    unsigned limit = protect ? 176 : 256;
    unsigned predicted = fillKB + 94 + (bottom+1023)/1024 + 128;
    if (predicted >= 736 || (predicted >= 632 && blocked >= 30)) limit = 128;
    else if (predicted >= 570 && blocked >= 20 && limit > 192) limit = 192;
    return cap < limit ? cap : limit;
}

static inline unsigned map_shift(unsigned cut, unsigned fill, unsigned cap)
{
    if (fill >= 52 || cut >= 144 || cap < 192) return 0;
    unsigned move = cut/3u;
    return move > 16 ? 16 : move;
}
