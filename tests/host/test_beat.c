/* app/source/beat_core.h: when the app's beat thread tells the module the app is on the screen. */
#include <stdio.h>

#include "beat_core.h"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                        \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

int main(void)
{
    /* the UI loop runs: beats */
    CHECK(beat_due(true, 1000, 1000));
    CHECK(beat_due(true, 1016, 1000));
    /* the stalls the 2.0.2 logs had (4.2 s, 16.5 s, 25 s): still on the screen */
    CHECK(beat_due(true, 1000 + 4212, 1000));
    CHECK(beat_due(true, 1000 + 16500, 1000));
    CHECK(beat_due(true, 1000 + 24946, 1000));
    CHECK(beat_due(true, 1000 + BEAT_ALIVE_MS - 1, 1000));
    /* stood still a minute: taken for hung, no beat */
    CHECK(!beat_due(true, 1000 + BEAT_ALIVE_MS, 1000));
    CHECK(!beat_due(true, 1000 + 10 * BEAT_ALIVE_MS, 1000));
    /* sent away by APT (HOME, sleep, exit): no beat at once, however fresh the last round */
    CHECK(!beat_due(false, 1000, 1000));
    CHECK(!beat_due(false, 1016, 1000));
    /* the millisecond counter wraps (u32: 49.7 days of ticks) */
    CHECK(beat_due(true, 500u, 0xFFFFFF00u));
    CHECK(!beat_due(true, BEAT_ALIVE_MS + 500u, 0xFFFFFF00u));
    /* a round noted just after the thread read the time (the UI thread got there first) */
    CHECK(beat_due(true, 999, 1000));
    CHECK(!beat_due(false, 999, 1000));
    CHECK(beat_due(true, 2000, 1000));
    if (fails)
        return 1;
    printf("test_beat: ok\n");
    return 0;
}
