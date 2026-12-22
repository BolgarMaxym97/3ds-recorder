/* Included from capture.c. Run only on the first eligible long recording
   of this module session. All changes stay in the capture scheduler. */
static bool g_trialComplete;
static char g_trialMode;
static u32 g_trialWindow;
static u64 g_trialDue;
typedef struct {
    u32 ms, swaps[2], frames[2], gaps[2], longGaps[2], skips[2], bytesKb;
    u32 slots, ring, drops, polls, fast, quiet, audio, audioGaps, torn, cut, steps;
} TrialSample;
static TrialSample g_trialPrev;

static void TrialStart(void)
{
    g_trialMode = 'A';
    g_trialWindow = 0;
    g_trialDue = 0;
    if (g_old30 && !g_trialComplete && g_cfg.top && g_cfg.bottom && !g_cfg.bottomFps && !g_cfg.audioDebug)
        g_trialDue = OLD30_WARM_MS * 1000u;
}

/* Snapshot cumulative counters instead of resetting any live producer.
   Keep the actual duration: a slow SD card can delay a boundary. */
static void TrialStep(u64 nowUs)
{
    const TrialSample s = {
        .ms = (u32)(nowUs / 1000), .swaps = {g_track[0].swaps, g_track[1].swaps},
        .frames = {g_shared.framesTop, g_shared.framesBot}, .gaps = {g_gap50[0], g_gap50[1]},
        .longGaps = {g_gap100[0], g_gap100[1]}, .skips = {g_paceSkips[0], g_paceSkips[1]},
        .bytesKb = (u32)(__atomic_load_n(&g_w, __ATOMIC_ACQUIRE) / KB),
        .slots = g_drops[DROP_NO_SLOT], .ring = g_drops[DROP_RING], .drops = g_dropped,
        .polls = g_oldPolls, .fast = g_extraPolls, .quiet = g_stillSkips,
        .audio = g_audioDropped + g_audioQueueFull, .audioGaps = g_audioGapsOver4ms,
        .torn = g_torn[0] + g_torn[1], .cut = (u32)g_paceCutSum, .steps = g_paceTicks,
    };
    if (g_trialWindow)
    {
#define DIFF(field) (s.field - g_trialPrev.field)
        Log("old30 window %lu %c ms=%lu swaps=%lu/%lu frames=%lu/%lu gap50=%lu/%lu gap100=%lu/%lu "
            "skip=%lu/%lu KB=%lu drops=%lu slots=%lu ring=%lu fill=%lu cut=%lu polls=%lu fast=%lu "
            "quiet=%lu audioLoss=%lu audioGap=%lu torn=%lu core=%ld",
            g_trialWindow, g_trialMode, DIFF(ms), DIFF(swaps[0]), DIFF(swaps[1]), DIFF(frames[0]), DIFF(frames[1]),
            DIFF(gaps[0]), DIFF(gaps[1]), DIFF(longGaps[0]), DIFF(longGaps[1]), DIFF(skips[0]), DIFF(skips[1]),
            DIFF(bytesKb), DIFF(drops), DIFF(slots), DIFF(ring), RingFill() / KB,
            DIFF(steps) ? DIFF(cut) / DIFF(steps) : 0u, DIFF(polls), DIFF(fast), DIFF(quiet),
            DIFF(audio), DIFF(audioGaps), DIFF(torn), g_convCores[g_convActive]);
#undef DIFF
    }
    else
        Log("old30 trial: A stock, B polling, C priority, D combined, E second 15, F second 10, main %s",
            g_cfg.mainBottom ? "bottom" : "top");
    g_trialPrev = s;
    g_fastUntil = 0;
    g_trialMode = old30_mode(g_trialWindow);
    if (g_trialWindow == OLD30_WINDOWS)
    {
        g_trialComplete = true;
        g_trialDue = 0;
        Log("old30 trial complete: stock capture restored");
    }
    else
    {
        g_trialWindow++;
        g_trialDue = nowUs + OLD30_WINDOW_MS * 1000u;
    }
}
