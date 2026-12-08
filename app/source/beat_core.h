/* Whether the app's beat thread tells the module "the app is on the screen" this second (recorder.c).
   Pure: host-tested (tests/host/test_beat.c). */
#ifndef BEAT_CORE_H
#define BEAT_CORE_H

#include <stdbool.h>
#include <stdint.h>

/* The main loop may stand still this long and the app still counts as on the screen: a stuck
   Wi-Fi start, a settings write, the converter on an Old 2DS (2.0.2 logs: 2-25 s, and each one over
   4 s let the replay buffer start over the app). Longer: the app is taken for hung and the module
   gets its console back. */
#define BEAT_ALIVE_MS 60000u

/* front: no APT suspend / sleep / exit since the last restore. nowMs, roundMs: a millisecond
   counter (wraps: u32 arithmetic), now and at the main loop's last round; a round noted just after
   nowMs was read (the UI thread got there in between) is now too. */
static inline bool beat_due(bool front, uint32_t nowMs, uint32_t roundMs)
{
    const int32_t since = (int32_t)(nowMs - roundMs);
    return front && since < (int32_t)BEAT_ALIVE_MS;
}

#endif
