/* main.c, part: priority boost, converter core probe, process watch, applet guard.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ priority boost */

static Thread g_writerThread, g_convThread, g_packThread;
static bool g_convOnGameCore;   /* Old 3DS: this recording's converter runs on core 0 at the lowest priority */
/* Old 3DS: which core encodes faster depends on the game. Side by side (O3DS 2026-11-17): MH4G 6
   frames a second on the game's core (115-190 ms a top frame in play: the game leaves it hardly
   idle), 28 on the system core; Kirby 12 against 23; Smash in the launcher plugin a little better
   on the game's core (13 / 9 against 19 / 16 ms a frame), as 0.9.14 found; but the probe
   (2026-11-18) gave Smash 142 frames in 3 s on the system core against 102, Ultra Moon 99 against
   5, so a recording begins on the system core. So each recording (and
   the replay buffer) measures: PROBE_US on one core, PROBE_US on the other, and keeps the one that
   stored more frames; again every PROBE_AGAIN_US, as a game's scenes change. The system core wins
   a near tie: a light scene (a menu) measures both cores alike, and the next recording in that
   program starts on the probe's verdict, so a tie given to the game's core put a whole MH4G
   recording there when the fight began (O3DS 2026-11-19: 116 / 111 in the buffer, then 39 frames
   in 3 s on the game's core, 12 fps). The game's core only when it stores clearly more. */
#define PROBE_WAIT_US  2000000ull    /* after the start: the first frames (key frames) are not typical */
#define PROBE_BOOST_US 9000000ull    /* or until the system core is boosted (PRIO_BOOST_AFTER_US): as it will run */
#define PROBE_SETTLE_US 500000ull    /* after a switch: the backlog and the pacer of the first core go first */
#define PROBE_US       3000000ull
#define PROBE_AGAIN_US 90000000ull
#define PROBE_IDLE_US  10000000ull   /* too few frames in both (a pause, HOME): again this soon */
#if REC_OLD30 == 2
static bool g_cachedCore;
#endif
static u32 g_probeStep;     /* 0 off; 1 the first window is due; 2 in the first; 3 settling; 4 in the second */
static u64 g_probeStart;    /* the recording's start (PROBE_BOOST_US) */
static u64 g_probeAt;       /* the next step's tick */
static u32 g_probeFrames;   /* stored frames when the window began */
static u32 g_probeA;        /* frames in the first window */
static u32 g_probeFrom;     /* the converter (index) of the first window */
static u32 g_probePace;     /* the pacer's cut when the first window began */
static u32 g_probeBest = 0xFFFFFFFFu;   /* the last result (index), for g_probePid; none yet */
static u32 g_probePid;      /* the application it was measured in */
static bool g_probeSaid;    /* this recording's first verdict was logged (also when it keeps the core) */
static u32 g_convLogged = 0xFFFFFFFFu;  /* the converter last logged: a line only when it changes */

static u32 ApplicationPid(void);
static u64 ApplicationTid(void);
static void CoresLoad(void);
static int CoresFind(u64 tid);
static void CoresNote(u64 tid, bool gameCore);
static void CoresFlush(void);
/*
 * Old 3DS: the probe's verdict per game, kept on the SD (CORES_FS), so the next start of that game
 * (a recording or the replay buffer, after a reboot too) begins on its faster core at once. Before,
 * only the running module knew it, by process id: Mario Kart 7's replay buffer ran its first ~15 s
 * on the system core (54 frames in 3 s against 151 on the game's) and a clip of them stuttered at
 * ~15 fps (O3DS 2026-11-30). Written when a recording stops, never while frames are taken.
 */
#define CORES_FS   DIR_FS "/.cores"
#define CORES_MAX  32u
typedef struct { u32 tidLow; u8 gameCore; u8 pad[3]; } CoreMemo;
static CoreMemo g_cores[CORES_MAX];
static u32 g_coresN;
static bool g_coresDirty, g_coresLoaded;


