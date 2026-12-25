/* main.c, part: audio (DSP).
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ audio */

typedef struct {
    u32 timeUs;
    u32 region;
    u16 counter[2];         /* both regions' frame counters when the frame was taken */
    u16 pollGapUs;          /* longest gap between audio polls since the previous frame */
    u16 flags;              /* R3D_AUDIO_* */
    u32 pcm[AUDIO_FRAME];   /* L/R s16 pairs */
} AudioItem;

static AudioItem   *volatile g_aq;         /* NULL: no audio in this recording */
static volatile bool g_convInAudio;        /* converter inside DrainAudio (stop handshake) */
static volatile u32 g_aqHead, g_aqTail;    /* main thread produces, converter consumes */
static u32          g_audioLast[2][AUDIO_FRAME];   /* last frame queued, per region */
static u32          g_audioCur[2][AUDIO_FRAME];
static u32          g_audioPrev[2][AUDIO_FRAME];   /* previous poll's read */
static u32          g_audioPolls;                  /* polls in this recording / replay buffer (the wake-ups) */
static bool         g_audioActive[2];              /* region being written (frame not complete yet) */
static u64          g_audioStartTick[2];
static u32          g_audioQueueFull;
static u32          g_audioFrames, g_audioDropped, g_dspSnaps, g_dspOffPolls;
static u32          g_audioUnstable, g_audioBoth, g_audioMaxGapUs, g_audioGapsOver4ms;
static u64          g_audioLastPollTick;
static u32          g_audioGapSinceFrame;
static volatile bool g_audioInPoll;        /* audio thread inside PollAudio (stop handshake) */
static u32          g_lastSnapUs;

static Result g_dspCacheRc;   /* first failure of the cache invalidation, for the log */

/* Diagnostics for recordings without sound (Pokemon Ultra Moon on a New 2DS XL: two frames, then
   nothing while the DSP ran, field logs 2026-11-19). The final mix is read at fixed places; these
   say whether the DSP still went on there (its frame counters) while no frame came. (1.6.0-1.7.0
   also scanned all DSP memory on the first stall; a read there while the DSP was being reset at a
   game's start aborted the module and rebooted the console, so the scan is gone.) */
static u16  g_dspCntFirst[2], g_dspCntPrev[2];
static bool g_dspCntSeen;
static u32  g_dspCntChanges;     /* polls whose counters differed from the previous poll's */
static u64  g_audioLastFrameTick;
static u32  g_audioStalls;       /* times the DSP ran on with no new frame for AUDIO_STALL_US */
static bool g_audioInStall;
static u8   g_dspOffOr, g_dspOffLast;   /* PDN_DSP_CNT's values while "off" (CSND games?) */
#define AUDIO_STALL_US 1000000u

static void DspInvalidate(u32 va, u32 size)
{
    const Result rc = svcInvalidateProcessDataCache(CUR_PROCESS_HANDLE, va & ~31u, ((va & 31u) + size + 31u) & ~31u);
    if (R_FAILED(rc) && !g_dspCacheRc)
        g_dspCacheRc = rc;
}

/* Fresh copy of region r's final mix and both frame counters. */
static void DspReadFinal(u32 r, u32 *dst)
{
    DspInvalidate(DSP_REGION(r) + DSP_FINAL_OFF, AUDIO_BYTES);
    const volatile u32 *src = (const volatile u32 *)(DSP_REGION(r) + DSP_FINAL_OFF);
    for (u32 i = 0; i < AUDIO_FRAME; i++)
        dst[i] = src[i];
}

static void DspReadCounters(u16 cnt[2])
{
    for (u32 r = 0; r < 2; r++)
    {
        DspInvalidate(DSP_REGION(r) + DSP_COUNTER_OFF, 2);
        cnt[r] = *(const volatile u16 *)(DSP_REGION(r) + DSP_COUNTER_OFF);
    }
}

/* Reserves a record with `stored` payload bytes (multiple of 16), wrapping with a
   pad record; NULL when the ring is full. Converter thread only (single producer). */
