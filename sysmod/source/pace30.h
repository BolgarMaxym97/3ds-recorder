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
    if (waiting >= 5 || fillPct >= 70) cap = 64;
    else if (waiting >= 3 || fillPct >= 45 || protect || still) cap = 128;
    else if (waiting >= 2 || fillPct >= 32) cap = 192;
    return rate < cap ? rate : cap;
}