/*
 * A test (axi_qos in config.ini, nothing by default): the FCRAM bus's quality of service through GSP
 * (SetAxiConfigQoSMode, 0x00100040: bits 2-0 the tidemark, 15-8 the masters let past it; 3dbrew
 * guesses ARM11, ARM9, GPU, DSP, CDMA, CSND, AHB). The converter encodes a frame in 5.5 ms on a quiet
 * console and in 10-18 ms beside a game, which shares FCRAM with the GPU; this measures whether the
 * bus's order changes that (the "encode avg" lines) and what it costs the game (the "pace" line's
 * swaps a second). The setting is the whole console's and stays until a reboot: there is no reading
 * it back, so nothing is put back.
 */
static void AxiQos(void)
{
    if (g_cfg.axiQos < 0)
        return;
    Handle h = 0;
    Result rc = srvGetServiceHandle(&h, "gsp::Gpu");
    if (R_SUCCEEDED(rc))
    {
        u32 *cmd = getThreadCommandBuffer();
        cmd[0] = IPC_MakeHeader(0x10, 1, 0);
        cmd[1] = (u32)g_cfg.axiQos;
        rc = svcSendSyncRequest(h);
        if (R_SUCCEEDED(rc))
            rc = (Result)cmd[1];
        svcCloseHandle(h);
    }
    Log("axi_qos %04lX (a test, the whole console's until a reboot): rc %08lX", (u32)g_cfg.axiQos, (u32)rc);
}

