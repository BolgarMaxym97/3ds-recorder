/* main.c, part: capture: slots, finding the game, DMA, screen tracking, pacer.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ capture */

static bool SlotsIdle(void)
{
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
        if (g_slots[i].state)
            return false;
    return true;
}

static bool EnsureSlots(int sc, u32 size)
{
    const u32 slotSize = (size + 0xFFFu) & ~0xFFFu;   /* page-aligned DMA destinations */
    u32 n = slotSize ? g_arenaCap[sc] / slotSize : 0;
    if (n > MAX_SLOTS)
        n = MAX_SLOTS;
    const bool fits = g_slotCount[sc] && size <= g_slotSize[sc];
    /* Frames got smaller (a recording started in HOME Menu, BGR8, then a game in RGB565): the
       slots are laid out again for more of them once none is in use; until then the larger ones
       do (5 instead of 6 of the top screen's stayed for the whole recording before). */
    if (fits && n <= g_slotCount[sc])
        return true;
    for (u32 i = 0; i < g_slotCount[sc]; i++)
        if (g_slots[sc * MAX_SLOTS + i].state)
            return fits;
    if (!n)
        return false;
    for (u32 i = 0; i < MAX_SLOTS; i++)
    {
        Slot *s = &g_slots[sc * MAX_SLOTS + i];
        s->buf = i < n ? g_arena[sc] + i * slotSize : NULL;
        s->cap = i < n ? slotSize : 0;
    }
    g_slotSize[sc] = slotSize;
    g_slotCount[sc] = n;
    return true;
}

static u32 BusySlots(int sc)
{
    u32 n = 0;
    for (u32 i = 0; i < g_slotCount[sc]; i++)
        n += g_slots[sc * MAX_SLOTS + i].state != 0;
    return n;
}

/* Programs that run in the APPLICATION memory region and draw into it: games (00040000), system
   applications such as System Settings, Camera, eShop, Mii Maker (00040010) and demos (00040002). */
static bool IsAppTitle(u64 tid)
{
    const u32 hi = (u32)(tid >> 32);
    return hi == 0x00040000u || hi == 0x00040010u || hi == 0x00040002u;
}

static bool FindApp(void)
{
    g_appPid = 0;
    g_appBase = 0;
    u32 pids[64];
    s32 n = 0;
    if (R_FAILED(svcGetProcessList(&n, pids, 64)))
        return false;
    for (s32 i = n - 1; i >= 0; i--)
    {
        if (pids[i] == g_ownPid)
            continue;
        Handle h = 0;
        if (R_FAILED(svcOpenProcess(&h, pids[i])))
            continue;
        s64 tid = 0;
        const bool isApp = R_SUCCEEDED(svcGetProcessInfo(&tid, h, 0x10001)) && IsAppTitle((u64)tid);
        svcCloseHandle(h);
        if (isApp)
        {
            g_appPid = pids[i];
            static u32 lastPid;
            if (g_recording && pids[i] != lastPid)   /* diagnostics: which process the FCRAM frames come from */
                Log("app for FCRAM frames: pid %lu title %016llX", pids[i], (u64)tid);
            lastPid = pids[i];
            return true;
        }
    }
    return false;
}

/* Frames skipped because their buffer is not the application's (an applet's, a plugin's menu):
   logged once per buffer address in a recording, the rest counted into the "video drops" line.
   Logged once per MB before, two buffers taking turns logged every frame: 445 lines in a batch of
   field logs (2026-11-20), the rest of the log pushed out. */
#define SKIP_LOGGED_MAX 8u
static u32 g_skipLogged[SKIP_LOGGED_MAX], g_skipLoggedN;
static u32 g_notAppSkips;   /* frames not taken: not the application's memory */
static u32 g_ctrpfFrames;   /* frames read from a CTRPluginFramework menu's buffers */
static PaBackoff g_paBackoff;   /* buffers the kernel refused a DMA from, left alone a moment */
static bool SkipFirstSeen(u32 pa)
{
    g_notAppSkips++;
    for (u32 i = 0; i < g_skipLoggedN; i++)
        if (g_skipLogged[i] == pa)
            return false;
    if (g_skipLoggedN >= SKIP_LOGGED_MAX)
        return false;
    g_skipLogged[g_skipLoggedN++] = pa;
    return true;
}

/* VRAM framebuffers (HOME, applets, some games): our own VRAM mapping. FCRAM
   framebuffers: the running application at its linear mapping. The process
   handle is opened per DMA and closed at once (never keep an app alive). */
/* Every page of [va, va + size) is mapped in `proc` and readable. A DMA from memory that is not
   (a framebuffer address that belongs to another process, a range running past the end of a
   buffer) is refused by the kernel at best (D04007F0, Wario Land) and took the kernel down with
   a panic at worst (O3DS 2026-11-07, rec3ds on core 1, a 288000-byte top-screen DMA). */
static bool RangeReadable(Handle proc, u32 va, u32 size)
{
    const u32 end = va + size;
    if (end < va)
        return false;
    for (u32 at = va, i = 0; at < end; i++)
    {
        MemInfo mi;
        PageInfo pi;
        if (i >= 8 || R_FAILED(svcQueryProcessMemory(&mi, &pi, proc, at)))
            return false;
        if (mi.state == MEMSTATE_FREE || mi.state == MEMSTATE_RESERVED || !(mi.perm & MEMPERM_READ) ||
            mi.base_addr + mi.size <= at)
            return false;
        at = mi.base_addr + mi.size;
    }
    return true;
}

/* Which CTRPF buffer a screen shows (front.h ctrpf_pick), for the game g_ctrpfPid. Luma's
   GET_PA_FROM_VA is not asked at all any more: it walks the game's page tables without a lock and
   took the kernel down while the plugin changed the game's memory, asked on every frame, then on
   every flip, then once per game (O3DS 2026-11-22 twice; 2026-11-23: R + SELECT stopped the
   recording and opened the plugin's menu, the Replay buffer started again on it, the first look
   asked Luma, and an imprecise abort hit i2c on core 1). */
static CtrpfPick g_ctrpfPick;
static u32 g_ctrpfPid;

/* A frame of a CTRPluginFramework menu (front.h ctrpf_display_layout): read from the plugin's own
   buffer in the game, at CTRPF_VA (which of the two: ctrpf_pick).
   Anything else: not read (DEAD0026). */
static Result CtrpfDma(Handle *dma, u8 *dst, int sc, u32 pa, u32 fmt, u32 stride, u32 size, DmaConfig *cfg)
{
    if (!g_cfg.ctrpf || !ctrpf_display_layout(sc, fmt, stride, size))
        return (Result)0xDEAD0026;
    if (!g_appPid && !FindApp())
        return (Result)0xDEAD0026;
    sc = sc ? 1 : 0;
    if (g_ctrpfPid != g_appPid)
        memset(&g_ctrpfPick, 0, sizeof(g_ctrpfPick)), g_ctrpfPid = g_appPid;
    Handle app = 0;
    if (R_FAILED(svcOpenProcess(&app, g_appPid)))
        return (Result)0xDEAD0026;
    Result rc = (Result)0xDEAD0026;
    const u32 va = ctrpf_display_buffer(sc, ctrpf_pick(&g_ctrpfPick, sc, pa));
    if (RangeReadable(app, va, size))   /* svcQueryProcessMemory: the kernel's own, locked look */
    {
        rc = svcStartInterProcessDma(dma, CUR_PROCESS_HANDLE, (u32)dst, app, va, size, cfg);
        if (R_SUCCEEDED(rc) && g_recording && g_ctrpfFrames++ == 0)
            Log("%s screen: a CTRPluginFramework menu, read from its buffer at %08lX (pa %08lX)", sc ? "bottom" : "top", va, pa);
    }
    svcCloseHandle(app);
    return rc;
}

