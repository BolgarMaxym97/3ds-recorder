#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Capture thread only. A run of 128 KiB writes taking 100-160 ms
   can drain less than a third of the normal video rate. Count only
   separate stalls, not every poll while one block is outstanding. */
typedef struct {
    uint64_t lastSlow, until;
    uint32_t bursts, skipped, yielded, restored;
    bool counted;
} CardBurst;

static inline void burst_poll(CardBurst *b, uint64_t now, unsigned waitMs, bool progress)
{
    if (!b->counted && waitMs >= 75) {
        if (b->lastSlow && now - b->lastSlow <= 360000) {
            if (now >= b->until) ++b->bursts;
            b->until = now + 240000;
        }
        b->lastSlow = now;
        b->counted = true;
    }
    if (progress) b->counted = false;
}

/* Only for the 768 KiB Ultra Moon mirror. Budget a full primary
   (94 KiB), 128 KiB audio and 16 KiB margin. Never bypass the hard
   checks in EncodeSlot. Keep queued work and codec references intact. */
static inline bool burst_top(CardBurst *b, bool normal, unsigned fillKB,
                             unsigned top, unsigned bottom, uint64_t gap)
{
    unsigned queued = fillKB + 94u * top + 152u * bottom;
    if (queued > 530) {
        b->skipped += normal;
        return false;
    }
    if (!normal && !top && !bottom && gap >= 60000 && queued <= 384) {
        ++b->restored;
        return true;
    }
    return normal;
}

static inline bool burst_bottom(CardBurst *b, uint64_t now, uint64_t gap, bool input)
{
    if (now >= b->until || !gap || gap >= (input ? 90000u : 180000u)) return false;
    ++b->yielded;
    return true;
}
