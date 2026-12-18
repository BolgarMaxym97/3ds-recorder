/* First long Old recording only. The hotkey controls run outside the file.
   Sample the same PDC registers and polling gaps as during capture. */
typedef struct {
    u32 ms, swaps[2], frames[2], gaps[2], stalls[2], enc[2], late, polls, kb, sent, busy,
        loss, dsp, pairs, drops, skips, quiet, guard;
} PaceSample;
static PaceSample g_ps;
static bool g_trialComplete, g_compare, g_adapt, g_protect;
static u32 g_refHz, g_pollLate, g_swStall[2], g_guardSkips, g_peakFill, g_peakWait;
static u32 g_trialWindow, g_slowWindows;
static u64 g_trialDue, g_speedAt;
static u32 g_speedSwaps, g_speedLate, g_badSpeed, g_minHz, g_goodSamples;

/* Two consecutive slow seconds in a near-60 scene shed secondary work.
   Reject delayed polling, menus and lower-refresh scenes as evidence. */
static void PaceSpeed(u64 nowUs)
{
    const u32 ms = (u32)((nowUs - g_speedAt)/1000);
    const u32 swaps = g_track[g_cfg.mainBottom ? 1 : 0].swaps;
    const u32 hz = ((swaps - g_speedSwaps)*1000 + ms/2)/ms;
    if (g_speedAt && ms <= 1100 && g_pollLate == g_speedLate)
    {
        if (hz < g_minHz) g_minHz = hz;
        ++g_goodSamples;
        if (g_refHz >= 55 && hz >= 45 && hz*100 < g_refHz*95)
        {
            if (++g_badSpeed >= 2) g_protect = true;
        }
        else
        {
            g_badSpeed = 0;
            if (hz < 45 || hz*100 >= g_refHz*98) g_protect = false;
        }
    }
    else g_badSpeed = 0;
    g_speedAt = nowUs;
    g_speedSwaps = swaps;
    g_speedLate = g_pollLate;
}
static char g_trialMode;
static void PaceRecheck(void);

static void TrialStart(void)
{
    g_trialMode = 'A';
    g_speedAt = g_badSpeed = g_goodSamples = 0;
    g_minHz = 999;
    g_compare = g_old30 && !g_trialComplete;
    g_trialWindow = g_slowWindows = g_pollLate = g_guardSkips = g_peakFill = g_peakWait = 0;
    g_swStall[0] = g_swStall[1] = 0;
    g_protect = g_adapt = false;
    g_trialDue = g_old30 ? 17000000ull : 0;
    g_ps = (PaceSample){0};
}

static void TrialStep(u64 nowUs)
{
    const PaceSample s = {
        .ms = nowUs / 1000, .swaps = {g_track[0].swaps,g_track[1].swaps},
        .frames = {g_shared.framesTop,g_shared.framesBot}, .gaps = {g_gap50[0],g_gap50[1]},
        .stalls = {g_swStall[0],g_swStall[1]}, .late = g_pollLate, .polls = g_oldPolls,
        .enc = {(u32)g_encodeSumUs[0],(u32)g_encodeSumUs[1]},
        .kb = __atomic_load_n(&g_w,__ATOMIC_ACQUIRE)/KB, .sent = __atomic_load_n(&g_r,__ATOMIC_ACQUIRE)/KB,
        .busy = g_sdBusyMs, .pairs = g_pairs, .loss = g_audioDropped + g_audioQueueFull,
        .dsp = g_dspHoles, .drops = g_dropped, .skips = g_throttled, .quiet = g_stillSkips, .guard = g_guardSkips
    };
#define DELTA(f) (s.f - g_ps.f)
    const int main = g_cfg.mainBottom ? 1 : 0;
    const u32 ms = DELTA(ms);
    const u32 hz = (DELTA(swaps[main])*1000 + ms/2)/ms;
    Log("pace30 %lu %s end=%lu ms=%lu core=%ld swaps=%lu/%lu frames=%lu/%lu gap50=%lu/%lu "
        "stall25=%lu/%lu late12=%lu polls=%lu encUs=%lu/%lu KB=%lu sdKB=%lu busyMs=%lu pair=%lu "
        "peakKB=%lu wait=%lu drops=%lu skip=%lu quiet=%lu guard=%lu loss=%lu dsp12=%lu protect=%u minHz=%lu samples=%lu",
        g_trialWindow, !g_trialWindow ? "probe" : g_adapt ? "adaptive" : "stock",
        s.ms, ms, g_convCores[g_convActive], DELTA(swaps[0]),DELTA(swaps[1]),DELTA(frames[0]),DELTA(frames[1]),
        DELTA(gaps[0]),DELTA(gaps[1]),DELTA(stalls[0]),DELTA(stalls[1]),DELTA(late),DELTA(polls),
        DELTA(enc[0]),DELTA(enc[1]),DELTA(kb),DELTA(sent),DELTA(busy),DELTA(pairs),g_peakFill/KB,g_peakWait,
        DELTA(drops),DELTA(skips),DELTA(quiet),DELTA(guard),DELTA(loss),DELTA(dsp), (unsigned)g_protect,
        g_goodSamples ? g_minHz : 0ul, g_goodSamples);
    g_minHz = 999;
    g_goodSamples = 0;
    const bool behind = hz >= 29 && DELTA(frames[main])*1000 < 25*ms &&
                        g_peakWait >= 3 && g_peakFill < g_ringSize/3;
    g_slowWindows = behind ? g_slowWindows + 1 : 0;
    if (g_slowWindows >= 2 && (!g_compare || g_trialWindow >= 4))
    {
        PaceRecheck();
        g_slowWindows = 0;
    }
#undef DELTA
    g_peakWait = g_peakFill = 0;
    g_ps = s;
    ++g_trialWindow;
    /* Stock, adaptive, adaptive, stock. Then leave the adaptive budget on. */
    g_adapt = !g_compare || (g_trialWindow != 1 && g_trialWindow != 4);
    g_pairOn = g_adapt;
    if (g_compare && g_trialWindow == 5)
    {
        g_trialComplete = true;
        Log("pace30 comparison complete, adaptive on");
    }
    g_trialDue = nowUs + (g_trialWindow <= 12 ? 10000000ull : 30000000ull);
}