static void ConvUse(u32 idx, const char *why)
{
    if (idx >= g_convCount)
        return;
    if (idx != g_convActive)
    {
#if REC_OLD30 == 2
        if (g_recording && g_old30) ++g_coreChanges;
#endif
        g_convActive = idx;
        g_convThread = g_convThreads[idx];
        g_convOnGameCore = g_convCores[idx] == 0;
        /* the game's core: always the lowest priority; the system core: as SetBoost has it */
        const bool sys = g_convCores[idx] == 1;
        svcSetThreadPriority(threadGetHandle(g_convThread), sys && g_boosted ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
        if (g_packThread)   /* the packer (system core) as SetBoost has it with this converter */
            svcSetThreadPriority(threadGetHandle(g_packThread), sys && g_boosted ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
    }
    if (why && idx != g_convLogged)
    {
        g_convLogged = idx;
        Log("converter on core %ld%s: %s", g_convCores[idx], g_convCores[idx] == 0 ? " (the game's, lowest priority)" : "", why);
    }
}

/* Old 3DS, a recording or the buffer starts: the converter to begin with (index). */
static u32 ConvProbeBegin(void)
{
    g_probeStep = 0;
    if (g_isNew3ds || g_convCount < 2)
        return 0;
    if (g_cfg.o3dsCore >= 0)
        return g_cfg.o3dsCore == 0 ? 1u : 0u;   /* forced (o3ds_core=): no probe */
    const u32 pid = ApplicationPid();
    /* the system core to begin with: it won in every game measured (Smash and Ultra Moon in the
       launcher plugin too); the game's core only after a probe chose it in this program, or in an
       earlier start of this game (CORES_FS): then the first probe waits a full PROBE_AGAIN_US */
    if (!g_coresLoaded && g_sd)
        CoresLoad();
    const u32 gameIdx = g_convCores[0] == 0 ? 0u : 1u;
    const int known = CoresFind(ApplicationTid());
    u32 idx = 0u;
    if (pid && pid == g_probePid && g_probeBest < 2)
        idx = g_probeBest;
    else if (known >= 0)
        idx = known ? gameIdx : gameIdx ^ 1u;
#if REC_OLD30 == 2
    g_cachedCore = known >= 0 || (pid && pid == g_probePid && g_probeBest < 2);
#endif
    g_probeSaid = false;
    g_probeStep = 1;
    g_probeStart = Ticks();
    g_probeAt = g_probeStart + (known >= 0 ? PROBE_AGAIN_US : PROBE_WAIT_US) * (SYSCLOCK_ARM11 / 1000000u);
    if (known >= 0 && !(pid && pid == g_probePid))
        Log("converter: this game was measured before (%s): on core %ld", CORES_FS, g_convCores[idx]);
    return idx;
}

#if REC_OLD30 == 2
static PaceScore g_scoreStart, g_scoreFirst;
static u64 g_healthDue, g_probeCooldown;
static u32 g_healthLate, g_health50, g_healthBacklog, g_probe50;
static u64 g_firstCheck;
static u32 g_healthFrames[2], g_healthSwaps[2], g_poorWindows;
static u32 ProbeLate(void)
{
    return g_guard216.overruns;
}
static void PaceWatchBegin(void)
{
    g_probeStart = g_recStartTick;
    g_healthDue = g_probeStart + 3ull * SYSCLOCK_ARM11;
    g_probeCooldown = g_probeStart + (g_captureBudget.metro ? 6ull : 9ull) * SYSCLOCK_ARM11;
    g_healthLate = g_health50 = g_healthBacklog = 0;
    g_poorWindows = 0;
    for (int i = 0; i < 2; ++i)
        g_healthFrames[i] = g_healthSwaps[i] = 0;
    /* A known core keeps its place until a sustained shortfall. Unknown
       games still go through the original two-core measurement. */
    g_probeAt = g_cachedCore ? U64_MAX : g_probeCooldown;
}

static void PaceWatch(u64 now)
{
    if (now < g_healthDue) return;
    g_healthDue = now + 3ull * SYSCLOCK_ARM11;
    bool slow = false;
    for (int i = 0; i < 2; ++i)
    {
        const u32 swaps = g_track[i].swaps;
        const u32 frames = i ? g_shared.framesBot : g_shared.framesTop;
        const u32 changes = swaps - g_healthSwaps[i], stored = frames - g_healthFrames[i];
        if (!g_captureBudget.metro || i == 0)
            slow |= pace_shortfall(changes, stored);
        if (g_captureBudget.metro && !i && !g_convOnGameCore && changes >= 86 && stored < 85)
            slow = true;
        g_healthSwaps[i] = swaps;
        g_healthFrames[i] = frames;
    }
    const bool review = pace_review(slow, g_compare && !g_trialComplete, ProbeLate() - g_healthLate,
                                    g_late50 - g_health50, g_paceByBacklog - g_healthBacklog);
    g_healthLate = ProbeLate();
    g_health50 = g_late50;
    g_healthBacklog = g_paceByBacklog;
    if (g_probeStep != 1 || !review || RingFill() >= g_ringSize / 3)
        g_poorWindows = 0;
    else if (++g_poorWindows >= 2 && now >= g_probeCooldown && now < g_probeAt)
    {
        g_probeAt = now;
        g_poorWindows = 0;
        Log("pace30 sustained shortfall: checking both cores");
    }
}
static PaceScore ProbeScore(void)
{
    const int i = g_cfg.mainBottom ? 1 : 0;
    return (PaceScore){g_track[i].swaps, i ? g_shared.framesBot : g_shared.framesTop,
                       g_gap50[i], ProbeLate(), g_audioDropped + g_audioQueueFull};
}
static PaceScore ProbeDelta(void)
{
    const PaceScore s = ProbeScore();
    const PaceScore d = {s.swaps - g_scoreStart.swaps, s.main - g_scoreStart.main,
                         s.gaps - g_scoreStart.gaps, s.late - g_scoreStart.late, s.lost - g_scoreStart.lost};
    Log("pace30 core=%ld swaps=%lu primary=%lu gap50=%lu over12=%lu loss=%lu",
        g_convCores[g_convActive], d.swaps,d.main,d.gaps,d.late,d.lost);
    return d;
}
#endif

/* From the main loop while recording: the probe's next step when it is due. */
static void ConvProbeStep(void)
{
    if (!g_probeStep || g_isNew3ds) return;
    const u64 now = Ticks();
#if REC_OLD30 == 2
    /* A DSP backlog of ~156 ms with a mostly empty ring points to
       converter starvation. The owner finishes its current frame before
       the new worker can run. No persistent cache update or return probe. */
    if ((g_bottomDelta || (g_captureBudget.metro && g_old30)) && g_convOnGameCore && g_convCount == 2 && g_cfg.o3dsCore < 0 &&
        g_aq && RingFill() < g_ringSize / 3u) {
        const u32 tail = __atomic_load_n(&g_aqTail, __ATOMIC_ACQUIRE);
        const u32 queued = __atomic_load_n(&g_aqHead, __ATOMIC_ACQUIRE) - tail;
        if (queued >= 32u && queued <= g_aqCap) {
            g_probeStep = 0;
            ++g_guard216.emergency;
            ConvUse(g_convActive ^ 1u, "compact217 DSP backlog");
            LightEvent_Signal(&g_convEvent);
            return;
        }
    }
    if (g_old30) {
        PaceWatch(now);
        if (g_probeStep >= 2) {
            bool abortProbe = ProbeLate() - g_scoreStart.late > 4 || g_late50 != g_probe50;
            if (g_probeStep == 4 && now >= g_firstCheck && now < g_probeAt) {
                g_firstCheck = U64_MAX;
                abortProbe |= pace_abort(g_probeA, g_shared.framesTop + g_shared.framesBot - g_probeFrames,
                                         ProbeScore().lost - g_scoreStart.lost);
            }
            if (abortProbe) {
                if (g_probeStep >= 3) {
                    ConvUse(g_probeFrom, NULL);
                    g_paceCut = g_probePace;
                }
                g_probeStep = 1;
                g_probeAt = U64_MAX;
                Log("probe217 interrupted step, keeping core %ld", g_convCores[g_convActive]);
                return;
            }
        }
    }
#endif
    if (now < g_probeAt) return;
    const u64 window = PROBE_US * (SYSCLOCK_ARM11 / 1000000u);
    const u32 frames = g_shared.framesTop + g_shared.framesBot;
    if (g_probeStep == 1)
    {
        if (!g_boosted && now - g_probeStart < PROBE_BOOST_US * (SYSCLOCK_ARM11 / 1000000u))
            return;   /* the system core is measured as it runs: boosted */
#if REC_OLD30 == 2
        if (g_old30)
        {
            g_probe50 = g_late50;
            g_scoreStart = ProbeScore();
            g_probeCooldown = now + 45ull * SYSCLOCK_ARM11;
        }
#endif
        g_probeFrom = g_convActive;
        g_probePace = g_paceCut;
        g_probeFrames = frames;
        g_probeStep = 2;
        g_probeAt = now + window;
        return;
    }
    if (g_probeStep == 2)
    {
#if REC_OLD30 == 2
        if (g_old30) g_scoreFirst = ProbeDelta();
#endif
        g_probeA = frames - g_probeFrames;
        g_probeFrames = frames;
        ConvUse(g_probeFrom ^ 1u, NULL);
        g_paceCut = g_probePace;   /* the pacer as at the first window's start */
        g_probeStep = 3;
        g_probeAt = now + PROBE_SETTLE_US * (SYSCLOCK_ARM11 / 1000000u);
        return;
    }
    if (g_probeStep == 3)
    {
        g_probeFrames = frames;
#if REC_OLD30 == 2
        if (g_old30) {
            g_scoreStart = ProbeScore();
            g_firstCheck = now + SYSCLOCK_ARM11;
        }
#endif
        g_probeStep = 4;
        g_probeAt = now + window;
        return;
    }
    const u32 b = frames - g_probeFrames;
    g_probeStep = 1;
    if (g_probeA + b < 20u)   /* hardly anything drawn: no verdict, back to where it was */
    {
        ConvUse(g_probeFrom, NULL);
        g_probeAt = now + PROBE_IDLE_US * (SYSCLOCK_ARM11 / 1000000u);
        return;
    }
    const u32 game = g_convCores[g_probeFrom] == 0 ? g_probeA : b;   /* frames with each */
    const u32 sys = g_convCores[g_probeFrom] == 0 ? b : g_probeA;
    const u32 gameIdx = g_convCores[0] == 0 ? 0u : 1u;
    u32 best = game > sys + sys / 8u + 3u ? gameIdx : gameIdx ^ 1u;
#if REC_OLD30 == 2
    if (g_old30)
    {
        const PaceScore other = ProbeDelta();
        const PaceScore a = g_probeFrom == gameIdx ? g_scoreFirst : other;
        const PaceScore bsys = g_probeFrom == gameIdx ? other : g_scoreFirst;
        if (a.swaps < 45 || bsys.swaps < 45 || a.late > 4 || bsys.late > 4)
        {
            ConvUse(g_probeFrom, "pace30 inconclusive, keeping original core");
            g_paceCut = g_probePace;
            g_probeAt = U64_MAX;
            return;
        }
        /* On Metroid the secondary is deliberately capped. Prefer a
           stable primary even when total throughput is almost a tie. */
        if (g_captureBudget.metro && metro_gain(a.main, bsys.main, a.gaps, bsys.gaps) &&
            pace_game_wins(a, bsys))
            best = gameIdx;
        if (best == gameIdx && !pace_game_wins(a, bsys))
        {
            best = gameIdx ^ 1u;
            Log("pace30 protecting game cadence, system core");
        }
    }
#endif
    g_probeBest = best;
    g_probePid = ApplicationPid();
    CoresNote(ApplicationTid(), best == gameIdx);
    char why[96];
    snprintf(why, sizeof(why), "%lu frames in %u s on the system core, %lu on the game's", sys,
             (unsigned)(PROBE_US / 1000000u), game);
    if (!g_probeSaid)   /* the first verdict always, later ones only when the core changes */
    {
        g_probeSaid = true;
        g_convLogged = 0xFFFFFFFFu;
    }
    ConvUse(best, why);
    /* a clear winner (twice the frames): measured again 4x less often, the losing core's 3 s
       would show in a clip */
    const bool clear = sys > 2u * game || game > 2u * sys;
#if REC_OLD30 == 2
    /* Avoid an unnecessary switch during a healthy race. PaceWatch can
       still bring the next probe forward after sustained degradation. */
    if (g_old30)
    {
        g_probeAt = U64_MAX;
        return;
    }
#endif
    g_probeAt = now + (clear ? 4u : 1u) * PROBE_AGAIN_US * (SYSCLOCK_ARM11 / 1000000u);
}

static void SetBoost(bool on, const char *why)
{
    if (on == g_boosted || !g_writerThread || !g_convThread)
        return;
    g_boosted = on;
    /* on the game's core a boost would take time from the game itself: the converter stays lowest */
    /* only on the system core: on the game's core (Old 3DS) it would take the game's time, on core
       2 (New 3DS) nothing competes with the converter but a New 3DS game's own threads there */
    if (g_convCores[g_convActive] == 1)
    {
        svcSetThreadPriority(threadGetHandle(g_convThread), on ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
        if (g_packThread)   /* New 3DS: both on the system core */
            svcSetThreadPriority(threadGetHandle(g_packThread), on ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
    }
    svcSetThreadPriority(threadGetHandle(g_writerThread), on ? CONVERTER_PRIO_BOOST - 1 : CONVERTER_PRIO - 1);
    if (!g_replay)   /* the buffer runs for hours: the log's lines are for recordings */
        Log("priority %s (converter %02X): %s", on ? "boosted" : "normal", on ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO, why);
}

/* The running application's pid, 0 when none (HOME only, or an app closing / starting). Does
   not touch g_appPid, which belongs to the frame DMA. */
static u32 ApplicationPid(void)
{
    u32 pids[64];
    s32 n = 0;
    if (R_FAILED(svcGetProcessList(&n, pids, 64)))
        return 0;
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
            return pids[i];
    }
    return 0;
}

/* Four times a second: every process that comes or goes (applets, applications, HOME Menu) with
   the SYSTEM memory left, that memory running low, and whether an applet is in the recorder's way
   (appletguard.h: g_appletUp). While one runs, its memory is logged as it moves. */
/* A recording the recorder pauses by itself (an applet, the lid, HOME in an extended-memory game)
   and then goes on with in a new file: that file is a continuation of the session's first one. On
   saving it, "<its stem>.join" goes next to it naming that first file, and the app joins them
   (prep/include/join.h). Only PauseStop / ResumeStart make that link: a recording the user starts or
   stops, one that goes on after the file limit, the replay buffer: never. */
#define JOIN_NAME_LEN 19u                 /* yyyymmdd_hhmmss.r3d */
static bool g_ownStart;     /* this recording was started by the hotkey or the app: it goes on from no other file */
static bool g_hotkeyStop;   /* StopRecording was asked for with the hotkey */
static char g_curRoot[JOIN_NAME_LEN + 1];   /* this recording continues that one ("": none) */
static char g_lastRoot[JOIN_NAME_LEN + 1];  /* the last recording saved: its session's first file */
static char g_pauseRoot[JOIN_NAME_LEN + 1]; /* paused by the recorder: the session to go on with */
static bool g_savedOk;                      /* the last StopRecording saved a recording file */
static bool g_resuming;                     /* the start under way is ResumeStart's */
/* RecFromReplay: the replay clip this recording goes on from (its .r3d name once the app made it one);
   the link then says "tight" and the app joins them a frame apart, not JOIN_GAP_US (join.h) */
static char g_clipRoot[JOIN_NAME_LEN + 1];
static bool g_curTight;

/* The programs this recording went through (r3d_games.h; the main loop's thread only). */
static R3dGame g_games[R3D_GAMES_MAX];
static u32 g_gamesN;
static u64 g_gameLast;   /* the last one that ran, for a replay clip saved right after it closed */

static void GameNote(u64 tid)
{
    if (!g_recording)
        return;
    if (tid)
        g_gameLast = tid;
    if (!g_replay)
        r3d_games_note(g_games, &g_gamesN, tid, (u32)TicksToUs64(Ticks() - g_recStartTick));
}

static AppletGuard g_guard;

/* New 3DS. Next to an applet it records nothing (the light profile has never run on one, and no
   New 3DS is at hand to try it): the recording is saved when the applet comes and goes on, joined,
   when it ends. Old 3DS: a light recording next to the applet, as tested (2026-11-16). */
static bool IsNew3ds(void)
{
    static int known = -1;
    if (known < 0)
    {
        s64 v = 0;
        svcGetSystemInfo(&v, 0x10000, 0x201);
        known = v != 0;
    }
    return known == 1;
}
static u64 g_appletTid;   /* the applet that runs (not HOME Menu), 0: none */
static bool g_appletUp;   /* an applet other than HOME Menu runs, or HOME Menu has ended */

static bool ProcessWatch(void)
{
    static u64 last;
    static u32 known[64];
    static u64 knownTid[64];
    static s32 knownN = -1;
    static bool homeSeen;
    /* Powering off / rebooting: nothing more. The system ends one process after another then, and
       this went on listing them and writing a line to the card for each; one power-off ended in a
       kernel panic in ptm (whose start brings the recorder up), O3DS 2026-11-16, cause not known.
       Before this watch the module was quiet then, through many power-offs. */
    static bool teardown;   /* the system is going down (a system module ended) */
    static u64 teardownAt;
    /* no power-off nor reboot 10 s after it: modules a New 3DS starts on demand ended, the
       watch (and the applet guard with it) goes on */
    if (teardown && !g_shutdownSeen && Ticks() - teardownAt > 10ull * SYSCLOCK_ARM11)
    {
        teardown = false;
        knownN = -1;
    }
    if (teardown || g_shutdownSeen || g_lidShut || Ticks() - last < SYSCLOCK_ARM11 / 4)
        return false;
    last = Ticks();
    /* no SYSTEM memory reading here (appletguard.h: the kernel panicked under it) */
    const char *const doing = !g_recording ? "not recording" : g_replay ? "the replay buffer runs" : "a recording runs";
    u32 pids[64];
    u64 tids[64] = { 0 };
    s32 n = 0;
    if (R_FAILED(svcGetProcessList(&n, pids, 64)))
        return false;
    for (s32 i = 0; i < n; i++)
    {
        s32 k = 0;
        while (k < knownN && known[k] != pids[i])
            k++;
        if (knownN >= 0 && k < knownN)
        {
            tids[i] = knownTid[k];
            continue;
        }
        s64 tid = 0;
        Handle h = 0;
        if (R_SUCCEEDED(svcOpenProcess(&h, pids[i])))
        {
            svcGetProcessInfo(&tid, h, 0x10001);
            svcCloseHandle(h);
        }
        tids[i] = (u64)tid;
    }
    /* A system module ends only when the system goes down (a power-off, the reboot after an
       extended-memory game, which comes with no notification to the recorder first). From then on
       nothing at all: no line to the card for each process ended, as this did until 2026-11-16 (a
       kernel panic in ptm at a power-off, an Arm9 svcBreak at the reboot after Smash, both with
       such lines being written; O3DS). Lines per process are not written at any time now. */
    /* "ro" (..3702) starts and ends with each application and applet: 26 times in a day's logs (Old
       3DS), where no other system module ever ended but while the system went down, and then ~20
       of them within 2 s. A New 3DS starts some on demand (mvd for video): one alone ending is not
       taken for it; two within 3 s are. */
    static u64 endedAt;
    static u32 endedN;
    for (s32 k = 0; k < knownN; k++)
    {
        s32 i = 0;
        while (i < n && pids[i] != known[k])
            i++;
        if (i == n && (u32)(knownTid[k] >> 32) == 0x00040130u && knownTid[k] != 0x0004013000003702ull)
        {
            if (!endedN || Ticks() - endedAt > 3ull * SYSCLOCK_ARM11)
            {
                endedN = 0;
                endedAt = Ticks();
            }
            if (++endedN >= 2)
            {
                teardown = true;
                teardownAt = Ticks();
                return false;
            }
        }
    }
    memcpy(known, pids, sizeof(known));
    memcpy(knownTid, tids, sizeof(knownTid));
    knownN = n;
    bool home = false, applet = false;
    g_irPid = 0;
    g_irTid = 0;
    u64 appletTid = 0;   /* which one: a New 3DS hung with an applet open after HOME, 2026-11-22, unnamed */
    for (s32 i = 0; i < n; i++)
    {
        home = home || ag_is_home(tids[i]);
        if (pids[i] != g_ownPid && IsAppTitle(tids[i])) {
            g_irPid = pids[i];
            g_irTid = tids[i];
        }
        if (ag_is_applet(tids[i]) && !ag_is_home(tids[i]))
        {
            applet = true;
            if (!appletTid)
                appletTid = tids[i];
        }
    }
    g_appletTid = appletTid;
    GameNote(g_irTid);
    homeSeen = homeSeen || home;
    const bool up = applet || (homeSeen && !home);
    if (up != g_appletUp && up && applet)
        Log("applet running (title %016llX); %s", appletTid, doing);
    else if (up != g_appletUp)
        Log("applet %s; %s", up ? "coming (HOME Menu ended)" : "gone, HOME Menu back", doing);
    g_appletUp = up;
    return true;
}

/* The applet guard's actions (appletguard.h), from the main loop. */
static bool StartRecording(void);
static void StopRecording(const char *why, bool releaseFirst);

/* The recorder pauses a recording by itself: saved now; the one ResumeStart makes later is joined
   to this session's first file (g_curRoot). The replay buffer is only stopped. */
static void PauseStop(const char *why, bool releaseFirst)
{
    const bool rec = g_recording && !g_replay;
    StopRecording(why, releaseFirst);
    if (rec && g_savedOk)
        memcpy(g_pauseRoot, g_lastRoot, sizeof(g_pauseRoot));
    else if (rec)
        g_pauseRoot[0] = 0;   /* not saved: whatever comes next stands alone */
}

/* The recorder goes on after its own pause (PauseStop). */
static bool ResumeStart(void)
{
    g_resuming = true;
    const bool ok = StartRecording();
    g_resuming = false;
    return ok;
}

/* After each ProcessWatch look (4 a second), not on every pass of the main loop. */
static void AppletGuardStep(bool lidClosed)
{
    static u64 freeAt;
    static u32 freeKb = AG_FREE_UNKNOWN;
    if (g_shutdownSeen)
        return;
    const bool rec = g_recording && !g_inPlg;
    /* SYSTEM free only for a light recording next to a running applet, once a second */
    if (!ag_wants_free(&g_guard))
        freeKb = AG_FREE_UNKNOWN;
    else if (Ticks() - freeAt >= SYSCLOCK_ARM11)
    {
        freeAt = Ticks();
        freeKb = osGetMemRegionFree(MEMREGION_SYSTEM) / KB;
    }
    const AgAction a = ag_step(&g_guard, g_appletUp, rec, g_replay, freeKb, Ticks(), SYSCLOCK_ARM11 / 1000000u);
    if (a != AG_DO_NOTHING)
        freeKb = AG_FREE_UNKNOWN;   /* read again after the change */
    switch (a)
    {
    case AG_DO_NOTHING:
        break;
    case AG_DO_RELEASE:
        Log("an applet comes: the %s gives its memory back", g_replay ? "replay buffer" : "recording");
        if (g_replay)
            StopRecording("an applet comes: its memory given back", false);
        else
            PauseStop("an applet comes: its memory given back", true);
        break;
    case AG_DO_STOP:
        Log("the applet wants more memory (SYSTEM free under %u KB): nothing recorded until it ends", AG_LOW_KB);
        PauseStop("the applet wants more memory", true);
        break;
    case AG_DO_RESTART_NORMAL:
        PauseStop("the applet has ended: the normal profile again", false);
        /* fall through */
    case AG_DO_START_LITE:
    case AG_DO_START_NORMAL:
        if (a == AG_DO_START_LITE && IsNew3ds())
        {
            Log("New 3DS: nothing recorded next to the applet; the recording goes on after it");
            ag_start_failed(&g_guard, true);
            break;
        }
        if (g_recording || lidClosed || !ResumeStart())
        {
            Log("the recording does not go on %s (%s)", a == AG_DO_START_LITE ? "next to the applet" : "after the applet",
                g_recording ? "one runs" : lidClosed ? "the lid is closed" : "no start");
            ag_start_failed(&g_guard, g_appletUp);
        }
        else
            Log("the recording goes on %s", a == AG_DO_START_LITE ? "next to the applet, light profile" : "after the applet");
        break;
    }
}

/* Twice a second while recording: boost once the same application has run PRIO_BOOST_AFTER_US,
   drop back as soon as it is gone or another one starts (launches happen at low priority). */
static const char *CpuState(void);
static void CpuBoost(bool on);

static u32 g_frontPid;   /* the application that runs now, 0: none (HOME alone); UpdateBoost while recording, the main loop when idle */

/* A program that has just started is left alone (front.h): no replay buffer and no change of the
   processor's speed while it loads. */
static FrontApp g_front;

static bool FrontQuiet(void)
{
    return front_quiet(&g_front, Ticks(), LAUNCH_QUIET_US * (SYSCLOCK_ARM11 / 1000000u));
}

static void UpdateBoost(void)
{
    static u64 lastCheck, since;
    static u32 pid;
    const u64 now = Ticks();
    const u64 recUs = TicksToUs64(now - g_recStartTick);
    const bool appDrawing = g_appSwapSeen && recUs - g_appSwapUs < BOOST_APP_IDLE_US;
    if (g_boosted && !appDrawing)
    {
        SetBoost(false, "the application stopped drawing (HOME, an applet, a pause)");
        return;
    }
    if (TicksToUs(now - lastCheck) < 500000u)
        return;
    lastCheck = now;
    const u32 p = ApplicationPid();
    g_frontPid = p;
    front_note(&g_front, p, now);
    if (p != pid)
    {
        /* which program is in front during the recording (drops and speed depend on it) */
        s64 tid = 0;
        Handle h = 0;
        if (p && R_SUCCEEDED(svcOpenProcess(&h, p)))
        {
            svcGetProcessInfo(&tid, h, 0x10001);
            svcCloseHandle(h);
        }
        if (g_replay)
            ;
        else if (p)
            Log("program in front: pid %lu title %016llX at %lu s (%s)", p, (u64)tid,
                (u32)(TicksToUs64(now - g_recStartTick) / 1000000u), CpuState());
        else
            Log("program in front: none (HOME) at %lu s", (u32)(TicksToUs64(now - g_recStartTick) / 1000000u));
        pid = p;
        since = now;
        SetBoost(false, "another application or none");
        return;
    }
    /* launch_hold: not while the program still loads (its frames are not even read then) */
    if (p && appDrawing && now - since >= (u64)PRIO_BOOST_AFTER_US * (SYSCLOCK_ARM11 / 1000000u) && /* 64-bit: apps run for hours */
        !(LaunchHold() && FrontQuiet()))
        SetBoost(true, "an application has been running 8 s and draws");
}
