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
