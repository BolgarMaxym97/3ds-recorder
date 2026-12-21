#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* A poll interval includes the requested sleep. Long scheduler or work
   stalls still count, even when a planned sleep precedes them. */
static inline bool poll_overrun(uint32_t elapsed, uint32_t requested)
{
    return elapsed >= 50000 || (elapsed >= 12000 && elapsed - 12000 >= requested);
}

/* Keep two independent full C420 keys, the entire audio queue and
   the existing mirrored ring. All plugin allocations are page aligned. */
static inline bool replay_two_top(uint32_t heap, uint32_t top, uint32_t bottom,
                                  uint32_t ring, uint32_t audio)
{
    uint64_t keys = 96u * 1024 + 76u * 1024;
    return (uint64_t)top + bottom + keys + ring + ((audio + 4095ull) & ~4095ull) <= heap;
}

/* An identical C420 key needs no new record before the refresh deadline.
   Never suppress changed pixels, an initial key or a mode change. */
static inline bool replay_repeat(const void *key, const void *encoded, uint32_t bytes,
                                 uint32_t age, bool sameMode)
{
    return sameMode && age && age < 220000 && bytes == 76800 && key && encoded &&
           !memcmp(key, encoded, bytes);
}

/* Capture thread only. A stall matters when a block is outstanding.
   Retain room for a primary C420, pending DMAs and the full audio reserve.
   Shed secondary work first and let a drained queue recover promptly. */
typedef struct {
    uint64_t until, homeUntil;
    uint32_t overruns, slowed, homeSkips, saved, busy, emergency;
} Guard216;

static inline void card_stall(Guard216 *g, uint64_t now, unsigned blocked, unsigned kb)
{
    if (kb >= 128 && blocked >= 55) {
        if (now >= g->until) ++g->busy;
        g->until = now + 320000;
    }
}
static inline bool card_defer(Guard216 *g, uint64_t now, uint64_t gap, unsigned kb,
                              unsigned top, unsigned bottom, bool active)
{
    if (!gap || now >= g->until) return false;
    unsigned peak = kb + top * 94u + bottom * 76u;
    if (peak >= 464 || (gap < 125000 && peak >= 256) || (!active && gap < 90000)) {
        ++g->slowed;
        return true;
    }
    return false;
}

/* Compare three seconds with three seconds. A primary near its
   ceiling cannot show a large total-frame gain with a capped map. */
static inline bool metro_gain(unsigned frames, unsigned other, unsigned gaps,
                              unsigned otherGaps)
{
    return frames >= 84 && frames >= other && gaps + 3 <= otherGaps;
}

/* On a fast New 3DS recording, shed only proved repeats on a quiet
   secondary under sustained pressure. Never touch an explicit rate. */
static inline unsigned quiet_cap(unsigned rate, unsigned streak, unsigned repeats,
                                 bool recentInput)
{
    return !recentInput && rate > 160 && streak >= 3 && repeats >= 12 ? 160 : rate;
}
