#pragma once
#include <stdint.h>

/* FS can return success with fewer bytes than requested on a full card. */
static inline int32_t checked_write(int32_t rc, uint32_t done, uint32_t want)
{
    return rc < 0 || done == want ? rc : (int32_t)0xE0000006u;
}

/* Only an unprepared file needs new space. Leave the reserve even on small cards. */
static inline uint32_t first_file_mb(uint32_t freeMb, uint32_t reserve, uint32_t target)
{
    if (freeMb <= reserve || freeMb - reserve < 16)
        return 0;
    return freeMb - reserve < target ? freeMb - reserve : target;
}

/* Check the card only near the end of a reservation. A failed resource
   query (UINT32_MAX) says nothing about the card: try the normal step,
   the allocation itself then tells whether there is room. */
static inline uint32_t growth_mb(uint32_t freeMb, uint32_t reserve, uint32_t chunk)
{
    if (freeMb == UINT32_MAX)
        return chunk;
    if (freeMb <= reserve)
        return 0;
    return freeMb - reserve < chunk ? freeMb - reserve : chunk;
}

/* Small steps bound the work already submitted when HOME arrives. */
static inline uint32_t prep_step_mb(uint32_t slowestMs)
{
    return slowestMs >= 500 ? 4 : slowestMs >= 120 ? 8 : 16;
}

/* The next recording's file, grown while a game is in front: the size it should reach. `have`: what it
   holds already (not in freeMb any more). `keep` stays free on the card; on a card with little more
   than that only half of the cap is taken. Never less than `have`: a file is not cut here. */
static inline uint32_t prep_target_mb(uint32_t freeMb, uint32_t have, uint32_t keep, uint32_t cap)
{
    if (freeMb == UINT32_MAX || freeMb < keep)
        return have;
    const uint64_t room = (uint64_t)freeMb + have - keep;
    if (room < 128)
        return have;
    uint32_t want = room < 1536 ? cap / 2 : cap;
    if (room < want)
        want = (uint32_t)room & ~31u;
    return want > have ? want : have;
}

/* Lite recordings start at 8 MiB. Increase only with repeated evidence
   that even twice this allocation fits well inside the small ring. */
static inline uint32_t next_extent_mb(uint32_t step, uint32_t ms, uint32_t *fast)
{
    if (ms >= 65) {
        *fast = 0;
        return step > 4 ? step / 2 : 4;
    }
    if (ms >= 25) *fast = 0;
    else if (++*fast >= 3) {
        *fast = 0;
        if (step < 32) return step * 2;
    }
    return step;
}

/* skip_short: a recording this short, stopped with the hotkey, was a slip */
#define SHORT_REC_US 3000000ull
#define LOW_SPACE_MIN 10u

/* Less than `minutes` of recording left on the card, at this recording's own average rate: what is
   free above the reserve and what its file already holds beyond the bytes written. The first 15 s
   say little about the rate. */
static inline int space_low(uint32_t freeMb, uint32_t reserve, uint64_t allocated, uint64_t written, uint32_t sec,
                            uint32_t minutes)
{
    if (sec < 15 || !written || freeMb == UINT32_MAX)
        return 0;
    uint64_t left = allocated > written ? allocated - written : 0;
    if (freeMb > reserve)
        left += (uint64_t)(freeMb - reserve) << 20;
    return left < written / sec * 60u * minutes;
}
