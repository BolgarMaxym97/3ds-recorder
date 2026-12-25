/* The next recording's file made while a game is in front: the module's own files.c on a fake card.
   threadCreate runs the worker to its end; what happens meanwhile (HOME, a clip, a full ring) comes
   from the sleeps and the growth steps. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../sysmod/source/write_check.h"
#include "../../sysmod/source/reserve.h"
#include "../../sysmod/source/home_idle.h"
#define REC_OLD30 2
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int32_t Result;
typedef uint32_t Handle;
typedef void *Thread;
typedef const char *FS_Path;
#define KB 1024u
#define MB (1024u * 1024u)
#define SYSCLOCK_ARM11 1000000ull   /* a tick is a microsecond */
#define U64_MAX UINT64_MAX
#define R_FAILED(x) ((x) < 0)
#define R_SUCCEEDED(x) ((x) >= 0)
#define fsMakePath(type, name) (name)
#define NEXT_FS "next"
#define INFO_FS "info"
#define FS_OPEN_WRITE 1
#define FS_OPEN_CREATE 2
#define LAUNCH_QUIET_US 15000000ull
#define FIRST_ALLOC (128ull * MB)
#define PREP_ALLOC (1024ull * MB)
#define MIN_SD_FREE_MB 64u
#define REPLAY_DATA_OFF 4096ull
#define REPLAY_STEP (16ull * MB)
#define REPLAY_RETRY_US 60000000ull
#define REC_PATH_REPLAY0 "rp0"
#define REC_PATH_REPLAY1 "rp1"
#define FS_OPEN_READ 4
static u64 ReplayBytesFor(u32 sec) { return sec * 4ull * MB; }
#define Log(...) ((void)0)

static struct { u32 app_memtype; } kernelCfg, *OS_KernelConfig = &kernelCfg;
static struct { u32 panelMs, prepState, prepMb; } g_shared;
static struct { bool replay; u32 replaySec; } g_cfg = {false, 30};
enum { PREP_IDLE, PREP_WORKING, PREP_READY, PREP_FAILED, PREP_PARTIAL };
static bool g_recording, g_replay, g_lite, g_lidShut, g_shutdownSeen, g_powerOffQuiet, g_isNew3ds, g_inPlg;
static u32 g_ringSize, g_writeGrowBlocks, g_writeGrowMs, g_writeMaxMs, g_writeMaxGrow, g_sd = 1;
static Thread g_prepThread;
static volatile Handle g_prepFile;
static u64 g_prepSize;
static volatile u64 g_prepReached;
static volatile bool g_prepStop, g_prepDone, g_prepPaused;

/* the card: next (handle 1), the regular spare (handle 1 once renamed); -1: no file */
static u64 now;
static int64_t nextB = -1, spareB = -1;
static u32 freeMb = 60000, stepMs = 30, steps, opened, aptAsked, apt = 0x300, ring, homeAtStep, clipAtStep, failAtStep, freeAsked;
static bool onScreen;
static u64 Ticks(void) { return now; }
static u32 TicksToUs(u64 t) { return (u32)t; }
static bool AppOnScreen(void);
static u32 AptActiveApplet(void);
static u32 SdFreeMb(void) { ++freeAsked; return freeMb; }
static Result FSFILE_GetSize(Handle h, u64 *s) { assert(h == 1 && nextB >= 0); *s = (u64)nextB; return 0; }
static Result FSFILE_Close(Handle h) { assert(h == 1 && opened == 1); opened = 0; return 0; }
static Result FSUSER_DeleteFile(u32 sd, FS_Path p)
{
    (void)sd;
    if (strcmp(p, NEXT_FS)) return -1;
    assert(!opened);   /* never under an open handle */
    if (nextB < 0) return -1;
    freeMb += (u32)(nextB / MB);
    nextB = -1;
    return 0;
}
static Result FSUSER_OpenFile(Handle *h, u32 sd, FS_Path p, u32 mode, u32 a)
{
    (void)sd, (void)a;
    if (strcmp(p, NEXT_FS)) return -1;
    if (nextB < 0) { if (!(mode & FS_OPEN_CREATE)) return -1; nextB = 0; }
    assert(!opened);
    opened = 1;
    *h = 1;
    return 0;
}
static bool renameWorks;   /* a replay file (128 MB) becomes the next recording's */
static Result FSUSER_RenameFile(u32 a, FS_Path b, u32 c, FS_Path d)
{
    (void)a, (void)c;
    if (!renameWorks) return -1;
    assert(!strncmp(b, "rp", 2) && !strcmp(d, NEXT_FS) && nextB < 0 && !opened);
    nextB = 128ll * MB;
    return 0;
}
static bool panelUp;                       /* the app beats while its panel is on the screen */
static u64 panelUntil;
static void beat(void)
{
    if (panelUp && panelUntil && now >= panelUntil) panelUp = false;
    if (panelUp) g_shared.panelMs = (u32)(now / 1000u);
}
static void home(void);
static Result FSFILE_SetSize(Handle h, u64 size)
{
    assert(h == 1 && opened == 1 && size > (u64)nextB && size - (u64)nextB <= 16ull * MB);
    assert(!g_recording || (g_replay && !g_lite && ring <= g_ringSize / 4u));   /* never under a recording */
    assert(!g_shutdownSeen && !g_lidShut);
    ++steps;
    now += stepMs * 1000ull;
    beat();
    if (failAtStep == steps) return -1;
    freeMb -= (u32)((size - (u64)nextB) / MB);
    nextB = (int64_t)size;
    if (homeAtStep == steps) home();
    if (clipAtStep == steps) g_recording = true, g_replay = false;
    return 0;
}
static void svcSleepThread(int64_t ns)
{
    now += (u64)ns / 1000u;
    beat();
    if (ring) ring /= 2;
}
static Thread threadCreate(void (*f)(void *), void *a, u32 st, int pr, int core, bool d)
{
    (void)st, (void)pr, (void)core, (void)d;
    f(a);
    return (Thread)&now;
}
static Result threadJoin(Thread t, u64 n) { (void)t, (void)n; assert(g_prepDone); return 0; }
static void threadFree(Thread t) { (void)t; }