static R3dRecHeader *RingReserve(u32 stored, u32 *advance)
{
    const u32 need = sizeof(R3dRecHeader) + stored;
    u32 pos = (u32)(g_w % g_ringSize);
    const u32 tail = g_ringSize - pos;
    const u32 padBytes = tail < need && !g_ringOver ? tail : 0;
    if (RingFree() < padBytes + need)
        return NULL;
    if (padBytes)
    {
        R3dRecHeader *pad = (R3dRecHeader *)(g_ring + pos);
        pad->magic = R3D_MAGIC_PAD;
        pad->len = padBytes - sizeof(R3dRecHeader);
        pad->timeUs = 0;
        pad->screen = 0xFF;
        pad->srcFormat = 0;
        pad->cols = 0;
        pos = 0;
    }
    *advance = padBytes + need;
    return (R3dRecHeader *)(g_ring + pos);
}

static void RingCommit(u32 advance)
{
    /* a record that ran past the ring's end into the overhang: that part goes to the ring's start
       (free: the space check covered the whole record), before the writer may see it */
    const u32 pos = (u32)(g_w % g_ringSize);
    if (g_ringOver && !g_ringMirror && pos + advance > g_ringSize)
        memcpy(g_ring, g_ring + g_ringSize, pos + advance - g_ringSize);
    __atomic_store_n(&g_w, g_w + advance, __ATOMIC_RELEASE);
    const u32 fill = RingFill();
#if REC_OLD30 == 2
    /* A single producer publishes complete blocks. A concurrent drain may
       make this hint redundant. The writer always rechecks its own cursor. */
    if ((g_bottomDelta || g_captureBudget.replayPair) && fill >= g_block && fill - g_block < advance)
        LightEvent_Signal(&g_writerEvent);
#endif
    if (fill > g_ringMax)
        g_ringMax = fill;
}

/*
 * Audio thread, every ~1 ms. The DSP writes each ~4.9 ms output frame into one
 * of the two regions, alternating (sometimes the same one twice). A changed
 * block is taken once it reads the same on two polls in a row (a read during a
 * write is torn). In busy scenes the DSP writes a frame in parts with pauses
 * longer than a poll, so an unfinished version can be taken too; the finished
 * one follows from the same region and the converter drops the unfinished one
 * (tools/r3dconv/audio_order.h). The frame's time is when its block first
 * changed. A block equal to the last one taken from that region (silence,
 * paused DSP) is not stored. Tests: plan 3.7.
 */
