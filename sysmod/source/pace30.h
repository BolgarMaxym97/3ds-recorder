#pragma once
#include <stdint.h>
#include <stdbool.h>

/* Counts in equal-duration probe windows, main display first. */
typedef struct {
    uint32_t swaps, main, gaps, late, lost;
} PaceScore;

static inline bool pace_game_wins(PaceScore game, PaceScore sys)
{
    if (game.swaps < 45 || sys.swaps < 45 || game.late > 4 || sys.late > 4)
        return false;
    if (game.swaps * 100 < sys.swaps * 96 || game.lost > sys.lost + 1 ||
        game.main + 2 < sys.main || game.gaps > sys.gaps + 3)
        return false;
    return true; /* caller still requires a clear throughput win */
}

/* Never wait for a pair. Both blocks must be ready, contiguous and already
   allocated. Skip the light profile and a simulated slow card. */
static inline bool pace_pair(uint32_t block, uint64_t ready, uint32_t contiguous, uint64_t reserved)
{
    return block == 524288 && ready >= 2 * block && contiguous >= 2 * block && reserved >= 2 * block;
}

static inline unsigned pace_limit(unsigned rate, unsigned waiting, unsigned fillPct, bool protect, bool still)
{
    unsigned cap = 256;
    if (waiting >= 6 || fillPct >= 75) cap = 96;
    else if (waiting >= 5 || fillPct >= 60 || protect || still) cap = 128;
    else if (waiting >= 3 || fillPct >= 45) cap = 192;
    return rate < cap ? rate : cap;
}

/* A single scheduler tick with two DMA completions is normal at 30+30.
   React to a queue sustained over three ticks, or a nearly full ring. */
static inline unsigned pace_pressure(unsigned streak, unsigned waiting, unsigned fill)
{
    if (fill >= 75 || waiting >= 6) return 3;
    if (waiting < 3 && fill < 45) return 0;
    return streak < 3 ? streak + 1 : 3;
}

/* 3-second windows. Use actual swaps as the ceiling for slow titles.
   An inactive secondary must not trigger gratuitous core switches. */
static inline bool pace_shortfall(uint32_t swaps, uint32_t frames)
{
    const uint32_t goal = swaps < 90 ? swaps : 90;
    return goal >= 45 && frames * 10 < goal * 9;
}

/* New 3DS high-rate capture: lend up to 1/16 frame from the other
   screen when both are really updating at the requested rate. */
static inline unsigned pace_shift(unsigned cut)
{
    return cut > 0 && cut <= 96 ? (cut / 3 < 16 ? cut / 3 : 16) : 0;
}

/* Missed polls hide swaps. Only investigate sustained converter backlog
   outside the comparison windows, with headroom on the card. */
static inline bool pace_review(bool slow, bool comparing, uint32_t late, uint32_t gaps, uint32_t backlog)
{
    return slow && !comparing && late <= 4 && !gaps && backlog >= 3;
}

/* The first second of the alternative vs three seconds on the original.
   Leave margin for one delayed pair. */
static inline bool pace_abort(uint32_t first, uint32_t second, uint32_t lost)
{
    return lost || (first >= 120 && (second + 2) * 4 < first);
}