#include "../../sysmod/source/parts/files.c"
static u32 RingFill(void) { return ring; }
static bool AppOnScreen(void) { return onScreen; }
static u32 AptActiveApplet(void) { ++aptAsked; return apt; }
static bool ReserveRelease(void) { return false; }
static Handle TakeReserve(Handle prepared, u64 *bytes, const char **how, u32 title)
{
    (void)how;
    assert(!prepared && title == 0xfffffffeu && !g_recording && !g_prepThread && nextB < 0 && !opened);
    if (spareB < 0) return 0;
    nextB = spareB, spareB = -1;
    opened = 1;
    *bytes = (u64)nextB;
    return 1;
}
static void home(void)   /* 0x204: HomeEvent and the main loop */
{
    g_prepStop = true;
    CardQuietFor(CARD_QUIET_US);
}
static void ticks(u32 seconds)
{
    for (const u64 end = now + seconds * SYSCLOCK_ARM11; now < end; now += 50000) beat(), PrepareNextTick();
}
static u32 mb(void) { return nextB < 0 ? 0 : (u32)(nextB / MB); }
static void reset(void)
{
    if (opened) FSFILE_Close(1);
    nextB = spareB = -1;
    g_prepFile = 0, g_prepReached = 0, g_prepThread = NULL, g_prepWanted = false;
    g_recording = g_replay = g_lite = g_cfg.replay = onScreen = g_appletUp = false;
    g_rpReady[0] = g_rpReady[1] = g_rpNoSpace = g_rpHold = false;
    g_rpThread = NULL;
    g_quietUntil = g_nextAfter = 0, now += 100 * SYSCLOCK_ARM11;
    panelUp = false, panelUntil = 0, g_shared.panelMs = g_shared.prepState = g_shared.prepMb = 0;
    PrepareNextTick();   /* (the panel is gone: a new visit) */
    g_irPid = 40, apt = 0x300, ring = 0, g_ringSize = 8 * MB, kernelCfg.app_memtype = 0;
    freeMb = 60000, stepMs = 30, steps = homeAtStep = clipAtStep = failAtStep = freeAsked = 0;
}
/* a recording's start: the file as it is */
static u32 take(void)
{
    const Handle h = TakePrepared();
    assert(!g_prepGame && !g_prepThread);
    if (!h) return 0;
    assert(h == 1 && opened && g_prepReached == (u64)nextB);
    const u32 got = mb();
    FSFILE_Close(h);
    nextB = -1;   /* saved under its own name */
    return got;
}