static void PollAudio(void)
{
    if (!g_aq)
        return;
    const u64 tick = Ticks();
    if (g_audioLastPollTick)
    {
        const u32 gap = TicksToUs(tick - g_audioLastPollTick);
#if REC_OLD30 == 2
        if (g_compareAudio) g_audioRecover = gap > 4200 && gap < 20000;
        if ((g_mapPlay || g_old30) && g_compareAudio) sound_late(&g_sound, gap);
#endif
        if (gap > g_audioMaxGapUs)
            g_audioMaxGapUs = gap;
        if (gap > 4000)
            g_audioGapsOver4ms++;
        if (gap > g_audioGapSinceFrame)
            g_audioGapSinceFrame = gap;
    }
    g_audioLastPollTick = tick;
    if (!DSP_RUNNING())
    {
        g_dspOffPolls++;
        g_dspOffLast = *(const volatile u8 *)PDN_DSP_CNT_VA;
        g_dspOffOr |= g_dspOffLast;
        return;
    }
    bool done[2];
    for (u32 r = 0; r < 2; r++)
    {
        DspReadFinal(r, g_audioCur[r]);
        done[r] = false;
        if (memcmp(g_audioCur[r], g_audioLast[r], AUDIO_BYTES) == 0)
        {
            g_audioActive[r] = false;   /* back to the frame already taken */
            continue;
        }
        if (!g_audioActive[r])
        {
            g_audioActive[r] = true;
            g_audioStartTick[r] = tick;   /* first change: the frame's time */
        }
        else if (memcmp(g_audioCur[r], g_audioPrev[r], AUDIO_BYTES) == 0)
        {
            done[r] = true;   /* same on two polls */
            continue;
        }
        else
            g_audioUnstable++;   /* still being written */
        memcpy(g_audioPrev[r], g_audioCur[r], AUDIO_BYTES);
    }
    u16 cnt[2];
    DspReadCounters(cnt);
    if (!g_dspCntSeen)
    {
        g_dspCntSeen = true;
        g_dspCntFirst[0] = cnt[0];
        g_dspCntFirst[1] = cnt[1];
        g_audioLastFrameTick = tick;
    }
    else if (cnt[0] != g_dspCntPrev[0] || cnt[1] != g_dspCntPrev[1])
        g_dspCntChanges++;
    g_dspCntPrev[0] = cnt[0];
    g_dspCntPrev[1] = cnt[1];
    if (done[0] || done[1])
    {
#if REC_OLD30 == 2
        /* Audio thread only. Compare the last two accepted PCM blocks
           before either is replaced. Unchanged silence is absent in R3D. */
        if (g_timingMetrics && tick - g_audioLastFrameTick >= SYSCLOCK_ARM11 / 50u) {
            const u32 elapsed = TicksToUs(tick - g_audioLastFrameTick);
            ++g_sound.holes;
            if (sound_low(g_audioLast[0], AUDIO_FRAME) && sound_low(g_audioLast[1], AUDIO_FRAME))
                ++g_sound.nearSilent;
            if (elapsed > g_sound.peakGap) {
                g_sound.peakGap = elapsed;
                g_sound.peakAt = (u32)(TicksToUs64(tick - g_recStartTick) / 1000u);
                g_sound.peakPoll = g_audioGapSinceFrame;
                g_sound.peakTicks = g_dspCntChanges - g_sound.previousTicks;
            }
        }
        g_sound.previousTicks = g_dspCntChanges;
#endif
        g_audioLastFrameTick = tick;
        g_audioInStall = false;
    }
    else if (!g_audioInStall && TicksToUs64(tick - g_audioLastFrameTick) >= AUDIO_STALL_US)
    {
        g_audioInStall = true;
        g_audioStalls++;
    }
    const bool both = done[0] && done[1];
    if (both)
        g_audioBoth++;
    const u32 first = both && g_audioStartTick[1] < g_audioStartTick[0] ? 1 : 0;
    for (u32 k = 0; k < 2; k++)
    {
        const u32 r = k == 0 ? first : 1 - first;
        if (!done[r])
            continue;
        g_audioActive[r] = false;
        memcpy(g_audioLast[r], g_audioCur[r], AUDIO_BYTES);
        const u32 head = g_aqHead;
        const u32 queued = head - __atomic_load_n(&g_aqTail, __ATOMIC_ACQUIRE);
        if (queued >= g_aqCap)
        {
            g_audioQueueFull++;
            continue;
        }
#if REC_OLD30 == 2
        const u32 depth = queued + 1u;
        if (depth > g_audioPeak) g_audioPeak = depth;
#endif
        AudioItem *it = &g_aq[head % g_aqCap];
        it->timeUs = TicksToUs(g_audioStartTick[r] - g_recStartTick);
        it->region = r;
        it->counter[0] = cnt[0];
        it->counter[1] = cnt[1];
        it->pollGapUs = (u16)(g_audioGapSinceFrame > 0xFFFF ? 0xFFFF : g_audioGapSinceFrame);
        it->flags = both ? R3D_AUDIO_BOTH_CHANGED : 0;
        g_audioGapSinceFrame = 0;
        memcpy(it->pcm, g_audioCur[r], AUDIO_BYTES);
        __atomic_store_n(&g_aqHead, head + 1, __ATOMIC_RELEASE);
    }
    if (g_aqHead - g_aqTail >= (g_bottomDelta ? 8u : 16u))
        LightEvent_Signal(PackerOn() ? &g_packEvent : &g_convEvent);
}