static Result StartFrameDma(Handle *dma, u8 *dst, int sc, u32 pa, u32 fmt, u32 stride, u32 size)
{
    DmaConfig cfg;
    dmaConfigInitDefault(&cfg);
    cfg.flags = 0;
    if (pa >= VRAM_PA && pa + size <= VRAM_PA + VRAM_SIZE)
        return svcStartInterProcessDma(dma, CUR_PROCESS_HANDLE, (u32)dst, CUR_PROCESS_HANDLE, VRAM_VA + (pa - VRAM_PA),
                                       size, &cfg);
    if (pa < 0x20000000u || pa >= 0x30000000u)
        return (Result)0xDEAD0020;
    /* only the application's own FCRAM (APPLICATION region: kernel config page APPMEMALLOC); an
       applet's or HOME Menu's framebuffer there is not the application's to read */
    const u32 appEnd = app_region_end(*(const volatile u8 *)0x1FF80030, *(const volatile u32 *)0x1FF80040);
    if (pa + size > appEnd || pa + size < pa)
    {
        const Result menu = CtrpfDma(dma, dst, sc, pa, fmt, stride, size, &cfg);
        if (R_SUCCEEDED(menu))
            return menu;
        if (g_recording && SkipFirstSeen(pa))
            Log("FCRAM frame at pa %08lX size %lu outside the application's memory (ends %08lX): skipped", pa, size,
                appEnd);
        return (Result)0xDEAD0023;
    }
    /* after a refused DMA this buffer is left alone a moment (front.h pa_backoff_*) */
    if (pa_backoff_active(&g_paBackoff, pa, Ticks()))
        return (Result)0xDEAD0024;
    if (!g_appPid && !FindApp())
    {
        static bool logged;
        if (g_recording && !logged)
            Log("FCRAM frame at pa %08lX but no application process found", pa);
        logged = true;
        return (Result)0xDEAD0021;
    }
    Handle app = 0;
    if (R_FAILED(svcOpenProcess(&app, g_appPid)) && (!FindApp() || R_FAILED(svcOpenProcess(&app, g_appPid))))
        return (Result)0xDEAD0021;
    static const u32 bases[2] = { 0x14000000u, 0x30000000u };
    Result rc = (Result)0xDEAD0022;
    for (u32 i = 0; i < 2; i++)
    {
        const u32 base = g_appBase ? g_appBase : bases[i];
        const u32 va = base + (pa - 0x20000000u);
        rc = RangeReadable(app, va, size)
                 ? svcStartInterProcessDma(dma, CUR_PROCESS_HANDLE, (u32)dst, app, va, size, &cfg)
                 : (Result)0xDEAD0025;   /* not mapped there: not this base, or not the app's buffer */
        if (R_SUCCEEDED(rc))
        {
            g_appBase = base;
            break;
        }
        if (g_appBase)
            break;
    }
    svcCloseHandle(app);
    if (rc == (Result)0xDEAD0025)
    {
        /* a CTRPluginFramework menu inside the APPLICATION region (a New 3DS) */
        const Result menu = CtrpfDma(dma, dst, sc, pa, fmt, stride, size, &cfg);
        if (R_SUCCEEDED(menu))
            return menu;
        /* this buffer is not mapped where the application's frames are: skipped, nothing reset
           (Wario Land's bottom screen, O3DS 2026-11-07); logged once per buffer (SkipFirstSeen) */
        if (g_recording && SkipFirstSeen(pa))
            Log("FCRAM frame at pa %08lX size %lu not mapped in pid %lu at base %08lX: skipped", pa, size, g_appPid,
                g_appBase);
        return rc;
    }
    static u32 lastPid, lastBase;
    static Result lastRc;
    if (g_recording && (g_appPid != lastPid || g_appBase != lastBase || (R_FAILED(rc) && rc != lastRc)))
        Log("FCRAM frame DMA: pid %lu base %08lX pa %08lX size %lu rc %08lX", g_appPid, g_appBase, pa, size, (u32)rc);
    lastPid = g_appPid;
    lastBase = g_appBase;
    lastRc = rc;
    if (R_FAILED(rc))
    {
        g_appPid = g_appBase = 0;
        pa_backoff_set(&g_paBackoff, pa, Ticks() + SYSCLOCK_ARM11 / 2);   /* 0.5 s, this buffer */
    }
    return rc;
}

static u32 Bpp(u32 fmt)
{
    switch (fmt & 7u) { case 0: return 4; case 1: return 3; default: return 2; }
}

/* DMAs running at once, both screens (handles open: each holds a DMA channel; the ARM11 has 8).
   With the converter starved (the game's core busy while a game loads), both screens filled every
   slot with a DMA still open, and the kernel panicked in svcStartInterProcessDma starting the 6th
   of one screen (Mario Kart 7 launched from HOME while recording, O3DS 0.11.0-0.11.1, 2026-11-09;
   0.10 had let the bottom screen capture behind a busy top one). */
#define DMA_MAX_RUNNING 4u
static u32 g_dmaMaxRunning;

static u32 DmasRunning(void)
{
    u32 n = 0;
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
        n += g_slots[i].state == 1;
    return n;
}

/* What became of a frame Capture was asked for: queued; not now, the slots or DMA channels were
   busy (the swap stays pending and is tried again, see capture_trigger in front.h); not readable. */
typedef enum { CAP_QUEUED, CAP_BUSY, CAP_UNREADABLE } CapResult;

