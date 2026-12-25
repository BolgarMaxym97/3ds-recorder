/* main.c, part: the prepared file and the replay buffer's files.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ prepared file */

/* Files made in advance grow in steps (FSFILE_SetSize), and the card serves nothing else during a
   step. Measured, to see what a step costs the writer when the replay buffer or a recording runs
   meanwhile (a 1.4 s block and a ring filled to 7.6 of 8 MB right after a clip was saved, Mario
   Kart 7, O3DS 2026-11-15; the cause was not known). */
enum { GROW_NEXT = 1, GROW_REPLAY = 2 };
static const char *const GROW_NAMES[3] = { "no file being made", "the next recording's file", "a replay file" };
static volatile u32 g_growing;         /* GROW_*: a step runs now */
static volatile u32 g_growLast;        /* GROW_*: the last step's file */
static volatile u32 g_growSteps;       /* steps finished so far */
typedef struct {
    u32 steps, ms, maxMs;              /* all steps */
    u32 busySteps, busyMs, busyMaxMs;  /* those with the buffer or a recording running */
    u32 waits;                         /* times a step waited for the ring to empty */
} GrowStat;

static Result GrowStep(Handle h, u64 size, u32 kind, GrowStat *st)
{
    const bool busy = g_recording;
    const u64 t0 = Ticks();
    g_growing = kind;
    const Result rc = FSFILE_SetSize(h, size);
    g_growLast = kind;
    g_growSteps++;
    g_growing = 0;
    const u32 ms = TicksToUs(Ticks() - t0) / 1000u;
    st->steps++;
    st->ms += ms;
    if (ms > st->maxMs)
        st->maxMs = ms;
    if (busy || g_recording)
    {
        st->busySteps++;
        st->busyMs += ms;
        if (ms > st->busyMaxMs)
            st->busyMaxMs = ms;
    }
    return rc;
}

/* After a recording or the buffer stops: what the files being made cost its writer. */
static void LogWriteGrow(void)
{
    Log("card and files being made: %lu blocks (%lu ms) written while one grew; the slowest block (%lu ms): %s",
        g_writeGrowBlocks, g_writeGrowMs, g_writeMaxMs, GROW_NAMES[g_writeMaxGrow < 3u ? g_writeMaxGrow : 0u]);
}

static void LogGrow(const char *what, u64 size, u32 stepMb, const GrowStat *st, u64 startTick)
{
    Log("%s: %llu MB in %lu steps of up to %lu MB, %lu ms in them (slowest %lu ms), %lu ms from start to end; "
        "%lu steps with the buffer or a recording running (%lu ms, slowest %lu ms), waited for the ring %lu times",
        what, size / MB, st->steps, stepMb, st->ms, st->maxMs, TicksToUs(Ticks() - startTick) / 1000u,
        st->busySteps, st->busyMs, st->busyMaxMs, st->waits);
}

/* Card work that can wait (the next recording's file) waits until this tick: a program being
   loaded from the card (a heavy game, or one the launcher reboots into) is not slowed down by it.
   Growing the 1 GB file at such a start took 12-17 s of the card, steps of up to 4 s (O3DS,
   2026-11-28). Set at the module's start and when a program starts. */
#define CARD_QUIET_US (45ull * 1000 * 1000)
static u64 g_quietUntil;
static u64 g_nextAfter; /* main loop only: defer speculative allocation after saving */
static bool CardQuiet(void)
{
    return Ticks() < __atomic_load_n(&g_quietUntil, __ATOMIC_ACQUIRE);
}
/* The replay buffer's two files (128 MB each, 2-5 s of the card for both) wait less: only while a
   program is new (LAUNCH_QUIET_US, as the buffer itself). With the 45 s of the 1 GB file the buffer
   started 50 s into every game after "record from Replay", which takes both files (O3DS 2026-12-22;
   12 s with the files there). HOME pressed, a program ended and the console's start hold them as
   long as the rest; the next program's start sets the shorter time. */
#define REPLAY_SOON_MAX (256ull * MB)   /* a longer Replay's bigger files keep the 45 s */
static u64 g_rpQuietUntil;
static bool ReplayCardQuiet(void)
{
    return Ticks() < __atomic_load_n(&g_rpQuietUntil, __ATOMIC_ACQUIRE);
}
static bool g_prepWanted;              /* PrepareNext asked; begun once the card is quiet */

