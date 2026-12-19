#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "../../sysmod/source/pace30.h"
typedef unsigned long u32;
typedef uint64_t u64;
#define KB 1024u
static struct { bool mainBottom; } g_cfg;
static struct { u32 swaps; } g_track[2];
static struct { u32 framesTop, framesBot; } g_shared;
static u32 g_gap50[2],g_encodeSumUs[2],g_oldPolls,g_sdBusyMs,g_pairs,g_audioDropped,g_audioQueueFull;
static u32 g_dspHoles,g_dropped,g_throttled,g_stillSkips,g_convActive;
static long g_convCores[2];
static u64 g_w,g_r;
static bool g_old30,g_pairOn;
static bool g_manualRace;
static void Log(const char *fmt, ...) __attribute__((format(printf,1,2)));
static void Log(const char *fmt, ...)
{
    va_list args;
    va_start(args,fmt);
    vprintf(fmt,args);
    puts("");
    va_end(args);
}
#include "../../sysmod/source/pace30_trial.h"
static u64 clockUs;
static u64 Ticks(void) { return clockUs; }
static u64 TicksToUs64(u64 t) { return t; }
#define PDC_VA(sc) ((sc)*256)
#define REG32(addr) (((addr)%256 == 0x78) ? (clockUs/16713)%2 : (u64)(addr))
#include "../../sysmod/source/pace30_idle.h"

int main(void)
{
    const unsigned b = 524288;
    assert(pace_pair(b,2*b,2*b,2*b));
    assert(!pace_pair(b,2*b,b,2*b) && !pace_pair(b,2*b-1,2*b,2*b));
    assert(!pace_pair(b,2*b,2*b,2*b-1) && !pace_pair(b/4,2*b,2*b,2*b));
    for (unsigned fill=0;fill<=100;fill++)
        for (unsigned wait=0;wait<=8;wait++)
            for (unsigned rate=96;rate<=256;rate++) {
                unsigned capped=pace_limit(rate,wait,fill,false,false);
                assert(capped<=rate && capped>=64);
                assert(pace_limit(rate,wait,fill,true,false)<=128);
                if (!wait && fill<32) assert(capped==rate);
            }
    PaceScore sys={180,70,15,0,0}, game={179,89,1,0,0};
    assert(pace_game_wins(game,sys));
    game.swaps=168;
    assert(!pace_game_wins(game,sys));
    game.swaps=180; game.lost=3;
    assert(!pace_game_wins(game,sys));
    TrialStart();
    assert(!g_trialDue && !g_compare);
    const u64 mk7 = 0x0004000000030700ull;
    clockUs=120000000ull; /* already running for two minutes */
    IdleBegin(false,42,mk7);
    while (!IdleFinished()) clockUs+=2000;
    assert(g_refHz==60 && !g_idleTest.late);
    assert(IdleTakeStart(42,mk7) && !g_idleTest.start);
    assert(!IdleTakeStart(42,mk7));
    IdleBegin(false,42,mk7);
    clockUs+=8000000;
    assert(!IdleTakeStart(42,mk7));
    IdleBegin(false,42,mk7);
    clockUs+=6000000;
    assert(!IdleTakeStart(43,mk7));
    IdleBegin(false,42,mk7);
    clockUs+=6000000;
    assert(!IdleTakeStart(42,0));
    g_manualRace=g_old30=true;
    TrialStart();
    assert(g_compare && g_trialDue==17000000);
    PaceSpeed(1000000);
    g_track[0].swaps=55;
    PaceSpeed(2000000);
    assert(!g_protect);
    g_track[0].swaps+=55;
    PaceSpeed(3000000);
    assert(g_protect);
    g_track[0].swaps+=60;
    PaceSpeed(4000000);
    assert(!g_protect);
    TrialStep(g_trialDue);
    for (unsigned i=1;i<=6;i++) {
        assert(g_adapt == (i!=1 && i!=4) && g_adapt==g_pairOn);
        g_track[0].swaps+=i==1 ? 550 : 598;
        g_oldPolls+=4500;
        g_shared.framesTop+=i<=4 ? 295 : 210;
        g_peakWait=4;
        TrialStep(g_trialDue);
        assert(!g_protect);
        assert(g_trialComplete==(i>=4));
    }
    g_manualRace=false;
    TrialStart();
    assert(!g_compare && g_adapt && !g_refHz);
    assert(pace_review(true,false,4,0,3));
    assert(!pace_review(true,false,4,1,3));
    assert(!pace_review(true,false,5,0,3));
    assert(!pace_review(true,false,0,0,2));
    assert(!pace_review(true,true,0,0,8));
    assert(pace_abort(174,32,0) && !pace_abort(174,56,0));
    assert(!pace_abort(90,18,0) && pace_abort(174,60,1));
    assert(!pace_shortfall(30,0) && !pace_shortfall(180,81));
    assert(pace_shortfall(180,80) && pace_shortfall(60,53));
    unsigned streak=0;
    for (int i=0;i<100;i++) {
        streak=pace_pressure(streak,2,16);
        assert(!streak);
    }
    assert(pace_pressure(0,3,0)==1 && pace_pressure(1,3,0)==2);
    assert(pace_pressure(2,3,0)==3 && pace_pressure(3,0,0)==0);
    assert(pace_pressure(0,6,0)==3 && pace_pressure(0,0,75)==3);
    for (unsigned cut=0;cut<=384;cut++) {
        unsigned shift=pace_shift(cut);
        assert(shift<=cut/3 && shift<=16);
        if (cut>96) assert(shift==0);
    }
    IdleBegin(false,42,0x40000001B5100ull);
    clockUs+=6000000;
    assert(!IdleTakeStart(42,mk7));
    IdleBegin(false,42,0x40000001B5100ull);
    clockUs+=6000000;
    assert(IdleTakeStart(42,0x40000001B5100ull));
    IdleBegin(true,42,mk7);
    while (!IdleFinished()) clockUs+=2000;
    assert(!IdleTakeStart(42,mk7) && !g_idleTest.start);
    puts("test_pace30: ok");
}