/* audio_debug=on: every poll where either region's block changed, both blocks as
   read (two R3DA records with R3D_AUDIO_RAW, same time), to study how the DSP
   writes them. */
static void PollAudioRaw(void)
{
    if (!g_aq || !DSP_RUNNING())
        return;
    const u64 tick = Ticks();
    bool changed = false;
    for (u32 r = 0; r < 2; r++)
    {
        DspReadFinal(r, g_audioCur[r]);
        changed |= memcmp(g_audioCur[r], g_audioPrev[r], AUDIO_BYTES) != 0;
    }
    if (!changed)
        return;
    u16 cnt[2];
    DspReadCounters(cnt);
    const u32 head = g_aqHead;
    if (head + 2 - __atomic_load_n(&g_aqTail, __ATOMIC_ACQUIRE) > g_aqCap)
    {
        g_audioQueueFull++;
        return;   /* g_audioPrev not updated: the change is seen again */
    }
    for (u32 r = 0; r < 2; r++)
    {
        memcpy(g_audioPrev[r], g_audioCur[r], AUDIO_BYTES);
        AudioItem *it = &g_aq[(head + r) % g_aqCap];
        it->timeUs = TicksToUs(tick - g_recStartTick);
        it->region = r;
        it->counter[0] = cnt[0];
        it->counter[1] = cnt[1];
        it->pollGapUs = 0;
        it->flags = R3D_AUDIO_RAW;
        memcpy(it->pcm, g_audioCur[r], AUDIO_BYTES);
    }
    __atomic_store_n(&g_aqHead, head + 2, __ATOMIC_RELEASE);
    if (g_aqHead - g_aqTail >= 32)
        LightEvent_Signal(PackerOn() ? &g_packEvent : &g_convEvent);
}

/* The poll's period: audio_poll_us= in config.ini, else 1 ms on a New 3DS; on an Old 3DS 1 ms while a
   changed block waits for its second read, 2 ms otherwise. */
static u32 AudioPollUs(void)
{
    if (g_cfg.audioPollUs)
        return g_cfg.audioPollUs;
    if (g_isNew3ds || g_audioActive[0] || g_audioActive[1])
        return AUDIO_POLL_US;
#if REC_OLD30 == 2
    /* A late wake-up on Old: take just the next
       reading sooner. Never enter the permanent 1 ms mode on Old. */
    if ((g_mapPlay || g_old30) && g_compareAudio && sound_quick(&g_sound)) {
        g_audioRecover = false;
        return AUDIO_POLL_US;
    }
    if (g_compareAudio && g_audioLastPollTick && g_audioRecover)
    {
        g_audioRecover = false;
        g_audioCatchups++;
        return AUDIO_POLL_US;
    }
#endif
    return AUDIO_POLL_O3DS_US;
}

/* Audio thread: polls the DSP output every 1 ms (Old 3DS: 2 ms) while recording (the main loop's
   2 ms period stretches when it starts frame DMAs, and frames were missed). */
