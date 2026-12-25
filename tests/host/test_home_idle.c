/* Exercise the actual foreground job controller and HOME sampling path. */
#include <assert.h>
#include <stdio.h>
#include "../../sysmod/source/home_idle.h"

typedef uint32_t u32;
typedef uint64_t u64;
#define MB 1048576ull
#define SYSCLOCK_ARM11 1000ull
#define CARD_QUIET_US 45000000u
#define REC_PATH_RECORDINGS "/recordings"
#define PDC_VA(n) (n)
#define REG32(a) ((u32)(a) ^ (u32)clockMs)
#define Log(...) (++logs)
enum { PREP_IDLE, PREP_WORKING, PREP_READY, PREP_FAILED, PREP_PARTIAL };
static struct { u32 panelMs, prepState, prepMb; } g_shared;
static struct { bool replay; } g_cfg;
static bool g_recording,g_prepThread,g_prepDone,g_prepStop,g_recoveryPending,g_sd=true;
static bool g_preFile,g_prepFile,g_rpThread,g_lidShut,g_shutdownSeen,g_powerOffQuiet;
static bool g_prepGame,g_prepPanel,g_prepCancel;
static bool g_homeLogHold,g_logHold,g_writerBusy;
static u64 g_prepReached,g_prepSize=512*MB,host,clockMs=100;
static u32 g_growSteps,logs,flushes,starts,joins,checks,quiet;
static u64 Ticks(void) { return clockMs; }
static bool PanelFresh(void) { return panel_fresh((u32)clockMs,g_shared.panelMs); }
static bool TakePrepared(void) { assert(g_prepDone); joins++; g_prepThread=false; return g_prepReached>0; }
static void PrepareNextNow(void) { starts++;g_prepThread=true;g_prepStop=g_prepDone=false; }
static u64 ReserveCheck(const char *path,u32 title,u32 slot)
{
    assert(path && title==0xfffffffeu && !slot);
    ++checks;
    return host;
}
static void CardQuietFor(u32 duration) { quiet=duration; }
static void LogFlush(void) { ++flushes; }
static bool HomeStick(void) { return false; }
static bool g_bankJob,g_isNew3ds;
static u32 g_bankMb;
static void PanelClaim(void) { g_prepFile=true; g_prepReached=host; }
static void PanelBank(bool automatic,bool newModel) { assert(automatic==newModel); g_bankJob=g_prepThread=true;g_shared.prepState=PREP_WORKING; }
#include "../../sysmod/source/parts/home_idle.c"

int main(void)
{
    assert(!panel_fresh(100,0) && panel_fresh(10,UINT32_MAX-50));
    assert(panel_fresh(1500,1) && !panel_fresh(1501,1));
    assert(home_interrupt(0x204) && home_interrupt(0x214) && home_interrupt(0x110));
    assert(home_interrupt(0x108) && home_interrupt(0x100) && !home_interrupt(0));
    PanelJob(true,false);
    assert(!checks && !starts);
    g_shared.panelMs=100;
    bool *guard[]={&g_recording,&g_recoveryPending,&g_cfg.replay,&g_preFile,&g_rpThread,&g_lidShut,&g_shutdownSeen};
    for (unsigned i=0;i<sizeof(guard)/sizeof(*guard);i++) {
        *guard[i]=true;PanelJob(true,false);*guard[i]=false;
    }
    PanelJob(false,false);PanelJob(true,true);
    assert(!checks && !starts);
    /* the next recording's file made on the panel: PrepareNextTick's worker, only told to stop here */
    g_prepGame=g_prepPanel=g_prepThread=true;g_shared.prepState=PREP_WORKING;
    PanelJob(false,false);assert(!g_prepStop && !g_prepCancel && g_prepThread);
    g_cfg.replay=true;PanelJob(false,false);assert(!g_prepStop);g_cfg.replay=false;
    PanelJob(false,true);assert(g_prepStop && !g_prepCancel);g_prepStop=false;
    PanelJob(true,false);assert(g_prepStop && g_prepCancel && !joins && !checks);
    g_prepGame=g_prepPanel=g_prepThread=g_prepStop=g_prepCancel=false;g_shared.prepState=PREP_IDLE;
    host=512*MB;
    PanelJob(true,false);
    assert(logs==1);logs=0;
    assert(checks==1 && !starts && g_shared.prepState==PREP_READY && g_shared.prepMb==512);
    PanelJob(true,false);
    assert(g_bankJob && g_prepFile && g_shared.prepState==PREP_WORKING);
    g_bankMb=384;g_prepDone=true;
    PanelJob(false,false);
    assert(g_prepFile && !g_bankJob && g_shared.prepMb==384 && g_prepReached==512*MB);
    joins=0;g_prepFile=false;g_prepReached=0;
    host=0;g_shared.prepState=PREP_IDLE;
    PanelJob(true,false);
    assert(starts==1 && g_shared.prepState==PREP_WORKING);
    HomeEvent(0x204);
    assert(!g_shared.panelMs && g_prepStop && !joins && quiet==CARD_QUIET_US && g_homeLogHold);
    PanelJob(false,false);
    assert(!joins);
    g_prepReached=32*MB;g_prepDone=true;
    PanelJob(false,false);
    assert(joins==1 && g_shared.prepState==PREP_PARTIAL && g_shared.prepMb==32);
    for(int i=0;i<600;i++){ HomeTick(16,false);clockMs+=10; }
    assert(g_home.polls==600 && !g_home.late && !flushes);
    HomeTick(0,false);
    assert(!g_homeStart && !g_homeLogHold && logs==1 && flushes==1);
    HomeEvent(0x110);
    HomeTick(16,false);
    g_powerOffQuiet=g_shutdownSeen=true;
    HomeTick(0,true);
    assert(!g_homeLogHold && logs==1 && flushes==1);
    HomeSample s={0};
    home_sample(&s,1,10,0,true);
    home_sample(&s,61,10,0,true);
    home_sample(&s,71,10,1,true);
    assert(s.gap50==1 && s.swaps==1 && s.maxGap==70 && s.heldGap==60 && s.late==1);
    assert(s.responses==1 && s.responseMax==70);
    home_sample(&s,80,10,1,false);
    home_sample(&s,800,10,1,true);
    assert(s.heldGap==60);
    g_prepFile=g_powerOffQuiet=g_shutdownSeen=false;
    g_shared.panelMs=clockMs;
    PanelAuto(true,false,false,true);
    clockMs+=3001;
    PanelAuto(true,false,false,true);
    assert(!g_bankJob); /* expired lease */
    g_shared.panelMs=clockMs;
    PanelAuto(true,false,false,true);
    clockMs+=3001;
    g_shared.panelMs=clockMs;
    PanelAuto(true,false,false,true);
    assert(g_bankJob);
    puts("test_home_idle: ok");
}
