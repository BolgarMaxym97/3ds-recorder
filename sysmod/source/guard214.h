#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Capture thread only. Scores use swaps, not encoded frames. */
typedef struct {
    unsigned soft, healthy, uncertain, held, hard, economy, half, alternate;
    unsigned forecast, backlog, debt, saves, probes, wakes;
    uint64_t inputUntil, reliefUntil;
} PlayBudget;

static inline bool hold_sample(PlayBudget *b, unsigned late, bool guarding)
{
    if (late <= 5) { b->uncertain = 0; return false; }
    if (guarding && ++b->uncertain <= 2) { ++b->held; return true; }
    return false;
}

static inline void play_budget(PlayBudget *b, unsigned hz, unsigned late, bool valid)
{
    if (!valid || hz < 20 || hz > 32 || late > 5) {
        b->soft = b->healthy = b->half = 0;
    } else if (hz <= 28) {
        b->healthy = 0;
        if (++b->soft >= 2) b->half = 1;
    } else {
        b->soft = 0;
        if (++b->healthy >= 2) b->half = 0;
    }
    if (b->half) ++b->economy;
    else b->alternate = 0;
}

/* Forecast only the next secondary DMA. A 768 KiB mirrored ring has
   to fit queued primaries, a new primary, a bottom frame and sound.
   A cheap last delta is no guarantee the next frame will be cheap. */
static inline bool play_room(PlayBudget *b, uint64_t elapsed, unsigned fillKB,
                             unsigned blockedMs, unsigned top, unsigned bottom)
{
    unsigned pending = 94u * top + 76u * bottom;
    unsigned peak = fillKB + pending + 94u + 76u + 128u;
    if (peak >= 768 || (peak >= 688 && blockedMs >= 35 && elapsed < 125000)) {
        ++b->forecast;
        return false;
    }
    if ((top >= 2 || bottom || blockedMs >= 60) && elapsed < 91000) {
        ++b->backlog;
        return false;
    }
    return true;
}

/* Aim at 12 on a 30 Hz source by alternating two and three refreshes.
   Advance only after a real DMA submission. Never burst to repay debt. */
static inline bool play_extra(PlayBudget *b, uint64_t now, uint64_t gap, unsigned repeats)
{
    if (now < b->inputUntil) return true;
    if (repeats >= 20 && gap < 123000) { ++b->saves; return false; }
    if ((now < b->reliefUntil || (b->half && b->alternate)) && gap < 90000) {
        ++b->debt;
        return false;
    }
    return true;
}

/* Only defer periodic VRAM re-reads. Never discard a pending swap,
   a format change, a real swap, a touch or the first frame. */
static inline bool idle_defer(unsigned repeats, uint64_t gap, bool fast, bool pressure)
{
    return fast ? pressure && repeats >= 8 && gap < 140000 :
                  repeats >= 2 && gap < 160000;
}

/* C420 uses the same dither pattern in every 2x2 block. Prove the
   first two columns repeat every two rows, then compare every remaining
   column pair. The distant probes only reject candidates. */
static inline bool tiled_bgr(const uint8_t *src, unsigned bytes)
{
    if (bytes != 288000 && bytes != 230400) return false;
    return !memcmp(src, src + bytes / 2, 12) &&
           !memcmp(src, src + bytes - 1440, 12) &&
           !memcmp(src, src + 6, 714) &&
           !memcmp(src + 720, src + 726, 714) &&
           !memcmp(src, src + 1440, bytes - 1440);
}

typedef struct {
    unsigned burst, cooldown, quick, slow, holes, nearSilent, peakGap, peakAt, peakPoll, peakTicks, previousTicks;
} SoundWatch;

/* One bounded recovery after a late poll. No busy waiting, scheduling
   priority changes, fabricated samples or changes to the DSP mapping. */
static inline void sound_late(SoundWatch *s, unsigned gap)
{
    if (s->cooldown) --s->cooldown;
    if (gap > 4200) {
        ++s->slow;
        if (!s->cooldown) { s->burst = 4; s->cooldown = 32; }
    }
}
static inline bool sound_quick(SoundWatch *s)
{
    if (!s->burst) return false;
    --s->burst;
    ++s->quick;
    return true;
}
static inline bool sound_low(const uint32_t *pcm, unsigned words)
{
    for (unsigned i=0; i<words; ++i) {
        int16_t l=(int16_t)pcm[i], r=(int16_t)(pcm[i] >> 16);
        if (l < -4 || l > 4 || r < -4 || r > 4) return false;
    }
    return true;
}
