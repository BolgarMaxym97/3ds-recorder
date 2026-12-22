#pragma once
#include <stdint.h>
#include <stdbool.h>

/* Only a running panel may keep a requested job alive. Both processes
   read the same system tick. A stopped UI cannot renew its lease. */
static inline bool panel_fresh(uint32_t now, uint32_t pulse)
{
    return pulse && now - pulse < 1500u;
}
static inline bool home_interrupt(unsigned nid)
{
    return nid == 0x204 || nid == 0x214 || nid == 0x100 || nid == 0x108 ||
           nid == 0x10c || (nid >= 0x110 && nid <= 0x113) ||
           nid == 0x202 || nid == 0x203 || nid == 0x20c;
}

typedef struct {
    uint32_t start, last, change, addr, sel, polls, swaps, late, maxGap, gap50, held, heldGap;
    uint32_t pressed, responseMax, responses, stick;
    bool down, pending;
} HomeSample;

/* Observe bottom framebuffer changes only, never copy the screen.
   Treat an overdue poll separately from a possible animation stall. */
static inline void home_sample(HomeSample *s, uint32_t ms, uint32_t addr, uint32_t sel, bool held)
{
    if (!s->polls) s->start = s->change = ms;
    else {
        if (ms - s->last >= 25u) ++s->late;
        if (addr != s->addr || sel != s->sel) {
            const uint32_t gap = ms - s->change;
            if (gap > s->maxGap) s->maxGap = gap;
            if (gap >= 50u) ++s->gap50;
            if (s->pending) {
                const uint32_t response = ms - s->pressed;
                if (response > s->responseMax) s->responseMax = response;
                ++s->responses;
                s->pending = false;
            }
            ++s->swaps;
            s->change = ms;
        }
    }
    if (held && !s->down) {
        s->pressed = ms;
        s->pending = true;
    }
    if (!held) s->pending = false;
    s->down = held;
    if (held) {
        ++s->held;
        const uint32_t gap = ms - s->change < ms - s->pressed ? ms - s->change : ms - s->pressed;
        if (gap > s->heldGap) s->heldGap = gap;
    }
    ++s->polls;
    s->last = ms;
    s->addr = addr;
    s->sel = sel;
}