static void CardQuietFor(u64 us)
{
    const u64 until = Ticks() + us * (SYSCLOCK_ARM11 / 1000000u);
    /* Only the main loop extends this deadline. The two workers read it on ARM32. */
    if (until > __atomic_load_n(&g_quietUntil, __ATOMIC_RELAXED))
        __atomic_store_n(&g_quietUntil, until, __ATOMIC_RELEASE);
    if (until > __atomic_load_n(&g_rpQuietUntil, __ATOMIC_RELAXED))
        __atomic_store_n(&g_rpQuietUntil, until, __ATOMIC_RELEASE);
}

/* A program has started (`sinceUs` ago): the next recording's file waits CARD_QUIET_US, the replay
   buffer's files until the buffer itself may start. */
static void CardQuietLaunch(u64 sinceUs)
{
    CardQuietFor(CARD_QUIET_US);
    if (ReplayBytesFor(g_cfg.replaySec) > REPLAY_SOON_MAX)
        return;
    __atomic_store_n(&g_rpQuietUntil, Ticks() + (LAUNCH_QUIET_US - sinceUs) * (SYSCLOCK_ARM11 / 1000000u),
                     __ATOMIC_RELEASE);
}

static u32 RingFill(void);
static bool g_recoveryPending; /* NEXT_FS contains an unsaved recording. */

#if REC_OLD30 == 2
static bool PanelFresh(void)
{
    return panel_fresh((u32)(Ticks() / (SYSCLOCK_ARM11 / 1000u)), g_shared.panelMs);
}
#endif

#if REC_OLD30 == 2
/* The next recording's file made while a game is in front (PrepareNextTick), not from the app's panel.
   2.2.0 made none there: a recording began with 16 MB and grew under the capture, and one growth took
   up to 7 s on some cards (Old 3DS: 23 frames a minute lost to a full ring, 5 in 2.1.0; field logs
   2026-12-23). */
static bool g_prepGame;            /* this worker is that one (main loop; set before the thread starts) */
static bool g_prepPanel;           /* ... begun with the app's panel on the screen: goes on only while it is */
static bool g_prepCancel;          /* Cancel pressed there: not begun again in this visit */
static bool g_prepMore;            /* it was stopped before the file had its size (read after the join) */
static u32  g_irPid;               /* (inputs.c) the application that runs, 0: none */
static bool g_appletUp;            /* (boost_watch.c) */
static u32  g_prepKeepMb, g_prepCapMb;
#define PREP_BUDGET_MS 15000u      /* a card this slow in SetSize: PREP_ENOUGH is enough */
#define PREP_ENOUGH    (256ull * MB)
/* Under the replay buffer less: on a nearly full card single steps took 2-3 s, the buffer lost up to
   47 frames, and a recording asked for during one began 2.9 s after its clip (O3DS 2026-12-23). A
   fast card makes the whole file within this; PREP_LEAST is what the buffer's own file would give. */
#define PREP_BUDGET_REPLAY_MS 5000u
#define PREP_LEAST     (128ull * MB)
static u32  g_prepSpentMs;         /* in SetSize for this file so far, over all its workers */

static Handle TakeLeftFile(u64 *size);
static Handle TakeReserve(Handle prepared, u64 *bytes, const char **how, u32 title);
static bool AppOnScreen(void);
static u32 AptActiveApplet(void);

/* What a step of PrepGameMain waits for. In a game: the card's quiet time. On the app's panel the
   beat of the panel itself, as PrepMain: the app is a program too, and its own start would hold the
   file for 45 s, longer than most visits (field logs 2026-12-24: 20% of Old 3DS recordings had a big
   file ready, 84% in 2.1.0). */
static bool PrepHold(void)
{
    return g_prepPanel ? !PanelFresh() : CardQuiet();
}

/* Goes on with the file already there (a spare, one left from before, one stopped earlier). Stops
   after the step under way when HOME is pressed, an applet comes, a program starts or ends, the lid
   closes or a recording starts; PrepareNextTick goes on later. */