static void AudioMain(void *arg)
{
    (void)arg;
    for (;;)
    {
        g_audioInPoll = true;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        const bool active = g_recording && g_aq;
        if (active)
        {
            g_audioPolls++;
            if (g_cfg.audioDebug)
                PollAudioRaw();
            else
                PollAudio();
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        const u64 sleepNs = !active ? 20ull * 1000 * 1000 : g_cfg.audioDebug ? 250ull * 1000 : AudioPollUs() * 1000ull;
        g_audioInPoll = false;
        svcSleepThread(sleepNs);
    }
}

/* Converter thread: queued audio frames and the periodic DSP snapshot into the ring. */
static void DrainAudioImpl(void);

static void DrainInputs(void);
static volatile bool g_inOn;   /* this recording keeps the buttons (InputStart) */
static void DrainMic(void);
static bool MicAhead(u32 us, u32 nowUs);
static volatile bool g_micOn;  /* this recording has the microphone (MicStart) */

static void DrainAudio(void)
{
    g_convInAudio = true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    u32 tail;
    do   /* in turn, by time (DrainMic): a late converter finds seconds of both */
    {
        tail = g_aqTail;
        if (g_micOn)
            DrainMic();
        if (g_aq)
            DrainAudioImpl();
    } while (g_micOn && g_aq && g_aqTail != tail);
    if (g_inOn)
        DrainInputs();
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_convInAudio = false;
}

static void DrainAudioImpl(void)
{
    /* One reading of the pointer: StopRecording sets g_aq to NULL while this runs, then waits for
       g_convInAudio before it frees the queue. Read again for every frame, it was NULL here when the
       converter was behind at the stop (data abort in DrainAudio, Old 2DS, field dump 2026-12-24). */
    const AudioItem *const aq = g_aq;
    if (!aq)
        return;
    while (g_aqTail != __atomic_load_n(&g_aqHead, __ATOMIC_ACQUIRE))
    {
        const AudioItem *it = &aq[g_aqTail % g_aqCap];
        if (!MicAhead(it->timeUs, TicksToUs(Ticks() - g_recStartTick)))
            break;
        u32 adv = 0;
        R3dRecHeader *h = RingReserve(AUDIO_BYTES + AUDIO_TRAILER, &adv);
        if (h)
        {
            memcpy(h + 1, it->pcm, AUDIO_BYTES);
            R3dAudioTrailer *tr = (R3dAudioTrailer *)((u8 *)(h + 1) + AUDIO_BYTES);
            memset(tr, 0, sizeof(*tr));
            tr->counter[0] = it->counter[0];
            tr->counter[1] = it->counter[1];
            tr->pollGapUs = it->pollGapUs;
            tr->flags = it->flags;
            h->magic = R3D_MAGIC_AUDIO;
            h->len = AUDIO_BYTES + AUDIO_TRAILER;
            h->timeUs = it->timeUs;
            h->screen = R3D_STREAM_AUDIO;
            h->srcFormat = (u8)it->region;
            h->cols = AUDIO_FRAME;
            NoteEnd(it->timeUs + (u32)((AUDIO_FRAME * 1000000000ull + R3D_AUDIO_RATE_MHZ - 1) / R3D_AUDIO_RATE_MHZ));
            RingCommit(adv);
#if REC_OLD30 == 2
            /* Timestamp discontinuities, including silence. Not a count of audible losses. */
            if (g_old30 || g_timingMetrics)
            {
                const u32 gap = it->timeUs - g_dspPrevious;
                if (g_audioFrames && gap >= 12000 && gap < 0x80000000u)
                    g_dspHoles++;
                g_dspPrevious = it->timeUs;
            }
#endif
            g_audioFrames++;
        }
        else
            g_audioDropped++;
        __atomic_store_n(&g_aqTail, g_aqTail + 1, __ATOMIC_RELEASE);
    }
    const u32 nowUs = TicksToUs(Ticks() - g_recStartTick);
    if (!g_cfg.audioDebug || !g_recording || (g_dspSnaps && nowUs - g_lastSnapUs < DSP_SNAP_US) || !DSP_RUNNING() ||
        RingFill() > g_ringSize / 2)
        return;   /* a 64 KB snapshot must not take the space audio needs */
    u32 adv = 0;
    R3dRecHeader *h = RingReserve(2 * DSP_REGION_SIZE, &adv);
    if (!h)
        return;
    u32 *dst = (u32 *)(h + 1);
    for (u32 r = 0; r < 2; r++)
    {
        DspInvalidate(DSP_REGION(r), DSP_REGION_SIZE);
        const volatile u32 *src = (const volatile u32 *)DSP_REGION(r);
        for (u32 i = 0; i < DSP_REGION_SIZE / 4; i++)
            *dst++ = src[i];
    }
    h->magic = R3D_MAGIC_DSPMEM;
    h->len = 2 * DSP_REGION_SIZE;
    h->timeUs = nowUs;
    h->screen = R3D_STREAM_DSPMEM;
    h->srcFormat = 0;
    h->cols = 0;
    RingCommit(adv);
    g_lastSnapUs = nowUs;
    g_dspSnaps++;
}