/* retry: the same swap again after CAP_BUSY; a busy slot then is not counted as one more drop */
static CapResult Capture(int sc, u32 pa, u32 fmt, u32 stride, u32 timeUs, bool isStatic, bool retry)
{
    if ((fmt & 7u) > FB_RGBA4)
        return CAP_UNREADABLE;   /* not a pixel format: a register read while the game set its screens up */
    /* the stride bounded first: a garbage register value times 400 could wrap to a small size */
    if (stride < 240 * Bpp(fmt) || stride > 240u * 4u * 2u)
        return CAP_UNREADABLE;
    /* nor an unaligned one: the encoders read whole words at column starts (a data abort) */
    if (stride & 7u)
        return CAP_UNREADABLE;
    /* the top screen's 800 px mode: neither "normal 2D" (bit 6) nor 3D (bit 5) in its format
       register (as Rosalina's screenshots read it); 800 columns, recorded as 400 (pairs averaged) */
    const bool wide = sc == 0 && (fmt & 0x60u) == 0;
    const u32 size = (sc == 0 ? (wide ? 800u : 400u) : 320u) * stride;
    if (size > g_arenaCap[sc])
        return CAP_UNREADABLE;
    if (!EnsureSlots(sc, size))
    {
        if (!retry)
            Drop(DROP_SLOTS_BUSY, sc, 0);
        return CAP_BUSY;
    }
    const u32 running = DmasRunning();
    if (running >= DMA_MAX_RUNNING)
    {
        if (!retry)
            Drop(DROP_DMA_LIMIT, sc, 0);   /* not encoded: no keyframe needed */
        return CAP_BUSY;
    }
    Slot *slot = NULL;
    for (u32 i = 0; i < g_slotCount[sc] && !slot; i++)
        if (!g_slots[sc * MAX_SLOTS + i].state)
            slot = &g_slots[sc * MAX_SLOTS + i];
    if (!slot)
    {
        if (!retry)
            Drop(DROP_NO_SLOT, sc, 0);   /* not encoded: no keyframe needed */
        return CAP_BUSY;
    }
    Handle h = 0;
    const Result rc = StartFrameDma(&h, slot->buf, sc, pa, fmt, stride, size);
    if (R_FAILED(rc))
    {
        g_dmaStartRc = rc;
        Drop(DROP_DMA_START, sc, rc);
        return CAP_UNREADABLE;
    }
    slot->dma = h;
    slot->screen = (u8)sc;
    slot->isStatic = isStatic;
    slot->fmt = fmt;
    slot->stride = stride;
    slot->wide = wide;
    slot->size = size;
    slot->timeUs = timeUs;
    slot->pa = pa;
    slot->packed = 0;
    slot->startTick = Ticks();
    __atomic_store_n(&slot->state, 1, __ATOMIC_RELEASE);
#if REC_OLD30 == 2
    if (g_bottomDelta && g_maxBusy[sc] < g_slotCount[sc]) {
        const u32 occupied = BusySlots(sc);
        if (occupied > g_maxBusy[sc]) g_maxBusy[sc] = occupied;
    }
#endif
    if (running + 1 > g_dmaMaxRunning)
        g_dmaMaxRunning = running + 1;
    LightEvent_Signal(&g_convEvent);
    return CAP_QUEUED;
}

typedef struct {
    u32 lastAddr, lastSel, lastFmt, lastStride;
    u64 lastNewUs, lastCapUs;   /* last swap seen; last capture slot (taken or throttled) */
    u64 lastRealUs;             /* last frame actually captured */
    u64 modeUs;                 /* screenshots always wait for the initial format too */
    u64 settleUntil;            /* only real mode transitions need a settling interval */
    bool initialGuard;
    u32 firstA, firstB;
    bool vram;
    bool hasCap;
    u8 throttleN;               /* capture slots while throttled */
    bool pend;                  /* a swap since the last capture slot that was not captured */
#if REC_OLD30 == 2
    bool idleDeferred;
#endif
    bool busy;                  /* that swap's capture found the slots busy: it is tried again */
    bool precise;               /* that swap was seen within a poll of happening (lastNewUs is its time) */
    u64 swapGapUs;              /* time between the last two swaps */
    u64 swapUs;                 /* the last swap's refresh (front.h vb_swap_time): its frame's time */
    VbGrid vb;                  /* this screen's refresh grid */
    u32 swaps, swapsUs;         /* swaps seen while recording, the time they span: the game's own rate (log) */
    u64 firstSwapUs;
    u64 lastFrameUs;            /* the last captured frame's time (frames of a screen keep their order) */
    u64 nextDueUs;              /* above 30 fps (New 3DS): the next capture's time on its own grid */
} Track;
static Track g_track[2];
#if REC_OLD30 == 2
/* Cumulative samples: no filesystem work on the capture path. */
typedef struct { u32 ms, swaps[2], frames[2], kb, drops, skipped, peak; } FlowSample;
static FlowSample g_flow[8];
static u32 g_flowN, g_flowPeak;
/* Match the six-second controls. No file I/O in the capture loop.
   A slow poll also hides swaps, so report it alongside source stalls. */
typedef struct { u32 swaps, gaps, late; } SourceWindow;
static SourceWindow g_source[20];
static u32 g_prevSecond, g_windowCount;
static struct { u32 sec, swaps, late, fill; } g_windows[8];
static u32 g_sourceN, g_sourceGaps;
#endif

static bool IsVram(u32 pa) { return pa >= VRAM_PA && pa < VRAM_PA + VRAM_SIZE; }
#define THROTTLE_HARD_PCT 85u        /* ring this full: the bottom screen pauses */
/* behind a busy main screen the second one still gets a frame every second_gap_us (front.h) */
#define TORN_US           4000u       /* a swap this soon after a capture started: its DMA may read a frame being drawn */
#define POLL_EARLY_US     3000u       /* wake this long before the next capture is due */
/* No DMA from a screen this long after its mode changed: the game is setting its screens up then.
   A kernel panic (rec3ds, core 1) hit right as Mario Kart 7 moved its top screen to a new VRAM
   buffer with a new stride after a launch from HOME while recording (O3DS 0.11.0, 2026-11-09). */
#define MODE_SETTLE_US    200000u
#define VBLANK_US         16713u      /* a screen refresh (59.83 Hz) */
#define LATE_AFTER_US     3000u       /* a late capture: this long after a refresh (a swap there has been seen by then) */
#define LATE_BEFORE_US    6000u       /* and this long before the next (the DMA's time and a poll) */
#define FAST_SWAP_US      30000u      /* swaps closer than this: the game draws faster than the recording */
#define SWAP_STALE_US     150000u     /* a frame captured longer than this after its swap gets the capture's time */
static u64 g_lastPollUs, g_fastUntil;
static u32 g_oldPolls, g_extraPolls, g_stillSkips, g_paceSkips[2];

/*
 * The pacer: when the SD card is behind, each screen keeps an even share of its frames, set from
 * how full the ring is and which way it moves, instead of the steps at 70% and 85% (THROTTLE_PCT:
 * all of the bottom screen's frames, then 2 in 3, then none, and the top at half rate, back and
 * forth; the picture's pace jumped between ~30 and ~20 frames a second). g_paceCut 0 = every frame;
 * a cut takes two thirds from the bottom screen and one third from the top, down to 3/8 and 1/2 of
 * their frames. Frames are dropped by an error-diffusion counter, so what stays is evenly spaced.
 */
#define PACE_FULL     256u
#define PACE_EVERY_US 100000u
#define PACE_CUT_MAX  384u
static u32 g_paceCut, g_paceAcc[2], g_paceFill, g_paceCutMax;
static u32 g_paceWaiting, g_paceByBacklog;   /* frames waiting for the converter at the last step; steps they decided */
static u64 g_paceUs, g_paceCutSum;
static u32 g_paceTicks;

/*
 * New 3DS, fps 45 / 60 (Settings): the rate captured now. When the card or the converter cannot keep
 * up, the pacer would thin 60 a second unevenly (frames held 1, 1, 1, 2 refreshes: a jerky picture);
 * a lower rate on the refresh grid stays even. So after FPS_DOWN_US with a quarter of the frames cut,
 * or FPS_DOWN_DROPS lost, the rate steps down: 60 -> 45 -> 30. It steps back up (to the setting)
 * after a quiet while: nothing cut or lost for FPS_UP_US, twice as long each time it had to come
 * down again (a game load or a busy card at the start no longer keeps an hour of replay buffer at 30).
 */
#define FPS_DOWN_US    2000000ull
#define FPS_DOWN_DROPS 8u
#define FPS_UP_US      15000000ull
#define FPS_UP_MAX_US  240000000ull
static u32 g_fpsCap;            /* the rate taken now (g_cfg.fps at the start) */
static u64 g_fpsBadSince;       /* since when it has been behind (0: it is not) */
static u32 g_fpsDrops;          /* g_dropped when that began */
static u32 g_fpsLowered;        /* steps down in this recording */
static u64 g_fpsGoodSince;      /* below the setting: since when nothing was cut or lost (0: not) */
static u64 g_fpsUpUs;           /* how long that must last now (FPS_UP_US, doubled after each fall) */
static u32 g_fpsRaised;         /* steps up in this recording */

