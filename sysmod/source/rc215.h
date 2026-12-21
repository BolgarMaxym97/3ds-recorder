#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    bool monitor, metro, replayPair, nominal;
    uint32_t peakUs, deferred[2], slow;
    uint64_t reliefUntil;
} CaptureBudget;

/* Capture owns slot timestamps until it sees a free slot and reuses it.
   The file clock wraps after 71 minutes. Ignore future timestamps. */
static inline uint32_t pending_age(uint32_t now, uint32_t stamp)
{
    uint32_t age = now - stamp;
    return age < 0x80000000u ? age : 0;
}

/* Limit admission, never discard queued work or change a codec reference.
   Preserve first frames, a periodic secondary update and immediate recovery
   when the converter catches up. */
static inline bool defer_capture(CaptureBudget *b, uint64_t now, uint64_t gap,
                                 unsigned sc, unsigned busy, uint32_t age)
{
    if (age > b->peakUs) b->peakUs = age;
    if (busy >= 2 && age >= 65000) {
        ++b->slow;
        b->reliefUntil = now + 250000;
    }
    if (!gap) return false;
    bool defer = false;
    if (sc) {
        if (b->metro && gap < 120000 && (busy || now < b->reliefUntil))
            defer = true;
        if (gap < 190000 && ((busy >= 3 && age >= 65000) ||
            (b->metro && busy >= 2 && age >= 45000))) defer = true;
    } else if (gap < 125000) {
        defer = (busy >= 4 && age >= 130000) ||
                (b->metro && busy >= 3 && age >= 80000);
    }
    if (defer) ++b->deferred[sc];
    return defer;
}

/* Avoid repeated FAT growth in a small plugin ring. Only request the
   larger allocation when space is known and a full extra file fits. */
static inline uint32_t plugin_target(uint32_t freeMb, uint32_t reserve, uint32_t limit)
{
    uint32_t mb = limit < 192 ? limit : 192;
    return freeMb != UINT32_MAX && freeMb > reserve && freeMb - reserve >= 2 * mb ? mb : 16;
}
