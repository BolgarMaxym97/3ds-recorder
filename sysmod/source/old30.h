#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Experimental recorder only. Turning it off must also restore the original
   polling and secondary-screen budget. */
#ifndef REC_RC
#define REC_RC 0
#endif
#ifndef REC_OLD30
#define REC_OLD30 0
#endif

static inline bool old30_enabled(bool requested, bool isNew, bool replay, bool autoQuality, uint32_t fps)
{
    return requested && !isNew && !replay && autoQuality && fps == 30;
}

/* Pacer units are 1/256 frame. Transfer up to 1/8 frame from the secondary
   screen to the main one without increasing the combined rate. Keep the
   original hard limits (main >= 1/2, secondary >= 3/8). */
static inline uint32_t old30_rate(uint32_t cut, bool secondary)
{
    uint32_t mainCut = cut / 3, otherCut = cut * 2 / 3;
    if (otherCut > 160)
        otherCut = 160;
    uint32_t shift = mainCut < 32 ? mainCut : 32;
    if (shift > 160 - otherCut)
        shift = 160 - otherCut;
    return 256 - (secondary ? otherCut + shift : mainCut - shift);
}

/* A one-refresh swap often alternates with a two-refresh swap. Sleeping
   immediately after the latter loses the precise timing needed for late DMA. */
static inline uint64_t old30_hold(uint64_t until, uint64_t now, uint64_t gap)
{
    return gap && gap < 30000 ? now + 120000 : until;
}

static inline uint32_t old30_repeat_count(uint32_t count, bool unchanged)
{
    return unchanged ? (count < 20 ? count + 1 : 20) : 0;
}

/* The first 16 s allow the core probe to finish. End before it can
   measure again at 90 s. Do not carry an experimental mode past the test. */
enum { OLD30_WARM_MS = 16000, OLD30_WINDOW_MS = 6000, OLD30_WINDOWS = 12 };
static inline char old30_mode(uint32_t window)
{
    return window < OLD30_WINDOWS ? "ABCDEFDCEBFA"[window] : 'A';
}

static inline bool old30_fast(char mode) { return mode == 'B' || mode >= 'D'; }
static inline bool old30_priority(char mode) { return mode == 'C' || mode == 'D'; }
static inline uint32_t old30_second_fps(char mode, uint32_t normal)
{
    return mode == 'E' ? 15 : mode == 'F' ? 10 : normal;
}