static void FpsStepDown(u64 nowUs)
{
    if (g_cfg.fps <= 30u)
        return;
    const bool behind = g_paceCut >= PACE_FULL / 4u || g_dropped >= g_fpsDrops + FPS_DOWN_DROPS;
    const bool logIt = !g_replay || g_fpsLowered + g_fpsRaised < 6u;   /* (the buffer runs for hours) */
    if (!behind)
    {
        g_fpsBadSince = 0;
        const bool quiet = g_paceCut == 0 && g_dropped == g_fpsDrops;
        g_fpsDrops = g_dropped;
        if (g_fpsCap >= g_cfg.fps || !quiet)
        {
            g_fpsGoodSince = 0;
            return;
        }
        if (!g_fpsGoodSince)
        {
            g_fpsGoodSince = nowUs ? nowUs : 1u;
            return;
        }
        if (nowUs - g_fpsGoodSince < (g_fpsUpUs ? g_fpsUpUs : FPS_UP_US))
            return;
        const u32 from = g_fpsCap;
        g_fpsCap = from < 45u ? 45u : 60u;
        if (g_fpsCap > g_cfg.fps)
            g_fpsCap = g_cfg.fps;
        g_fpsRaised++;
        g_fpsGoodSince = 0;
        if (logIt)
            Log("fps raised to %lu (from %lu) at %lu s: nothing cut or lost for %lu s", g_fpsCap, from,
                (u32)(nowUs / 1000000u), (u32)((g_fpsUpUs ? g_fpsUpUs : FPS_UP_US) / 1000000u));
        return;
    }
    g_fpsGoodSince = 0;
    if (g_fpsCap <= 30u)
        return;
    if (!g_fpsBadSince)
    {
        g_fpsBadSince = nowUs ? nowUs : 1u;
        return;
    }
    if (nowUs - g_fpsBadSince < FPS_DOWN_US)
        return;
    const u32 from = g_fpsCap;
    g_fpsCap = from == 60u ? 45u : 30u;
    g_fpsLowered++;
    if (g_fpsRaised)   /* it came down again after going up: wait longer next time */
    {
        const u64 up = g_fpsUpUs ? g_fpsUpUs : FPS_UP_US;
        g_fpsUpUs = up * 2u < FPS_UP_MAX_US ? up * 2u : FPS_UP_MAX_US;
    }
    const u32 cutBeforeStep = g_paceCut;
    g_paceCut = 0;
    g_fpsBadSince = 0;
    g_fpsDrops = g_dropped;
    if (logIt)
        Log("fps lowered to %lu (from %lu) at %lu s: the card or the converter was behind (pacer cut %lu, %lu dropped)",
            g_fpsCap, from, (u32)(nowUs / 1000000u), cutBeforeStep, g_dropped);
}

#if REC_OLD30 == 2
#include "pace30_trial.h"
#else
#include "old30_trial.h"
#endif

static u32 PaceRate(int sc)
{
    const bool both = g_cfg.top && g_cfg.bottom;
    const bool second = sc == SecondScreen();
    /* No rate to borrow from a screen that is not swapping. */
    if (g_old30 && old30_priority(g_trialMode) && both && (!g_cfg.bottomFps || g_cfg.bottomFps >= g_cfg.fps) &&
        g_track[SecondScreen()].swaps >= 2 && g_track[SecondScreen()].swapGapUs < 50000 &&
        g_lastPollUs <= g_track[SecondScreen()].lastNewUs + 50000)
        return old30_rate(g_paceCut, second);
    const u32 cut = !both ? g_paceCut / 2u : second ? g_paceCut * 2u / 3u : g_paceCut / 3u;
    const u32 most = !both || !second ? PACE_FULL / 2u : PACE_FULL * 5u / 8u;
    const u32 base = PACE_FULL - (cut < most ? cut : most);
#if REC_OLD30 == 2
    if (g_bgrPair && g_bottomDelta && both &&
        __atomic_load_n(&g_bottomCost, __ATOMIC_ACQUIRE) >= 32768) {
        const u32 move = map_shift(g_paceCut, g_paceFill / (g_ringSize / 100u), g_cardCap);
        return second ? base - move : base + move;
    }
    if (g_fastPair && g_lend && g_fpsCap >= 30)
        return second ? base - g_lend : base + g_lend;
#endif
    return base;
}