static void PrepGameMain(void *arg)
{
    (void)arg;
    g_prepPaused = true;   /* the replay buffer's start does not wait for this worker: it gives way itself */
    g_prepMore = true;
    Handle h = g_prepFile;
    g_prepFile = 0;
    u64 left = 0;
    if (!h && !g_prepStop && (h = TakeLeftFile(&left)) != 0)
        g_prepReached = left;
    const FS_Path p = fsMakePath(PATH_ASCII, NEXT_FS);
    if (!h && !g_prepStop)
    {
        FSUSER_DeleteFile(g_sd, p);
        if (R_FAILED(FSUSER_OpenFile(&h, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
            h = 0;
        g_prepReached = 0;
    }
    if (h)
    {
        GrowStat st = { 0 };
        const u64 t0 = Ticks();
        const u32 from = (u32)(g_prepReached / MB);
        const bool sized = !g_prepStop;
        if (sized)
            g_prepSize = (u64)prep_target_mb(SdFreeMb(), from, g_prepKeepMb, g_prepCapMb) * MB;
        while (g_prepReached < g_prepSize && !g_prepStop && !PrepHold())
        {
            /* (written by this thread alone until it is joined) */
            if (g_recording ? g_prepSpentMs >= PREP_BUDGET_REPLAY_MS && g_prepReached >= PREP_LEAST
                            : g_prepSpentMs >= PREP_BUDGET_MS && g_prepReached >= PREP_ENOUGH)
            {
                g_prepSize = g_prepReached;
                break;
            }
            /* a recording has the card to itself, and the light profile's ring (768 KB) cannot wait
               out a step; the buffer's normal ring can, when it is nearly empty */
            if (g_recording && (g_lite || !g_replay))
                break;
            if (g_recording && g_ringSize && RingFill() > g_ringSize / 4u)
            {
                svcSleepThread(50ll * 1000 * 1000);
                continue;
            }
            const u64 step = (u64)(g_recording ? prep_step_mb(st.maxMs) : 16u) * MB;
            const u64 next = g_prepReached + step < g_prepSize ? g_prepReached + step : g_prepSize;
            const u32 before = st.ms;
            if (R_FAILED(GrowStep(h, next, GROW_NEXT, &st)))
            {
                g_prepSize = g_prepReached;   /* no room after all: this is the file */
                break;
            }
            g_prepReached = next;
            if (g_prepPanel)
                g_shared.prepMb = (u32)(next / MB);
            g_prepSpentMs += st.ms - before;
            /* the game's own reads get the card for at least as long as the step took */
            for (u32 rest = st.ms - before + 50u, i = 0; i < rest && i < 2000u && !g_prepStop; i += 50u)
                svcSleepThread(50ll * 1000 * 1000);
        }
        /* (a size of 0, a card with no room, is an answer too: not asked again every 2 s) */
        g_prepMore = !sized || g_prepReached < g_prepSize;
        if (st.steps)
        {
            Log("next recording's file: %lu MB before, %s", from, g_prepMore ? "stopped, goes on later" : "ready");
            LogGrow("next recording's file made", g_prepReached, 16u, &st, t0);
        }
        if (g_prepReached < 16ull * MB)
        {
            FSFILE_Close(h);
            h = 0;
            g_prepReached = 0;
            if (!g_shutdownSeen)   /* (an empty one would be in a spare's way: ReserveFrom's rename) */
                FSUSER_DeleteFile(g_sd, p);
        }
        g_prepFile = h;
    }
    else if (!g_prepStop)
        g_prepMore = false;   /* the card takes no file: not tried again until the next recording */
    g_prepPaused = false;
    g_prepDone = true;
}
#endif

static void PrepMain(void *arg)
{
    (void)arg;
#if REC_OLD30 == 2
    if (g_prepStop || !PanelFresh()) {
        g_prepDone = true;
        return;
    }
#endif
    const FS_Path p = fsMakePath(PATH_ASCII, NEXT_FS);
    FSUSER_DeleteFile(g_sd, p);
    Handle h = 0;
    g_prepReached = 0;
    if (R_SUCCEEDED(FSUSER_OpenFile(&h, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
    {
        GrowStat st = { 0 };
        const u64 t0 = Ticks();
        /* Keep a useful partial file. Yield between steps so a HOME/stop
           notification can prevent the next request without joining here. */
        while (g_prepReached < g_prepSize && !g_prepStop)
        {
#if REC_OLD30 == 2
            /* No resume on a stale beat, including a return from HOME. */
            if (!PanelFresh() || g_recording || g_powerOffQuiet) break;
#else
            while (CardQuiet() && !g_prepStop)   /* a program began loading: later */
            {
                g_prepPaused = true;   /* the replay buffer does not wait for it (main loop) */
                svcSleepThread(50ll * 1000 * 1000);
            }
            g_prepPaused = false;
            /* under the replay buffer: only while its ring in memory is nearly empty, as for the
               buffer's own files (ReplayPrepMain); a step keeps the card busy and the ring filled up */
            while (!g_prepStop && g_recording &&
                   (g_lite || !g_replay || (g_ringSize && RingFill() > g_ringSize / 4u)))
                svcSleepThread(50ll * 1000 * 1000);
            if (g_prepStop)
                break;
            if (CardQuiet())
                continue;
#endif
            /* A 4 MiB request cost as much as 16 MiB on the test SD.
               Keep the original ceiling for idle prep. No extra work
               after a stop request or while a capture needs the card. */
            const bool fixed = REC_OLD30 == 2 && st.maxMs >= 350 &&
                               !g_recording && !g_cfg.replay;
            const u64 step = (u64)(fixed ? 16u : prep_step_mb(st.maxMs)) * MB;
            const u64 next = g_prepReached + step < g_prepSize ? g_prepReached + step : g_prepSize;
            if (g_prepStop || R_FAILED(GrowStep(h, next, GROW_NEXT, &st)))
                break;
            g_prepReached = next;
#if REC_OLD30 == 2
            g_shared.prepMb = (u32)(next / MB);
#endif
            if (next < g_prepSize && !g_prepStop)
                svcSleepThread((st.maxMs >= 120 ? 50ll : 8ll) * 1000 * 1000);
        }
        LogGrow("next recording's file made", g_prepReached, 16u, &st, t0);
        if (g_prepReached < 16ull * MB)
        {
            FSFILE_Close(h);
            FSUSER_DeleteFile(g_sd, p);
            h = 0;
        }
    }
    g_prepPaused = false;
    g_prepFile = h;
    g_prepDone = true;
}

/* The lid is closed (the console sleeps): the card is left alone. Growing the next recording's file
   while the console went to sleep left it with a black screen on opening the lid (the green LED
   on, no wake), O3DS 2026-11-16; the same steps done before the sleep woke fine the day before. */
static bool g_lidShut;

/* ------------------------------------------------------------------ replay buffer's files */

#define REPLAY_FILE_BYTES (REPLAY_DATA_OFF + ReplayBytesFor(g_cfg.replaySec))
static const char *const REPLAY_FS[2] = { REC_PATH_REPLAY0, REC_PATH_REPLAY1 };
static volatile bool g_rpReady[2];     /* the file is there at its full size */
/* The replay buffer's file the recording took: the buffer's files are not made again while that
   game runs (made at once, 1 GB + 2 x 256 MB right after a light recording, Ultra Moon restarted,
   O3DS 2026-11-30); "an application has ended" clears it. */
static volatile bool g_rpHold;
/* The main thread briefly clears g_recording during a clip handoff.
   Do not let a paused replay allocator race the incoming recording. */
static bool g_clipSwitch;
static inline bool ClipSwitch(void) { return __atomic_load_n(&g_clipSwitch, __ATOMIC_ACQUIRE); }
static u32    g_rpCur;                 /* the one the buffer uses (next) */
static Thread g_rpThread;
static volatile bool g_rpStop, g_rpDone;
static volatile bool g_rpNoSpace;      /* the card has no room for them */
static u64    g_rpRetryTick;

static u32 RingFill(void);

#if REC_OLD30 == 2
static volatile bool g_rpPanel;
static bool ReserveRelease(void);
#endif

static bool ReplayWaitForCard(void)
{
#if REC_OLD30 == 2
    if (g_rpPanel && PanelFresh() && !g_recording && !g_shutdownSeen && !g_lidShut)
        return false;
#endif
    return ReplayCardQuiet();
}

static bool ReplayFileWhole(u32 i, u64 expected)
{
    Handle h = 0;
    u64 size = 0;
    if (R_FAILED(FSUSER_OpenFile(&h, g_sd, fsMakePath(PATH_ASCII, REPLAY_FS[i]), FS_OPEN_READ, 0)))
        return false;
    FSFILE_GetSize(h, &size);
    FSFILE_Close(h);
    return size == expected;
}

/* Megabytes the replay files still need on the card (0: both are there, or the buffer is off). */
static u32 ReplayMissingMb(void)
{
    u32 mb = 0;
    for (u32 i = 0; i < 2 && g_cfg.replay; i++)
        if (!g_rpReady[i])
            mb += (u32)(REPLAY_FILE_BYTES / MB) + 1u;
    return mb;
}

/* Makes the missing replay files, lowest priority. One may be made while the buffer records into
   the other (after a clip took a file away): in small steps, and only while the ring in memory is
   nearly empty, as each step keeps the card busy. */
static u64 g_rpTarget; /* immutable until the worker joins */
static void ReplayPrepMain(void *arg)
{
    (void)arg;
    for (u32 i = 0; i < 2 && !g_rpStop; i++)
    {
        if (g_rpReady[i])
            continue;
        if (ClipSwitch() || g_rpHold || ReplayWaitForCard() || g_lidShut || (g_recording && !g_replay))
            break;
        if (ReplayFileWhole(i, g_rpTarget))
        {
            g_rpReady[i] = true;
            continue;
        }
        const FS_Path p = fsMakePath(PATH_ASCII, REPLAY_FS[i]);
        if (ClipSwitch() || g_rpStop || g_rpHold || ReplayWaitForCard() || g_lidShut || (g_recording && !g_replay))
            break;
        FSUSER_DeleteFile(g_sd, p);
        u32 freeMb = SdFreeMb();
#if REC_OLD30 == 2
        if (freeMb < (u32)(g_rpTarget / MB) + 2 * MIN_SD_FREE_MB && ReserveRelease())
            freeMb = SdFreeMb();
#endif
        if (freeMb == UINT32_MAX || freeMb < (u32)(g_rpTarget / MB) + 2 * MIN_SD_FREE_MB)
        {
            g_rpNoSpace = true;
            break;
        }
        Handle h = 0;
        if (R_FAILED(FSUSER_OpenFile(&h, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
            break;
        u64 size = 0;
        GrowStat st = { 0 };
        const u64 t0 = Ticks();
        bool waiting = false;
        while (size < g_rpTarget && !g_rpStop && !g_rpHold)   /* (held: a game took a file, made after it) */
        {
            /* as PrepMain: a program loading from the card goes first; the lid closed: the card is
               left alone (the console may sleep) */
            if (ClipSwitch() || ReplayWaitForCard() || g_lidShut)
            {
                if (!waiting)
                    st.waits++;
                waiting = true;
                svcSleepThread(250 * 1000 * 1000);
                continue;
            }
            if (g_recording && (!g_replay || (g_ringSize && RingFill() > g_ringSize / 4u) ||
                                (g_lite && (!g_replay || g_rpReady[0] || g_rpReady[1]))))   /* (ReplayPrepare) */
            {
                if (!waiting)
                    st.waits++;
                waiting = true;
                svcSleepThread(50 * 1000 * 1000);
                continue;
            }
            waiting = false;
            const u64 next = size + REPLAY_STEP < g_rpTarget ? size + REPLAY_STEP : g_rpTarget;
            if (R_FAILED(GrowStep(h, next, GROW_REPLAY, &st)))
            {
                g_rpNoSpace = true;
                break;
            }
            size = next;
            svcSleepThread(20 * 1000 * 1000);
        }
        FSFILE_Close(h);
        LogGrow(i ? "replay file 1 made" : "replay file 0 made", size, (u32)(REPLAY_STEP / MB), &st, t0);
        if (size == g_rpTarget)
            g_rpReady[i] = true;
        else
            FSUSER_DeleteFile(g_sd, p);
    }
    g_rpDone = true;
}

/* Main loop: starts the thread above when a file is missing; reaps it when it is done. */
static void ReplayPrepare(void)
{
    if (g_rpThread)
    {
        if (!g_rpDone)
            return;
        threadJoin(g_rpThread, U64_MAX);
        threadFree(g_rpThread);
        g_rpThread = NULL;
    }
#if REC_OLD30 == 2
    if (g_prepThread) return;
#endif
    if (ReplayWaitForCard() || !g_cfg.replay || !g_sd || g_shutdownSeen || g_lidShut || (g_rpReady[0] && g_rpReady[1]) || g_rpHold)
        return;
    /* a recording runs and the buffer has a file for when it ends: the other one after it. Made
       next to a recording, a file's steps held the card for up to 2 s and cost it frames (Pokémon
       Ultra Moon, "waited for the ring 6 times", O3DS 2026-11-17). */
    if (g_recording && !g_replay)
        return;
    /* the light profile's buffer (ring 768 KB) cannot wait out the card either: a file made under
       it after a clip dropped 112 frames in 11 s (O3DS, 2026-11-30). It has the other file; the
       missing one is made once the game's capture stops. A light recording (not the buffer) makes
       none: one from the buffer may have taken the buffer's last file (TakeReplayFile). */
    if (g_recording && g_lite && (!g_replay || g_rpReady[0] || g_rpReady[1]))
        return;
    if (g_rpNoSpace && Ticks() - g_rpRetryTick < 30ull * SYSCLOCK_ARM11)
        return;   /* a full card: looked at again now and then (recordings get deleted) */
    g_rpRetryTick = Ticks();
#if REC_OLD30 == 2
    if (g_rpNoSpace && g_prepFile && !g_recording && !g_recoveryPending)
    {   /* Replay switched on with the next recording's file made already, on a card with room for one
           of them: the buffer is what was asked for (prep_target_mb then leaves its room free) */
        FSFILE_Close(g_prepFile);
        g_prepFile = 0;
        Log("replay files: no room, the next recording's file (%llu MB) gives its own", g_prepReached / MB);
        g_prepReached = 0;
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, NEXT_FS));
    }
#endif
    g_rpNoSpace = false;
    g_rpDone = false;
    g_rpStop = false;
    g_rpTarget = REPLAY_FILE_BYTES;
    g_rpThread = threadCreate(ReplayPrepMain, NULL, 8 * KB, 0x3F, 1, false);
}

/* Old 3DS, a game with extra memory: the buffer there is light and stops the making of its second
   file (above), and a recording from Replay needs that file. The buffer waits the 2-5 s for both (not
   for a longer Replay's bigger files). */
static bool ReplayFilesSoon(void)
{
    const u32 mode = OS_KernelConfig->app_memtype;
    return mode != 0 && mode < 6 && g_rpTarget <= REPLAY_DATA_OFF + REPLAY_SOON_MAX && g_rpThread && !g_rpDone && !ReplayWaitForCard();
}

/* The buffer was turned off (or the recorder is removed): its files go, the card gets 512 MB back. */
static void ReplayStopWorker(void)
{
    if (g_rpThread)
    {
        g_rpStop = true;
        threadJoin(g_rpThread, U64_MAX);
        threadFree(g_rpThread);
        g_rpThread = NULL;
    }
}

static void ReplayRemoveFiles(void)
{
    ReplayStopWorker();
    for (u32 i = 0; i < 2; i++)
    {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, REPLAY_FS[i]));
        g_rpReady[i] = false;
    }
    g_rpNoSpace = false;
}

/* Asks for the next recording's file; it is begun when the card is quiet (PrepareNextTick). */
static void PrepareNext(void)
{
    g_prepWanted = true;
}

static void PrepareNextNow(void)
{
    if (g_prepThread || g_prepFile || !g_sd || g_shutdownSeen || g_lidShut)
        return;
    const u32 freeMb = SdFreeMb();
    const u32 keep = 4 * MIN_SD_FREE_MB + ReplayMissingMb();   /* and room for the replay buffer's files */
    if (freeMb == UINT32_MAX || freeMb < (u32)(FIRST_ALLOC / MB) + keep)
        return;   /* nearly full card: do not reserve space in advance */
    u64 size = ((u64)(freeMb - keep) * MB) & ~(32ull * MB - 1);   /* leave 256 MB free */
    /* On nearly full cards avoid consuming the last GiB in idle time. */
    u64 target = freeMb < keep + 1536u ? PREP_ALLOC / 2 : PREP_ALLOC;
#if REC_OLD30 == 2
    if (target > 512ull * MB) target = 512ull * MB;
    if (!g_isNew3ds && !g_cfg.replay && OS_KernelConfig->app_memtype > 0 &&
        OS_KernelConfig->app_memtype < 6 && target > 240ull * MB)
        target = 240ull * MB;
#endif
    g_prepSize = size < target ? size : target;
    g_prepReached = 0;
    g_prepDone = false;
    g_prepStop = false;
    g_prepThread = threadCreate(PrepMain, NULL, 8 * KB, 0x3F, 1, false);
}

static Handle TakePrepared(void);

#if REC_OLD30 == 2
/* The worker is gone (joined) or never came. */
static void PrepGameEnd(void)
{
    if (g_prepPanel)
        g_shared.prepState = !g_prepFile ? PREP_IDLE : g_prepReached < g_prepSize ? PREP_PARTIAL : PREP_READY;
    g_prepGame = g_prepPanel = false;
}

/* From the main loop, a game in front or the app's panel: starts PrepGameMain. The card's free space and the file work
   are the worker's (the first free-space query can take long, and the replay buffer may be capturing);
   only a spare's rename is done here, never while anything records. */
static void PrepareNextGame(bool panel)
{
    if (g_prepThread || !g_sd || g_shutdownSeen || g_powerOffQuiet || g_lidShut)
        return;
    const u32 mode = OS_KernelConfig->app_memtype;
    const bool ext = mode != 0 && mode < 6;
    u64 bytes = 0;
    const char *how = "";
    if (!g_prepFile && !ext && !g_cfg.replay)
    {
        /* one left from before first, as a recording's start does: the spare is renamed over it */
        if (!(g_prepFile = TakeLeftFile(&bytes)))
        {
            FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, NEXT_FS));   /* (too small to use) */
            g_prepFile = TakeReserve(0, &bytes, &how, 0xfffffffeu);
        }
        if (g_prepFile)
            g_prepReached = bytes;
    }
    if (!g_prepFile)
        g_prepReached = 0;
    if (!g_prepReached)
        g_prepSpentMs = 0;
    g_prepKeepMb = 4 * MIN_SD_FREE_MB + ReplayMissingMb();
    g_prepCapMb = (u32)(PREP_ALLOC / MB) / (ext ? 2u : 1u);
    g_prepSize = 0;
    g_prepDone = false;
    g_prepStop = false;
    g_prepGame = true;
    g_prepPanel = panel;
    if (panel)   /* the app shows it, and leaves the card to it (its MP4s wait) */
    {
        g_shared.prepMb = (u32)(g_prepReached / MB);
        g_shared.prepState = PREP_WORKING;
    }
    g_prepThread = threadCreate(PrepGameMain, NULL, 8 * KB, 0x3F, 1, false);
    if (!g_prepThread)
        PrepGameEnd();
}

/* The replay buffer's own files come first: their maker waits for this worker (ReplayPrepare). */
static bool ReplayFilesFirst(void)
{
    return g_cfg.replay && !(g_rpReady[0] && g_rpReady[1]) && !g_rpNoSpace && !g_rpHold;
}

/* A game is what the user looks at: not HOME Menu (steps there made it stutter, O3DS 2026-12-20),
   not an applet, not this app. APT is asked now and then, and last. */
static bool GameInFront(void)
{
    static u64 askAt;
    if (!g_irPid || g_appletUp || AppOnScreen() || Ticks() < askAt)
        return false;
    const u32 active = AptActiveApplet();
    const bool game = active == 0x300u || !active;
    askAt = Ticks() + (game ? 2ull : 10ull) * SYSCLOCK_ARM11;   /* HOME Menu can stay open for hours */
    return game;   /* (0: APT did not answer; HOME pressed holds the card work anyway) */
}
#endif

#if REC_OLD30 == 2
/* The app's panel has been on the screen for a moment: long enough for PanelAuto to have begun its
   spares (3 s), and not a visit that only passes by. */
static bool PanelSettled(void)
{
    static u64 since;
    if (!PanelFresh() || !AppOnScreen() || g_inPlg || g_powerOffQuiet || g_lidShut)
    {
        since = 0;
        g_prepCancel = false;
        return false;
    }
    if (g_prepCancel)
        return false;
    if (!since)
        since = Ticks();
    return Ticks() - since >= 4ull * SYSCLOCK_ARM11;
}
#endif

/* From the main loop: the file asked for, once no program has started for a while (or on the app's
   panel). Never in HOME Menu. */
static void PrepareNextTick(void)
{
#if REC_OLD30 == 2
    if (g_prepThread)
    {
        if (!g_prepGame)
            return;   /* the panel's (PanelJob) */
        if (!g_prepDone)
        {
            if (g_prepPanel ? !PanelFresh() || ReplayFilesFirst()
                            : g_appletUp || AppOnScreen() || ReplayFilesFirst())
                g_prepStop = true;
            return;
        }
        const Handle h = TakePrepared();   /* ended: joined, the replay files' maker may run again */
        g_prepFile = h;
        g_prepWanted = g_prepMore;
        return;
    }
    const bool panel = PanelSettled();
#else
    const bool panel = false;
#endif
    if (g_recoveryPending || !g_prepWanted || Ticks() < g_nextAfter || (!panel && CardQuiet()))
        return;
    /* the light profile's ring (768 KB) cannot wait out the card: 1 GB grown under the replay
       buffer dropped 201 frames of 868 (Ultra Moon, O3DS, 2026-11-29). Its recordings do not use
       the file anyway; it is made once the game's capture stops. */
    if ((g_recording && g_lite) || g_rpHold)   /* (g_rpHold: TakeReplayFile) */
        return;
    /* a recording's file is NEXT_FS itself (one started before this file was begun makes its own):
       made over it, the recording lost its name (rename rc C92044FA, O3DS 2026-12-01). It is made
       once the recording stops. */
    if (g_recording && !g_replay)
        return;
#if REC_OLD30 == 2
    if (g_rpThread || ReplayFilesFirst() || (!panel && !GameInFront()))
        return;
    g_prepWanted = false;
    PrepareNextGame(panel);
#else
    g_prepWanted = false;
    PrepareNextNow();
#endif
}

/* The lid closes: a file being made stops growing at once (its step ends, ~50-100 ms); what it
   reached is kept for the next recording. The replay files' maker stops the same way. */
static void StopFileWork(void)
{
    if (g_prepThread)
    {
        const Handle h = TakePrepared();
        g_prepFile = h;   /* the size reached (TakePrepared deletes a file too small to use) */
        Log("lid closed: the next recording's file stops growing at %llu MB", g_prepReached / MB);
    }
    if (g_rpThread)
    {
        g_rpStop = true;
        threadJoin(g_rpThread, U64_MAX);
        threadFree(g_rpThread);
        g_rpThread = NULL;
        Log("lid closed: the replay file being made stops (made again later)");
    }
}

static Handle TakePrepared(void)
{
    if (g_prepThread)
    {
        g_prepStop = true;
        threadJoin(g_prepThread, U64_MAX);
        threadFree(g_prepThread);
        g_prepThread = NULL;
#if REC_OLD30 == 2
        PrepGameEnd();
#endif
    }
    const Handle h = g_prepFile;
    g_prepFile = 0;
    return h;
}

/* A recording from the replay buffer (RecFromReplay) gets its file and its cut-off info file before
   the buffer stops: the game is still captured meanwhile, so that card work is no part of the gap
   between the clip and the recording (89 ms for the info file, 0.9-2.5 s for a file made at the
   start in the light profile, O3DS 2026-11-30). */
static Handle      g_preFile, g_preInfo;
static u64         g_preSize;
static const char *g_preHow;

/* The next recording's file left on the card from before (made, then the module restarted into a
   game in the light profile, which makes none): used as it is. Deleting 1 GB took 0.9 s. */
static Handle TakeLeftFile(u64 *size)
{
    Handle h = 0;
    u64 got = 0;
    if (R_FAILED(FSUSER_OpenFile(&h, g_sd, fsMakePath(PATH_ASCII, NEXT_FS), FS_OPEN_WRITE, 0)))
        return 0;
    FSFILE_GetSize(h, &got);
    if (!reserve_partial(got, REC_OLD30 == 2 && !g_cfg.replay))
    {
        FSFILE_Close(h);   /* too small: StartRecordingAs makes one */
        return 0;
    }
    *size = got;
    return h;
}

/* The replay buffer's other file (not the one it records into), already made, becomes the
   recording's: a rename takes nothing. */
static Handle TakeReplayFile(u64 *size)
{
    const u32 i = g_rpCur ^ 1u;
    if (!g_rpReady[i])
        return 0;
    const FS_Path p = fsMakePath(PATH_ASCII, NEXT_FS);
    FSUSER_DeleteFile(g_sd, p);
    if (R_FAILED(FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, REPLAY_FS[i]), g_sd, p)))
        return 0;
    g_rpReady[i] = false;
    g_rpHold = g_lite;   /* light profile: not made again while that game runs (see g_rpHold); else as after any clip */
    Handle h = 0;
    if (R_FAILED(FSUSER_OpenFile(&h, g_sd, p, FS_OPEN_WRITE, 0)))
        return 0;
    u64 got = 0;
    FSFILE_GetSize(h, &got);
    *size = got;
    return h;
}

/* RecFromReplay, while the buffer still runs: the prepared file, else one left from before, else the
   buffer's other file; and the info file. */
static void PreTakeFiles(void)
{
    g_preSize = 0;
    g_preHow = " prepared";
    g_preFile = TakePrepared();
    if (g_preFile)
        g_preSize = g_prepReached;
#if REC_OLD30 == 2
    if (g_preFile && g_preSize < PREP_LEAST && !g_lite && g_rpReady[g_rpCur ^ 1u])
    {   /* only just begun: the buffer's other file is bigger (TakeReplayFile deletes this one) */
        FSFILE_Close(g_preFile);
        if ((g_preFile = TakeReplayFile(&g_preSize)) != 0)
            g_preHow = ", the replay buffer's";
    }
#endif
    if (!g_preFile && (g_preFile = TakeLeftFile(&g_preSize)) != 0)
        g_preHow = ", left from before";
    if (!g_preFile && (g_preFile = TakeReplayFile(&g_preSize)) != 0)
        g_preHow = ", the replay buffer's";
    const FS_Path pi = fsMakePath(PATH_ASCII, INFO_FS);
    FSUSER_DeleteFile(g_sd, pi);
    if (R_FAILED(FSUSER_OpenFile(&g_preInfo, g_sd, pi, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        g_preInfo = 0;
}

/* What the start did not take (it failed): the file stays the next recording's, the info file goes. */
static void PreTakeDrop(void)
{
    if (g_preFile && !g_prepFile)
    {
        g_prepFile = g_preFile;
        g_prepReached = g_preSize;
    }
    else if (g_preFile)
        FSFILE_Close(g_preFile);
    g_preFile = 0;
    if (g_preInfo)
    {
        FSFILE_Close(g_preInfo);
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, INFO_FS));
    }
    g_preInfo = 0;
}
