/* Run the actual trial state machine against a fake monotonic clock. */
#include "../../sysmod/source/old30.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef unsigned long u32;
typedef uint64_t u64;
#define KB 1024u
enum { DROP_NO_SLOT, DROP_RING };
static struct { bool top, bottom, audioDebug, mainBottom; u32 bottomFps; } g_cfg;
static struct { u32 swaps; } g_track[2];
static struct { u32 framesTop, framesBot; } g_shared;
static u32 g_gap50[2], g_gap100[2], g_paceSkips[2], g_drops[2], g_dropped;
static u32 g_oldPolls, g_extraPolls, g_stillSkips, g_audioDropped, g_audioQueueFull;
static u32 g_audioGapsOver4ms, g_torn[2], g_paceCutSum, g_paceTicks, g_convActive;
static long g_convCores[2];
static u64 g_w, g_fastUntil;
static bool g_old30;
static u32 RingFill(void) { return 0; }
static unsigned rows;
static void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void Log(const char *fmt, ...)
{
    char line[512];
    va_list args;
    va_start(args, fmt);
    int len = vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    assert(len > 0 && (size_t)len < sizeof(line));
    if (strstr(line, "old30 window")) {
        assert(strstr(line, "ms=6000 swaps=360/180 frames=180/90"));
        rows++;
    }
    puts(line);
}
#include "../../sysmod/source/old30_trial.h"

int main(void)
{
    for (unsigned flags = 0; flags < 16; ++flags) {
        bool eligible = old30_enabled(flags & 1, flags & 2, flags & 4, flags & 8, 30);
        assert(eligible == (flags == 9));
    }
    assert(!old30_enabled(true, false, false, true, 20));
    assert(!old30_enabled(true, false, false, true, 60));
    for (unsigned c = 0; c <= 384; ++c) {
        unsigned main = old30_rate(c, false), second = old30_rate(c, true);
        assert(main >= 128 && main <= 256 && second >= 96 && second <= 256);
        assert(main >= 256 - c / 3);
        assert(main + second == 512 - c / 3 - (c > 240 ? 160 : 2 * c / 3));
    }
    assert(old30_hold(0, 100000, 16713) == 220000);
    assert(old30_hold(220000, 133426, 33426) == 220000);
    assert(old30_repeat_count(20, true) == 20 && old30_repeat_count(20, false) == 0);
    g_cfg.top = g_cfg.bottom = true;
    TrialStart();
    assert(!g_trialDue);
    g_old30 = true;
    g_cfg.bottomFps = 15;
    TrialStart();
    assert(!g_trialDue);
    g_cfg.bottomFps = 0;
    TrialStart();
    assert(g_trialDue == 16000000 && g_trialMode == 'A');
    TrialStep(g_trialDue);
    TrialStart();  /* interrupted before completion: retry from scratch */
    unsigned seen[6] = {0};
    TrialStep(g_trialDue);
    for (unsigned i = 0; i < OLD30_WINDOWS; i++) {
        assert(g_trialMode >= 'A' && g_trialMode <= 'F');
        seen[g_trialMode - 'A']++;
        assert(g_trialDue == 22000000 + i * 6000000);
        g_shared.framesTop += 180;
        g_shared.framesBot += 90;
        g_track[0].swaps += 360;
        g_track[1].swaps += 180;
        TrialStep(g_trialDue);
    }
    for (unsigned i = 0; i < 6; i++)
        assert(seen[i] == 2);
    assert(rows == 12 && g_trialComplete && !g_trialDue && g_trialMode == 'A');
    assert(!old30_fast('A') && !old30_priority('A') && old30_second_fps('A', 30) == 30);
    assert(old30_second_fps('E', 30) == 15 && old30_second_fps('F', 30) == 10);
    TrialStart();
    assert(!g_trialDue && g_trialMode == 'A');
    puts("test_old30: ok");
}