static void PaceUpdate(u64 nowUs, u32 fill)
{
    /* a small ring fills sooner: the plugin's 768 KB one in ~150 ms, and 179 frames found it full
       with a step every 100 ms (Smash, O3DS 0.12.2, 2026-11-12) */
    const u32 every = g_ringSize >= 8u * MB ? PACE_EVERY_US : PACE_EVERY_US / 100u * (g_ringSize / (8u * MB / 100u) + 1u);
    if (nowUs - g_paceUs < (every < 10000u ? 10000u : every))
        return;
    g_paceUs = nowUs;
    u32 pct = fill / (g_ringSize / 100u);
    bool rising = fill > g_paceFill + g_ringSize / 64u;
    g_paceFill = fill;
    if (!g_lite)
    {
        /* The converter behind (a game that leaves it little of the processor) counts like a card
           that is behind: frames waiting to be encoded are thinned out evenly, the bottom screen's
           first, where they used to be lost in runs once every slot was taken ("no free slot": 169
           in 37 s of Yo-kai Watch with an empty ring, O3DS 2026-11-14). Eight waiting frames are as
           bad as a full ring. Not in the small-memory profiles (two slots a screen: measured there
           before it is changed). */
        u32 waiting = 0;
        for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
            waiting += g_slots[i].state == 2;
        const u32 backlog = waiting >= 8u ? 100u : waiting * 100u / 8u;
        if (backlog > pct)
        {
            pct = backlog;
            rising = waiting > g_paceWaiting;
            g_paceByBacklog++;
        }
        g_paceWaiting = waiting;
    }
#if REC_OLD30 == 2
    if (g_lite && (!g_replay || g_captureBudget.replayPair) && g_cfg.top && g_cfg.bottom && !g_cfg.bottomFps) {
        const u64 read = __atomic_load_n(&g_r, __ATOMIC_ACQUIRE);
        if (g_mapPlay && g_cardProgressUs)
            burst_poll(&g_burst, nowUs, (u32)((nowUs - g_cardProgressUs) / 1000u),
                       read != g_cardRead || fill < g_block);
        if (read != g_cardRead || fill < g_block || !g_cardProgressUs) {
            g_cardRead = read;
            g_cardProgressUs = nowUs;
        }
        const u32 blocked = (u32)((nowUs - g_cardProgressUs) / 1000u);
        if (g_mapPlay) card_stall(&g_guard216, nowUs, blocked, fill / KB);
        if (blocked > g_cardWorst) g_cardWorst = blocked;
        u32 cap = compact_cap(pct, blocked);
        if (g_bgrPair && g_bottomDelta) {
            const u32 cost = __atomic_load_n(&g_bottomCost, __ATOMIC_ACQUIRE);
            const u32 predicted = map_cap(cap, fill / KB, blocked, cost, g_map.protect);
            g_map.forecast += predicted < cap;
            g_map.shifted += cost >= 32768 && map_shift(g_paceCut, pct, g_cardCap) > 0;
            cap = predicted;
        }
        const u32 light = g_bottomDelta ? __atomic_load_n(&g_lightFrames, __ATOMIC_RELAXED) : 0;
        u32 waiting = 0;
        if (light >= 3 && cap > g_cardCap && !blocked && pct < 32)
            for (u32 i = 0; i < 2 * MAX_SLOTS; ++i)
                waiting += __atomic_load_n(&g_slots[i].state, __ATOMIC_ACQUIRE) == 2;
        const u32 next = compact_restore(g_cardCap, cap, pct, blocked, light, waiting);
        if (next > g_cardCap) ++g_cardRelief;
        if (next > g_cardCap + 32u) ++g_quickRestore;
        g_cardCap = next;
    }
#endif
    s32 step = pct > 80u ? 48 : pct > 65u ? 24 : pct > 45u && rising ? 12 : pct < 30u ? -12 : pct < 50u && !rising ? -4 : 0;
#if REC_OLD30 == 2
    if ((g_bottomDelta || g_captureBudget.replayPair) && g_cfg.top && g_cfg.bottom && !g_cfg.bottomFps) {
        const u32 wait = (u32)((nowUs - g_cardProgressUs) / 1000u);
        step = compact_step(pct, rising, wait, g_paceCut);
    }
#endif
    const s32 cut = (s32)g_paceCut + step;
    g_paceCut = cut < 0 ? 0u : cut > (s32)PACE_CUT_MAX ? PACE_CUT_MAX : (u32)cut;
    if (g_paceCut > g_paceCutMax)
        g_paceCutMax = g_paceCut;
    g_paceCutSum += g_paceCut;
    g_paceTicks++;
    FpsStepDown(nowUs);
#if REC_OLD30 == 2
    if (g_old30 || g_fastPair)
        g_pressureTicks = pace_pressure(g_pressureTicks, g_paceWaiting, g_paceFill / (g_ringSize / 100u));
    if (g_fastPair)
    {
        /* Only move budget while both screens are active. A game rendering
           at 30 on a 60 Hz panel cannot donate the same number of slots. */
        bool active = g_pressureTicks >= 3 && g_fpsCap >= 30 && pct < 70;
        for (int i = 0; active && i < 2; ++i)
            active = g_track[i].swaps >= 3 && g_track[i].swapGapUs < 24000 &&
                     nowUs - g_track[i].lastNewUs < 24000;
        g_lend = active ? pace_shift(g_paceCut) : 0;
        g_lendTicks += g_lend != 0;
    }
#endif
}

/* Whether this capture of the screen is kept. */
static bool PaceTake(int sc)
{
    u32 rate = PaceRate(sc);
#if REC_OLD30 == 2
    /* Only thin exact XR32 repeats under load. A changed frame restores
       normal cadence; never assume that a reused buffer is unchanged. */
    if (g_bottomDelta && sc == 1 && sc == SecondScreen() && g_cfg.top && !g_cfg.bottomFps &&
        g_paceCut && rate > 128 && __atomic_load_n(&g_secondRepeats, __ATOMIC_RELAXED) >= 20) {
        if (g_paceAcc[sc] + 128 < PACE_FULL && g_paceAcc[sc] + rate >= PACE_FULL)
            ++g_quietCuts;
        rate = 128;
    }
    if (sc == 1 && g_idleFast && g_captureBudget.monitor && g_fpsCap >= 30 && g_inOn && g_inHave) {
        const u32 next = quiet_cap(rate, g_pressureTicks,
            __atomic_load_n(&g_secondRepeats, __ATOMIC_RELAXED), g_paceUs < g_budget.inputUntil);
        if (next < rate && g_paceAcc[sc] + next < PACE_FULL && g_paceAcc[sc] + rate >= PACE_FULL)
            ++g_guard216.slowed;
        rate = next;
    }
    if (sc == SecondScreen() && g_cardCap < rate) {
        if (g_paceAcc[sc] + g_cardCap < PACE_FULL && g_paceAcc[sc] + rate >= PACE_FULL)
            g_cardSkips++;
        rate = g_cardCap;
    }
#endif
    /* A quiet second screen at the default rate: probe at 15 fps under
       pressure, and return to normal on the first changed frame. */
#if REC_OLD30 == 2
    if (g_old30 && sc == SecondScreen() && (g_adapt || g_protect))
    {
        const bool still = g_adapt && g_paceCut && __atomic_load_n(&g_secondRepeats, __ATOMIC_RELAXED) >= 20;
        const u32 before = rate;
        const bool sustained = g_adapt && g_pressureTicks >= 3;
        rate = pace_limit(rate, sustained ? g_paceWaiting : 0,
                          sustained ? g_paceFill / (g_ringSize / 100u) : 0, g_protect, still);
        if (rate < before && g_paceAcc[sc] + rate < PACE_FULL && g_paceAcc[sc] + before >= PACE_FULL)
        {
            g_guardSkips++;
            g_stillSkips += still;
        }
    }
#else
    if (g_old30 && g_trialMode == 'D' && sc == SecondScreen() && g_cfg.top && g_cfg.bottom && !g_cfg.bottomFps &&
        g_paceCut && rate > PACE_FULL / 2 && __atomic_load_n(&g_secondRepeats, __ATOMIC_RELAXED) >= 20)
    {
        rate = PACE_FULL / 2;
        g_stillSkips += g_paceAcc[sc] + rate < PACE_FULL;
    }
#endif
#if REC_OLD30 == 2
    if (!sc && g_mapPlay && rate < PACE_FULL && g_paceAcc[sc] + rate < PACE_FULL) {
        const u32 kb = RingFill() / KB;
        const u32 wait = (u32)((g_paceUs - g_cardProgressUs) / 1000u);
        rate = primary_recover(rate, kb, g_paceCut, g_cardCap, wait, BusySlots(0),
                                g_map.protect || g_budget.half || g_paceUs < g_guard216.until);
        g_topRecovered += g_paceAcc[sc] + rate >= PACE_FULL;
    }
#endif
    g_paceAcc[sc] += rate;
    if (g_paceAcc[sc] < PACE_FULL)
        return false;
    g_paceAcc[sc] -= PACE_FULL;
    return true;
}

static bool FrontQuiet(void);
static bool IsNew3ds(void);
/* launch_hold (front.h front_hold_fcram): a test key, off unless config.ini says on */
static bool LaunchHold(void)
{
    return g_cfg.launchHold == 1;
}
static u32 g_launchHeld;   /* captures not taken: a program was starting (launch_hold) */
static u32 g_unsettled;    /* captures not taken: both screens at one FCRAM address */
static u32 g_bottomGap;    /* second-screen captures left for a busy main screen (second_gap_us) */

/* Captures the screens that swapped (or a still VRAM one now and then). Returns how long the main
   loop may sleep: until shortly before the next capture is due, polling every POLL_REC_US from
   then on so a swap is caught within ~2 ms (the frame stays put until the game's next swap). */
