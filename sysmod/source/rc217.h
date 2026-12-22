#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Old 3DS Auto BGR pair only. When the card has caught up the old
   integral can keep dropping top frames for several more refreshes.
   Return at most 1/8 frame per poll, only with room for two primaries,
   a secondary and audio. Do not raise the rate during game relief. */
static inline unsigned primary_recover(unsigned rate, unsigned kb, unsigned cut,
                                       unsigned cap, unsigned blocked, unsigned busy,
                                       bool relief)
{
    if (relief || busy || kb > 240 || blocked >= 30 || cut >= 144 ||
        cap < 160 || rate >= 256) return rate;
    return rate >= 224 ? 256 : rate + 32;
}

/* A 768 KiB plugin ring can have free bytes but no DMA destinations.
   During Replay, yield the secondary first if the previous primary is
   still waiting when another one arrives. Do not starve the map. */
static inline bool replay_yield(unsigned top, unsigned bottom, uint64_t gap, bool input)
{
    return gap && gap < (input ? 90000u : 150000u) &&
           (top >= 2 || (top && bottom));
}

/* Sustained game slowdown: allow one more source interval for an
   untouched map. Periodic probes and button/touch response remain. */
static inline bool map_relief(unsigned low, uint64_t gap, bool input)
{
    return !input && low >= 3 && gap && gap < 122000;
}

static inline bool parallel_marker(bool handoff, bool plugin, uint32_t ringBytes,
                                   bool test, bool old)
{
    return handoff && !plugin && !test && old && ringBytes >= 8u * 1024u * 1024u;
}