int main(void)
{
    /* a game in front, 45 s after it started: the whole 1 GB in 16 MB steps, then nothing more */
    reset();
    CardQuietFor(CARD_QUIET_US);
    PrepareNext();
    ticks(44);
    assert(!steps && !freeAsked);
    ticks(60);
    assert(mb() == 1024 && steps == 64 && !g_prepWanted && !g_prepThread && g_prepFile);
    const u32 asked = aptAsked;
    ticks(60);
    assert(steps == 64 && aptAsked == asked && take() == 1024);
    ticks(600);
    assert(steps == 64);   /* not before the next PrepareNext */

    /* never in HOME Menu, in an applet, in the app, with no program, before 60 s after a recording */
    for (int k = 0; k < 6; k++) {
        reset();
        PrepareNext();
        if (k == 0) apt = 0x101;
        if (k == 1) g_appletUp = true;
        if (k == 2) onScreen = true;
        if (k == 3) g_irPid = 0;
        if (k == 4) g_nextAfter = now + 400 * SYSCLOCK_ARM11;
        if (k == 5) g_recording = true;
        ticks(300);
        assert(!steps && nextB < 0 && g_prepWanted);
    }
    reset(), apt = 0, PrepareNext(), ticks(100);   /* APT silent: HOME's own 45 s must do */
    assert(mb() == 1024);

    /* HOME: stops after the step, 45 s quiet, goes on from there with the same file */
    reset();
    PrepareNext();
    homeAtStep = 5;
    ticks(3);
    assert(steps == 5 && mb() == 80 && g_prepWanted && g_prepFile);
    apt = 0x101, ticks(120);
    assert(steps == 5);
    apt = 0x300, ticks(60);
    assert(mb() == 1024 && steps == 64 && take() == 1024);
    reset(), PrepareNext(), homeAtStep = 3, ticks(3);
    assert(take() == 48);                          /* a recording takes what is there */

    /* a recording begins during a step: no other step under it */
    reset(), PrepareNext(), clipAtStep = 7, ticks(3);
    assert(steps == 7 && mb() == 112);

    /* the panel's spare first, then one left from before; a file too small to use is made anew */
    reset(), spareB = 256ll * MB, PrepareNext(), ticks(60);
    assert(mb() == 1024 && steps == 48 && spareB < 0);
    reset(), spareB = 256ll * MB, nextB = 512ll * MB, PrepareNext(), ticks(60);
    assert(mb() == 1024 && steps == 32 && spareB == 256ll * MB);
    reset(), spareB = 256ll * MB, nextB = 3, PrepareNext(), ticks(60);
    assert(mb() == 1024 && steps == 48);
    reset(), nextB = 1024ll * MB, PrepareNext(), ticks(60);
    assert(mb() == 1024 && !steps && !g_prepWanted && take() == 1024);

    /* the replay buffer: its files first, then under it while the ring is nearly empty; no spare taken */
    reset();
    g_cfg.replay = true, spareB = 256ll * MB;
    PrepareNext(), ticks(100);
    assert(!steps);
    g_rpReady[0] = g_rpReady[1] = g_recording = g_replay = true, ring = 8 * MB, ticks(200);
    assert(mb() == 1024 && spareB == 256ll * MB);
    reset(), g_cfg.replay = g_rpReady[0] = g_rpReady[1] = g_recording = g_replay = g_lite = true;
    PrepareNext(), ticks(200);
    assert(!steps);                                /* the light profile: never */
    reset(), g_cfg.replay = g_rpNoSpace = true, PrepareNext(), ticks(200);
    assert(mb() == 1024);                          /* no room for its files: not waited for */

    /* a slow card under the buffer: 5 s of it, at least 128 MB; the next worker adds nothing to it;
       with the buffer off it goes on to that budget */
    for (int k = 0; k < 2; k++) {
        reset(), stepMs = k ? 1200 : 150;
        g_cfg.replay = g_rpReady[0] = g_rpReady[1] = g_recording = g_replay = true;
        PrepareNext(), ticks(300);
        assert(!g_prepWanted && g_prepFile && mb() < 400 && (k ? mb() == 128 : mb() > 256));
        const u32 was = steps, size = mb();
        PrepareNext(), ticks(300);
        assert(steps == was && mb() == size && !g_prepWanted);
        assert(take() == size);
        PrepareNext(), ticks(300);
        assert(steps == 2 * was);                  /* a new file: a budget of its own */
    }
    g_recording = g_replay = g_cfg.replay = false, PrepareNext(), ticks(300);
    assert(mb() == 256);

    /* a recording from the buffer: a file only just begun is left for the buffer's other one */
    for (int k = 0; k < 4; k++) {
        reset(), renameWorks = true;
        g_cfg.replay = g_rpReady[0] = g_rpReady[1] = g_recording = g_replay = true, g_rpCur = 0;
        homeAtStep = k == 1 ? 8 : 3;               /* 128 or 48 MB made */
        if (k == 2) g_rpReady[1] = false;
        if (k == 3) renameWorks = false;
        PrepareNext();
        for (int i = 0; i < 100 && !steps; i++) now += 50000, k == 2 ? (void)(g_rpReady[1] = true, PrepareNextTick(), g_rpReady[1] = false) : PrepareNextTick();
        PreTakeFiles();
        assert(!g_prepFile && !g_prepThread);
        if (k == 0) assert(g_preFile && g_preSize == 128ull * MB && !g_rpReady[1] && mb() == 128);
        if (k == 1) assert(g_preFile && g_preSize == 128ull * MB && g_rpReady[1]);
        if (k == 2) assert(g_preFile && g_preSize == 48ull * MB && mb() == 48);
        if (k == 3) assert(!g_preFile && !opened && nextB < 0);
        if (g_preFile) FSFILE_Close(g_preFile), g_preFile = 0;
        renameWorks = false;
    }

    /* extra-memory games: half; a nearly full card: 256 MB stay free; a full one: nothing left behind */
    reset(), kernelCfg.app_memtype = 3, spareB = 256ll * MB, PrepareNext(), ticks(100);
    assert(mb() == 512 && spareB == 256ll * MB);
    reset(), freeMb = 700, PrepareNext(), ticks(100);
    assert(mb() == 416 && freeMb == 284);
    reset(), freeMb = 300, PrepareNext(), ticks(100);
    assert(nextB < 0 && !opened && !g_prepFile && !g_prepReached && !g_prepWanted && freeAsked == 1);
    reset(), failAtStep = 1, PrepareNext(), ticks(100);
    assert(nextB < 0 && !opened && !g_prepWanted && steps == 1);
    reset(), freeMb = UINT32_MAX, PrepareNext(), ticks(100);
    assert(nextB < 0 && !opened);

    /* the card says no half way; a very slow one ends at its budget; both are taken as they are */
    reset(), failAtStep = 10, PrepareNext(), ticks(300);
    assert(mb() == 144 && !g_prepWanted && take() == 144);
    reset(), stepMs = 1200, PrepareNext(), ticks(300);
    assert(mb() == 256 && !g_prepWanted);

    /* the lid: joined at once, goes on after it; the system going down: no step more */
    reset(), PrepareNext(), homeAtStep = 4, ticks(1);
    if (g_prepThread) StopFileWork();
    assert(mb() == 64 && g_prepFile);
    PrepareNext(), ticks(100);
    assert(mb() == 1024);
    reset(), g_shutdownSeen = true, PrepareNext(), ticks(100);
    assert(!steps && !g_prepThread);
    g_shutdownSeen = false;

    /* Replay switched on, no room left for its files: the made file gives its own, and is not made
       again into the room they need */
    reset(), freeMb = 700, PrepareNext(), ticks(100);
    assert(mb() == 416 && g_prepFile);
    g_cfg.replay = g_rpNoSpace = true, g_rpRetryTick = now - 31 * SYSCLOCK_ARM11;
    g_rpStop = g_rpDone = false;
    ReplayPrepare();
    assert(!g_prepFile && !opened && nextB < 0 && freeMb == 700 && !g_prepReached);
    if (g_rpThread) g_rpDone = true, ReplayPrepare();

    /* the app's panel: not in its first 4 s, then the whole file, though the app itself has just
       started (45 s quiet); the app sees it working and then ready */
    reset(), CardQuietFor(CARD_QUIET_US), onScreen = panelUp = true, PrepareNext(), ticks(3);
    assert(!steps);
    ticks(2);
    assert(g_shared.prepState != PREP_IDLE && steps);
    ticks(30);
    assert(mb() == 1024 && g_prepFile && !g_prepThread && !g_prepWanted && !g_prepPanel);
    assert(g_shared.prepState == PREP_READY && g_shared.prepMb == 1024 && take() == 1024);
    /* another page of the app, or the app closed: stops after the step, goes on in the next visit */
    reset(), onScreen = panelUp = true, stepMs = 100, PrepareNext(), panelUntil = now + 6 * SYSCLOCK_ARM11, ticks(60);
    const u32 part = mb();
    assert(part && part < 1024 && g_shared.prepState == PREP_PARTIAL && g_prepWanted && g_prepFile);
    panelUp = true, panelUntil = 0, ticks(300);
    assert(mb() == 1024 && g_shared.prepState == PREP_READY);
    /* the panel gone (HOME Menu, no program): nothing begins; Cancel: not in this visit */
    reset(), onScreen = true, PrepareNext(), ticks(100);
    assert(!steps);
    reset(), onScreen = panelUp = true, PrepareNext(), ticks(1), g_prepCancel = true, ticks(100);
    assert(!steps);
    panelUp = onScreen = false, ticks(3), panelUp = onScreen = true, ticks(60);
    assert(mb() == 1024);
    /* the replay buffer's files first there too; the spare is taken over; the budget holds */
    reset(), onScreen = panelUp = g_cfg.replay = true, PrepareNext(), ticks(100);
    assert(!steps);
    g_rpReady[0] = g_rpReady[1] = true, ticks(60);
    assert(mb() == 1024);
    reset(), onScreen = panelUp = true, spareB = 256ll * MB, stepMs = 1200, PrepareNext(), ticks(300);
    assert(spareB < 0 && mb() >= 256 && mb() < 512 && !g_prepWanted);

    /* the panel's worker is not this one's business */
    reset(), PrepareNext(), g_prepThread = (Thread)&now, ticks(100);
    assert(g_prepThread && !steps && g_prepWanted);
    puts("test_prep: OK");
    return 0;
}