static u32 PollScreens(void)
{
    const u64 nowUs = TicksToUs64(Ticks() - g_recStartTick);
    /* a program starting: nothing from its memory until it has loaded (front.h) */
    const bool hold = LaunchHold() && FrontQuiet();
    static bool wasHeld;
    if (hold != wasHeld)
    {
        if (hold)
            g_appPid = g_appBase = 0;   /* the process to read from is looked up again afterwards */
        if (!g_replay)
            Log(hold ? "a program starts: no frames from the application's memory until it has loaded (%lu s)"
                     : "the program has loaded: frames from its memory again (%lu s)",
                (u32)(nowUs / 1000000u));
        wasHeld = hold;
    }
    /* both screens at one FCRAM address: the game is setting them up (front.h) */
    u32 curPa[2];
    for (int sc = 0; sc < 2; sc++)
        curPa[sc] = (REG32(PDC_VA(sc) + 0x78) & 1u) ? REG32(PDC_VA(sc) + 0x6C) : REG32(PDC_VA(sc) + 0x68);
    const bool unsettled = screens_unsettled(curPa[0], IsVram(curPa[0]), curPa[1], IsVram(curPa[1]));
    {
        static bool wasUnsettled;
        if (unsettled && !wasUnsettled && !g_replay)
            Log("both screens at FCRAM pa %08lX: not read until they differ (%lu s)", curPa[0], (u32)(nowUs / 1000000u));
        wasUnsettled = unsettled;
    }
    /* the bottom screen at its own, lower rate when both are recorded (bottom_fps): a still menu
       there takes no DMA and no encoding the top screen could use (issue #18) */
    /* (main_screen=bottom: the top one is the second, at that rate) */
    const bool bothScreens = g_cfg.top && g_cfg.bottom;
    const int second = SecondScreen();
    const u32 fill = RingFill();
    const u32 fpsNow = g_fpsCap ? g_fpsCap : g_cfg.fps;
#if REC_OLD30 == 2
    if ((g_old30 || g_timingMetrics || g_captureBudget.replayPair) && g_lastPollUs)
    {
        const u32 elapsed = (u32)(nowUs - g_lastPollUs);
        /* Preserve raw diagnostics, but do not abort a core trial
           because we intentionally slept until a 30 Hz refresh. */
        g_guard216.overruns += poll_overrun(elapsed, g_pollRequested);
        g_pollLate += elapsed >= 12000;
        g_late50 += elapsed >= 50000;
        if (g_mapPlay && elapsed >= 25000) {
            g_budget.reliefUntil = nowUs + 220000;
            if (elapsed > g_maxPollUs) {
                g_slowPollAt = (u32)(nowUs / 1000);
                g_slowPollKB = fill / KB;
            }
        }
        if (elapsed > g_maxPollUs)
        {
            g_maxPollUs = elapsed;
            g_pollAtMax = (u32)(nowUs / 1000);
        }
    }
    if ((g_timingMetrics || g_captureBudget.replayPair) && g_inPlg && nowUs >= (g_windowCount + 1ull) * 1000000ull) {
        const u32 swaps = g_track[1-second].swaps;
        const u32 count = swaps - g_prevSecond;
        g_prevSecond = swaps;
        ++g_windowCount;
        if (g_mapPlay || g_smashPair) {
            /* Never treat the scheduled part of a nap as game load. */
            const u32 lateCount = g_mapPlay ? g_guard216.overruns : g_pollLate;
            const u32 late = lateCount - g_map.late;
            g_map.late = lateCount;
            if (g_windowCount > 1) {
                if (g_mapPlay && hold_sample(&g_budget, late, g_map.protect || g_budget.half)) {
                    g_map.guarded += g_map.protect;
                    g_budget.economy += g_budget.half;
                    g_map.low = g_map.good = 0;
                } else {
                    if (g_mapPlay) {
                        const bool valid = g_map.baseline >= 29 && g_map.baseline <= 31;
                        play_budget(&g_budget, count, late, valid);
                        if (valid && count >= 20 && count <= 25 && late <= 5) {
                            g_budget.reliefUntil = nowUs + 750000;
                            ++g_budget.hard;
                        }
                    }
                    play_speed(&g_map, g_windowCount, count, g_smashPair, late);
                }
            }
        }
        if (g_windowCount > 1 && count >= 20 && count < (g_mapPlay ? 28u : 55u)) {
            for (u32 i = 0; i < 8; ++i) {
                if (g_windows[i].sec) continue;
                g_windows[i].sec = g_windowCount;
                g_windows[i].swaps = count;
                g_windows[i].late = g_wakeLate;
                g_windows[i].fill = fill / KB;
                break;
            }
        }
    }
    if (g_timingMetrics && g_sourceN < 20 && nowUs >= (g_sourceN + 1u) * 6000000ull) {
        g_source[g_sourceN++] = (SourceWindow){ g_track[1-second].swaps, g_sourceGaps, g_pollLate };
    }
    if (g_timingMetrics && (g_lite || g_isNew3ds) && g_flowN < 8) {
        const u32 live = fill;
        if (live > g_flowPeak) g_flowPeak = live;
        if (nowUs >= (g_flowN + 1u) * 10000000ull) {
            g_flow[g_flowN++] = (FlowSample){(u32)(nowUs / 1000), {g_track[0].swaps, g_track[1].swaps},
                {g_shared.framesTop, g_shared.framesBot}, (u32)(__atomic_load_n(&g_w, __ATOMIC_ACQUIRE) / KB),
                g_dropped, g_throttled, g_flowPeak / KB};
            g_flowPeak = 0;
        }
    }
    if (g_compare && nowUs - g_speedAt >= 1000000ull) PaceSpeed(nowUs);
#endif
    if (g_trialDue && nowUs >= g_trialDue)
        TrialStep(nowUs);
    const u32 normalSecond = bothScreens && g_cfg.bottomFps && g_cfg.bottomFps < fpsNow ? g_cfg.bottomFps : fpsNow;
    const u32 bottomFps = old30_second_fps(g_trialMode, normalSecond);
    /* use the same occupancy snapshot for timing and pacing */
    u64 wakeUs = nowUs + 20000u;
    if (g_paced)
        PaceUpdate(nowUs, fill);
#if REC_OLD30 == 2
    if (g_old30)
    {
        if (fill > g_peakFill) g_peakFill = fill;
        if (g_paceWaiting > g_peakWait) g_peakWait = g_paceWaiting;
    }
#endif
    for (int sc = 0; sc < 2; sc++)
    {
        if (sc == 0 ? !g_cfg.top : !g_cfg.bottom)
            continue;
        const u32 base = PDC_VA(sc);
        const u32 a = REG32(base + 0x68), b = REG32(base + 0x6C);
        const u32 fmt = REG32(base + 0x70), sel = REG32(base + 0x78) & 1u, stride = REG32(base + 0x90);
        const u32 cur = sel ? b : a;
        Track *t = &g_track[sc];
        const u32 fps = sc == second ? bottomFps : fpsNow;
        const u32 gapUs = 1000000u / fps - (fps > 12u ? 8000u : 0u);   /* 30 fps -> 25 ms: tolerates 60 Hz jitter */
        const bool modeChanged = fmt != t->lastFmt || stride != t->lastStride || IsVram(cur) != t->vram;
        if (modeChanged)   /* a mode change (800 px, 3D, a program's own) */
        {
            /* Only shorten the first guard for a stable pair of addresses.
               A real mode transition always takes the full guard. */
            t->initialGuard = g_inPlg && !g_replay && !t->hasCap && !t->lastStride &&
                              a && b && a != b && !unsettled && !FrontQuiet();
            t->firstA = a;
            t->firstB = b;
            t->lastFmt = fmt;
            t->lastStride = stride;
            t->vram = IsVram(cur);
            /* The first observation is not a transition. Keep the full
               guard for actual changes and for launches in light profiles. */
            t->modeUs = nowUs;
            t->settleUntil = (t->hasCap || g_lite || g_replay || FrontQuiet()) ? nowUs + MODE_SETTLE_US : 0;
            if (!g_replay)   /* the buffer runs for hours: the log's lines are for recordings */
                Log("%s screen: format %03lX stride %lu at %s pa %08lX, %lu s", sc ? "bottom" : "top", fmt, stride,
                    IsVram(cur) ? "VRAM" : "FCRAM", cur, (u32)(nowUs / 1000000u));
        }
        /* a new mode on the same buffer is a new picture too (taken once it has settled) */
        const bool isNew = modeChanged || cur != t->lastAddr || sel != t->lastSel;
        if (isNew)
        {
            if (t->hasCap && nowUs - t->lastRealUs < TORN_US)
                g_torn[sc]++;
            t->lastAddr = cur;
            t->lastSel = sel;
            t->swapGapUs = nowUs - t->lastNewUs;
            if (g_old30 && old30_fast(g_trialMode) && !modeChanged && (!bothScreens || sc != second))
                g_fastUntil = old30_hold(g_fastUntil, nowUs, t->swapGapUs);
            t->lastNewUs = nowUs;
            t->pend = true;
            t->busy = false;
            t->precise = nowUs - g_lastPollUs <= POLL_REC_US * 3u / 2u;
            t->swapUs = vb_swap_time(&t->vb, nowUs, t->precise);
            if (!modeChanged)
            {
#if REC_OLD30 == 2
                if (sc != second && t->swaps && t->swapGapUs >= 50000) ++g_sourceGaps;
                if (g_old30 && t->swaps && t->swapGapUs >= 25000) g_swStall[sc]++;
#endif
                if (!t->swaps++)
                    t->firstSwapUs = t->swapUs;
                t->swapsUs = (u32)(t->swapUs - t->firstSwapUs);
            }
            if (sc == 0 && !IsVram(cur))
            {
                g_appSwapUs = nowUs;
                g_appSwapSeen = true;
            }
        }
        /* above 30 a second (New 3DS): a capture grid of its own, a swap taken from half a refresh
           before its point; 45 of a 60 fps game: 3 swaps of 4, evenly (the gap alone took them all) */
        const u64 dueUs = !t->hasCap ? nowUs : fps > 30u ? (t->nextDueUs > VBLANK_US / 2u ? t->nextDueUs - VBLANK_US / 2u : 0u)
                                                          : t->lastCapUs + gapUs;
        if (dueUs < wakeUs + POLL_EARLY_US)
            wakeUs = dueUs > POLL_EARLY_US ? dueUs - POLL_EARLY_US : 0;
        const bool due = !t->hasCap || nowUs >= dueUs;
        /* A screen that does not swap is re-captured every STATIC_GAP_US, but only from VRAM:
           re-reading an application's FCRAM framebuffer kept a closing app alive, and the next
           launch waited until the recording stopped (Homebrew Launcher -> 3DS Recorder, O3DS
           2026-11-03). A still FCRAM picture just stays the last frame in the video. */
        const bool isStatic = !isNew && IsVram(cur) && (!t->hasCap || nowUs - t->lastCapUs >= (gapUs > STATIC_GAP_US ? gapUs : STATIC_GAP_US)) &&
                              nowUs - t->lastNewUs >= STATIC_GAP_US;
        /* A game drawing faster than the recording but slower than 60 (Monster Hunter 4 on a New
           3DS, ~45 a second): every other swap came under gapUs after a capture and was let go, and
           the one after it was waited for, so the recording had 22-27 pictures a second with nothing
           dropped (New 3DS 0.12.5, 2026-11-12). Such a swap's picture is still on the screen: it is
           taken once a whole frame time has passed since the last capture. Games swap at a screen
           refresh, so it is taken only in the middle between two refreshes (counted from the swap):
           a DMA started just before the next swap would read a buffer the game draws into again. */
        const u32 phase = (u32)((nowUs - t->lastNewUs) % VBLANK_US);
        const bool late = !isNew && t->pend && t->precise && t->hasCap && nowUs - t->lastCapUs >= 1000000u / fps &&
                          phase >= LATE_AFTER_US && phase <= VBLANK_US - LATE_BEFORE_US;
        if (!(due && capture_trigger(isNew, isStatic, late, t->pend, nowUs - t->lastNewUs, STATIC_GAP_US)))
            continue;
#if REC_OLD30 == 2
        if (sc == 1 && (g_mapPlay || g_idleProbe || g_captureBudget.metro)) {
            if (g_inOn && g_inHave && (g_inLast.tx != R3D_TOUCH_NONE ||
                (g_inputUntil && (s32)(g_inputUntil - (u32)nowUs) > 0))) {
                g_budget.inputUntil = nowUs + 50000;
                ++g_budget.wakes;
            }
            if (g_idleProbe && g_inOn && g_inHave && isStatic && !t->pend && !modeChanged &&
                t->hasCap && nowUs >= g_budget.inputUntil &&
                idle_defer(__atomic_load_n(&g_secondRepeats, __ATOMIC_RELAXED),
                           nowUs - t->lastRealUs, g_idleFast, g_pressureTicks >= 3 || g_paceCut)) {
                if (!t->idleDeferred) ++g_budget.probes;
                t->idleDeferred = true;
                continue;
            }
            t->idleDeferred = false;
        }
#endif
        if (t->initialGuard) {
            if (a != t->firstA || b != t->firstB || unsettled || FrontQuiet())
                t->initialGuard = false;
            else if (compact_settled(nowUs - t->modeUs, t->swaps, unsettled, hold)) {
                t->initialGuard = false;
                t->settleUntil = 0;
            }
        }
        if (t->hasCap && nowUs < t->settleUntil)
            continue;   /* the screen's mode just changed: let it settle */
        /* not taken, still due: the first capture after them is at once (no lastCapUs, no pend change) */
        if (front_hold_fcram(hold, true, IsVram(cur)))
        {
            g_launchHeld++;
            continue;
        }
        if (unsettled)
        {
            g_unsettled++;
            continue;
        }
        /* the frame's time: the refresh its swap showed at (a late or retried capture as well), not
           this poll's; a still screen's re-capture has no swap: now */
        /* (a swap left waiting longer, through a mode's settling, a launch or both screens at one
           address, is stamped now: its refresh would lie behind frames already stored) */
        u64 frameUs = (isNew || t->pend) && t->swapUs && nowUs - t->swapUs <= SWAP_STALE_US ? t->swapUs : nowUs;
        if (t->hasCap && frameUs <= t->lastFrameUs)
            frameUs = t->lastFrameUs + 1u;
        if (fps > 30u)
        {
            const u64 period = 1000000u / fps;
            t->nextDueUs = t->hasCap && t->nextDueUs + period + period >= nowUs ? t->nextDueUs + period : nowUs + period;
        }
        t->lastCapUs = nowUs;
        t->hasCap = true;
        const bool retry = t->busy && !isNew;
        t->pend = false;
        t->busy = false;
        /* a bottom screen already at its own low rate (bottom_fps) gives up no more frames when the
           card is behind, only when the ring is nearly full: it costs little, and 5 fps would become 2 */
        const bool lowBottom = sc == second && bottomFps < fpsNow;
        if (g_paced)
        {
            bool take;
#if REC_OLD30 == 2
            if (g_replay && g_guard216.homeUntil && g_guard216.homeUntil > Ticks() && !modeChanged &&
                t->lastFrameUs && frameUs - t->lastFrameUs < (sc == second ? 120000u : 60000u)) {
                ++g_guard216.homeSkips;
                ++g_throttled;
                continue;
            }
            if (g_captureBudget.monitor && !modeChanged && t->lastFrameUs) {
                u32 busy = 0, oldest = 0;
                for (int screen = 0; screen < 2; ++screen) {
                    for (u32 i = 0; i < g_slotCount[screen]; ++i) {
                        const Slot *s = &g_slots[screen * MAX_SLOTS + i];
                        if (!__atomic_load_n(&s->state, __ATOMIC_ACQUIRE)) continue;
                        ++busy;
                        const u32 age = pending_age((u32)nowUs, s->timeUs);
                        if (age > oldest) oldest = age;
                    }
                }
                const bool touch = sc && g_captureBudget.metro && nowUs < g_budget.inputUntil &&
                                   busy < 2 && oldest < 45000 && frameUs - t->lastFrameUs >= 60000;
                if (!touch && defer_capture(&g_captureBudget, nowUs, frameUs - t->lastFrameUs, sc, busy, oldest)) {
                    ++g_throttled;
                    continue;
                }
            }
            if (sc == 1 && fps == 30 && !lowBottom &&
                (g_mapPlay || g_captureBudget.replayPair || (g_smashPair && g_map.protect))) {
                take = !t->lastFrameUs || play_take(&g_map, frameUs - t->lastFrameUs,
                    fill / (g_ringSize / 100u), g_cardCap, g_paceCut,
                    __atomic_load_n(&g_secondRepeats, __ATOMIC_RELAXED), g_smashPair);
                if (take && g_mapPlay && t->lastFrameUs) {
                    const u64 gap = frameUs - t->lastFrameUs;
                    const u32 wait = (u32)((nowUs - g_cardProgressUs) / 1000u);
                    const u32 top = BusySlots(0), bottom = BusySlots(1);
                    const bool input = nowUs < g_budget.inputUntil;
                    const bool yield = !modeChanged && g_captureBudget.replayPair &&
                                       replay_yield(top, bottom, gap, input);
                    const bool relief = !modeChanged && !yield && g_map.protect &&
                                        map_relief(g_map.low, gap, input || !g_inOn || !g_inHave);
                    g_replayYield += yield;
                    g_mapRelief += relief;
                    take = !yield && !relief &&
                           (modeChanged || !burst_bottom(&g_burst, nowUs, gap, input)) &&
                           !card_defer(&g_guard216, nowUs, gap, fill / KB, top, bottom, input) &&
                           play_extra(&g_budget, nowUs, gap,
                                __atomic_load_n(&g_secondRepeats, __ATOMIC_RELAXED)) &&
                           play_room(&g_budget, gap, fill / KB, wait, top, bottom);
                }
            } else
#endif
                take = lowBottom || PaceTake(sc);
#if REC_OLD30 == 2
            if (!sc && g_mapPlay && nowUs < g_burst.until && !modeChanged && t->lastFrameUs &&
                g_ringMirror && g_ringSize == PLG_RING_BYTES && !g_cfg.mic && !g_cfg.abTest) {
                take = burst_top(&g_burst, take, (RingFill() + KB - 1u) / KB,
                                 BusySlots(0), BusySlots(1), frameUs - t->lastFrameUs);
            }
#endif
            if (!take) {
                if (g_old30 || g_bottomDelta) g_paceSkips[sc]++;
                g_throttled++;
                continue;
            }
        }
        else if (fill > g_ringSize / 100u * THROTTLE_PCT)
        {
            /* SD behind (no random losses, no forced keyframes): with both screens the bottom drops
               to g_bottomKeep of its rate first and the top stays at full rate; the top halves only
               when the ring is nearly full, and the bottom pauses then. Before: the bottom paused at
               once (games played on it, New Love Plus+, stuttered: Reddit 2026-11-09), then both at
               half rate (the top lost ~5 fps in Mario Kart 7); the top went from ~19 to ~25 fps this
               way (O3DS 2026-11-09). A single recorded screen runs at half rate. */
            const bool hard = fill > g_ringSize / 100u * THROTTLE_HARD_PCT;
            const bool both = g_cfg.top && g_cfg.bottom;
            const bool skip = !both               ? ++t->throttleN % 2u != 0u
                              : sc == second && lowBottom ? hard
                              : sc == second      ? hard || (g_bottomKeep == 1u ? ++t->throttleN % 2u != 0u
                                                                        : ++t->throttleN % 3u == 0u)
                              : hard && ++t->throttleN % 2u != 0u;
            if (skip)
            {
                g_throttled++;
                continue;
            }
        }
        if (second_yields(sc == second, bothScreens, BusySlots(1 - second), nowUs - t->lastRealUs, second_gap_us(g_isNew3ds)))
        {
            g_bottomGap++;
            continue;   /* the main screen first, the second keeps 10 fps (New 3DS) or 5 (Old 3DS) */
        }
        /* busy: the swap stays pending, taken at the next chance (late, or once the screen has been
           still for STATIC_GAP_US): a game that stopped drawing kept an older picture in the video
           until its next swap (from the Yu edition, Yu08083/3ds-recorder, 2026-11-21) */
        const CapResult cap = Capture(sc, cur, fmt, stride, (u32)frameUs, isStatic, retry);
        if (cap == CAP_QUEUED)
        {
            t->lastRealUs = nowUs;
#if REC_OLD30 == 2
            if (sc == 1 && g_mapPlay && g_budget.half)
                g_budget.alternate = frameUs - t->lastFrameUs < 90000;
#endif
            t->lastFrameUs = frameUs;
        }
        else if (cap == CAP_BUSY && !isStatic)
            t->pend = t->busy = true;
    }
    g_lastPollUs = nowUs;
    if (g_old30)
        g_oldPolls++;
#if REC_OLD30 == 2
    if (g_compare) return POLL_REC_US;
#endif
    /* a game faster than the recording: every poll, so its swaps' times are known (late captures) */
    for (int sc = 0; sc < 2; sc++)
        if ((sc == 0 ? g_cfg.top : g_cfg.bottom) && g_track[sc].hasCap && g_track[sc].swapGapUs < FAST_SWAP_US)
            return POLL_REC_US;
    if (g_old30 && nowUs < g_fastUntil && !g_paceCut && fill < g_ringSize / 2 &&
        wakeUs > nowUs + POLL_REC_US)
    {
        g_extraPolls++;
        return POLL_REC_US;
    }
    const u64 after = TicksToUs64(Ticks() - g_recStartTick);
    const u32 nap = wakeUs > after + POLL_REC_US ? (u32)(wakeUs - after) : POLL_REC_US;
#if REC_OLD30 == 2
    if (g_mapPlay && nowUs < 2000000 && nap > 5000) return 5000;
    if (g_bgrPair && g_bottomDelta && nap > 8000) return 8000;
#endif
    return nap;
}
