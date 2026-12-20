#pragma once
#include <stdint.h>
#include <stdbool.h>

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
    uint32_t at, swaps, baseline, low, good, guarded, forecast, shifted;
    bool protect;
} MapPace;

/* Use whole seconds. A loading stop cannot establish a new target.
   Require two low intervals with real recorder pressure, and release
   after two healthy intervals or immediately on a scene break. */
static inline void map_speed(MapPace *s, uint32_t ms, uint32_t swaps, bool pressure)
{
    uint32_t span = ms - s->at;
    if (span < 1000) return;
    uint32_t delta = swaps - s->swaps;
    s->at = ms; s->swaps = swaps;
    if (span > 1150 || delta < 20 || s->baseline != 30) {
        s->low = s->good = 0; s->protect = false;
    } else if (pressure && delta*1000u < 28u*span) {
        s->good = 0;
        if (++s->low >= 2) s->protect = true;
    } else {
        s->low = 0;
        if (++s->good >= 2) s->protect = false;
    }
    s->guarded += s->protect;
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

/* Permit one early secondary sample only with room for both screens,
   the write in flight and sound. Never override emergency throttling. */
static inline bool map_due(uint64_t elapsed, unsigned fill, unsigned cap, unsigned cut,
                           unsigned cost, bool protect)
{
    return elapsed >= 62000 && fill < 40 && cap >= 192 && cut < 128 &&
           cost >= 8192 && cost < 65536 && !protect;
}

static inline unsigned map_shift(unsigned cut, unsigned fill, unsigned cap)
{
    if (fill >= 52 || cut >= 144 || cap < 192) return 0;
    unsigned move = cut/3u;
    return move > 16 ? 16 : move;
}
