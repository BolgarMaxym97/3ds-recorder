#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* Old .join readers only check " tight" at byte 19. The optional
   suffix reports uncaptured time and never changes playback timing. */
static inline uint32_t replay_gap_ms(const char *link, size_t n)
{
    if (n < 27 || n > 35 || memcmp(link + 19, " tight ", 7)) return 0;
    uint32_t ms = 0;
    for (size_t i = 26; i < n; ++i) {
        if (link[i] < '0' || link[i] > '9') return 0;
        ms = ms * 10 + (link[i] - '0');
    }
    return ms;
}
