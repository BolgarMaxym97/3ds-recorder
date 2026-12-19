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
   query is not evidence that the SD has four billion MiB free. */
static inline uint32_t growth_mb(uint32_t freeMb, uint32_t reserve, uint32_t chunk)
{
    if (freeMb == UINT32_MAX || freeMb <= reserve)
        return 0;
    return freeMb - reserve < chunk ? freeMb - reserve : chunk;
}

/* Small steps bound the work already submitted when HOME arrives. */
static inline uint32_t prep_step_mb(uint32_t slowestMs)
{
    return slowestMs >= 500 ? 4 : slowestMs >= 120 ? 8 : 16;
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
