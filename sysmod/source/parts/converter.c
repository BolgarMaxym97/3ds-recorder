/* main.c, part: converter and packer threads.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */


static volatile bool g_boosted;
/* The converter and the packer can each have more than one thread, on different cores (New 3DS
   test: cores 2 and 3); only the active one works, the others sleep. Switched between recordings. */
#define CONV_MAX 3u
#define PACK_MAX 2u
static Thread g_convThreads[CONV_MAX], g_packThreads[PACK_MAX];
static s32    g_convCores[CONV_MAX], g_packCores[PACK_MAX];
static u32    g_convCount, g_packCount;
static volatile u32 g_convActive, g_packActive;
static volatile u64 g_appSwapUs;   /* recording time of the last new FCRAM frame on the top screen */
static volatile bool g_appSwapSeen; /* g_appSwapUs is set (in this recording) */

/* Converter thread state for StopRecording: g_convHold makes it leave the slots alone; g_convInSlot
   is set while it handles one. */
static volatile bool g_convHold, g_convInSlot;

/* Main thread, every loop: every running DMA that finished gets its handle closed at once (each
   holds one of the ARM11's few DMA channels until then); one that failed or took too long is
   stopped and dropped. The main thread starts the DMAs and closes them; the converter only takes
   finished ones (state 2). When the converter closed them, between frames, finished DMAs held
   their channels through each encode and through a starved converter, and the DMA limit dropped
   frames in bursts mid-race (Mario Kart 7, O3DS 0.11.3, 2026-11-09). */
static void ReapDmas(void)
{
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
    {
        Slot *s = &g_slots[i];
        if (s->state != 1)
            continue;
        DmaState st = DMASTATE_STARTING;
        const Result rc = svcGetDmaState(&st, s->dma);
        if (R_SUCCEEDED(rc) && st == DMASTATE_DONE)
        {
            svcCloseHandle(s->dma);
            s->dma = 0;
#if REC_OLD30 == 2
            s->readyTick = Ticks();
            const u32 dma = TicksToUs(s->readyTick - s->startTick);
            if (dma > g_dmaPeak[s->screen]) g_dmaPeak[s->screen] = dma;
#endif
            __atomic_store_n(&s->state, 2, __ATOMIC_RELEASE);
            LightEvent_Signal(&g_convEvent);
        }
        else if (R_FAILED(rc) || TicksToUs(Ticks() - s->startTick) > DMA_TIMEOUT_US)
        {
            svcStopDma(s->dma);
            svcCloseHandle(s->dma);
            s->dma = 0;
            Drop(R_FAILED(rc) ? DROP_DMA_ERROR : DROP_DMA_TIMEOUT, s->screen, rc);   /* not encoded: no keyframe needed */
            __atomic_store_n(&s->state, 0, __ATOMIC_RELEASE);
        }
    }
}

static bool ShotKeep(Slot *s);

/* One round of the converter: a wait, or one frame encoded. */
static void ConverterStep(void)
{
    if (g_convHold)
    {
        svcSleepThread(2 * 1000 * 1000);
        return;
    }
    if (!PackerOn())
        DrainAudio();
    g_convInSlot = true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (g_convHold)
    {
        g_convInSlot = false;
        return;
    }
    Slot *next = NULL;
    bool running = false;
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
    {
        Slot *s = &g_slots[i];
        running |= s->state == 1;
        /* The oldest frame first, whichever screen it is of. With the top screen's always first, a
           converter that gets little of the processor (Yo-kai Watch, O3DS 2026-11-14) left bottom
           frames waiting 0.6-2 s: they went into the file that far behind top frames of the same
           time, so the console's player took them for late and never showed them, and in the MP4
           the bottom screen ran behind the top one. The top screen keeps its lead where frames
           are captured (PollScreens: the bottom one waits behind a busy top screen). */
        if (__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) == 2 && (!next || s->startTick < next->startTick ||
                              (s->startTick == next->startTick && s->screen != SecondScreen())))
            next = s;
    }
    if (!next)
    {
        if (g_replay && g_recording && !PackerOn())
        {
            const u64 now = TicksToUs64(Ticks() - g_recStartTick);
            for (int sc = 0; sc < 2; sc++)
                if (g_hasFrame[sc] && now - g_storedUs[sc] >= REPLAY_KEY_US)
                    StoreAgain(sc);
        }
        g_convInSlot = false;
        if (running)
            svcSleepThread(300 * 1000);
        else
            LightEvent_WaitTimeout(&g_convEvent, 100ull * 1000 * 1000);
        return;
    }
    if (PackerOn() && g_stHead - g_stTail >= g_stageN)
    {
        /* every staging buffer full: wait for the packer (it leaves Huffman out meanwhile) */
        g_convInSlot = false;
        g_convWaiting = true;
        LightEvent_Signal(&g_packEvent);
        svcSleepThread(1000 * 1000);
        return;
    }
    g_convWaiting = false;
#if REC_OLD30 == 2
    const u32 screen = next->screen;
    const u32 lag = TicksToUs(Ticks() - next->readyTick);
    if (lag > g_readyPeak[screen]) g_readyPeak[screen] = lag;
    g_readySlow[screen] += lag >= 50000;
    /* Single consumer only. Keep the most recent completed frame on
       each display. Never discard an in-flight DMA or a screenshot. */
    if (g_bottomDelta && g_recording && lag >= 100000 && !PackerOn()) {
        for (u32 i = 0; i < 2 * MAX_SLOTS; ++i) {
            Slot *s = &g_slots[i];
            if (__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) == 2 &&
                s->screen == screen && s->startTick > next->startTick) {
                ++g_stale[screen];
                if (!ShotKeep(next)) __atomic_store_n(&next->state, 0, __ATOMIC_RELEASE);
                g_convInSlot = false;
                return;
            }
        }
    }
#endif
    /* on this core, where the frame is read: the DMA wrote around the cache */
    svcInvalidateProcessDataCache(CUR_PROCESS_HANDLE, (u32)next->buf, next->size);
    u32 waiting = 0;   /* other frames DMA'd or on their way */
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
        waiting += g_slots[i].state != 0 && &g_slots[i] != next;
    const u64 t0 = Ticks();
    const u32 waited = TicksToUs(t0 - next->startTick);
    g_waitUs[next->screen] += waited;
    g_waitN[next->screen]++;
    if (waited > g_waitMaxUs[next->screen])
        g_waitMaxUs[next->screen] = waited;
    g_lastCodec = 2;   /* nothing encoded (frame dropped: ring full) */
    EncodeSlot(next, waiting >= 2);
    const u32 us = TicksToUs(Ticks() - t0);
    if (g_lastCodec < 2)
    {
        g_codecUs[g_lastCodec][next->screen] += us;
        g_codecN[g_lastCodec][next->screen]++;
        const u32 sc = next->screen & 1u;
        const bool samePa = next->pa == g_prevPa[sc], same = g_lastCodec == 0 && g_lastLen <= 16u;   /* (a key frame is never this small) */
        g_seenFrames[sc]++;
        g_samePa[sc] += samePa;
        g_samePaSame[sc] += samePa && same;
        if (same)
        {
            g_sameFrames[sc]++;
            g_sameUs[sc] += us;
        }
        g_prevPa[sc] = next->pa;
    }
    if (us > g_encodeMaxUs[next->screen])
        g_encodeMaxUs[next->screen] = us;
    g_encodeSlow[next->screen] += us > 1000000u / 30u;
    g_encodeSumUs[next->screen] += us;
    if (!ShotKeep(next))   /* a screenshot's frame, already encoded: held until it is written */
        __atomic_store_n(&next->state, 0, __ATOMIC_RELEASE);
    g_convInSlot = false;
    /* only on the system core, where HOME Menu needs it: on core 2 (New 3DS) it cost ~30% of the
       converter's speed (5 ms frames), and on the game's core the converter is lowest anyway */
    if (g_boosted && g_convCores[g_convActive] == 1)
        svcSleepThread(BOOST_YIELD_US * 1000ull);
}

/*
 * Old 3DS: two converters at once (g_dual), one on the system core and one on the game's core at
 * the lowest priority, where it takes only the time the game leaves idle. One converter at a time
 * (a probe picked the core) stored 54 frames in 3 s on the system core and 151 on the game's in
 * Mario Kart 7 (O3DS 2026-11-30): together they have time for both screens at 30, where one fell
 * short in busy scenes (28.5 / 24.8 a second recorded, the pacer cutting frames).
 * Each takes the oldest frame of a screen nobody encodes (a screen's frames stay in order: each is
 * a delta of the one before), with its room in the ring held at once; it encodes into a staging
 * buffer of its own, and the packer (system core) copies the stages into the ring in the order
 * they were taken, with the audio. The game's-core one ("the helper") steps aside for HELPER_REST_US
 * when the game leaves it too little: a frame it holds keeps the ones after it from the ring.
 */
#define HELPER_SLOW_US  60000u     /* a frame this slow on the game's core (and 3x the system core's) */
#define HELPER_REST_US  10000000ull
static bool g_dual;                /* this recording: two converters */
static LightLock g_claimLock;
static volatile bool g_scBusy[2];  /* a converter encodes this screen */
static volatile u32 g_dualIn;      /* converters inside a frame (StopRecording waits) */
static u32 g_dualFrames[2], g_helperRests, g_helperSlowN;
static u32 g_dualAvgUs[2];         /* each converter's time a frame (a running average) */
static volatile bool g_dualBusy[2]; /* each converter encoding a frame now */
static u64 g_helperRestUntil;      /* ticks */

static bool ConvIn(void) { return g_convInSlot || __atomic_load_n(&g_dualIn, __ATOMIC_ACQUIRE) != 0; }

/* A recording's end: the converters back to one at a time, none inside a round (the stages and
   the slots are given back next). */
static void DualOff(void)
{
    if (!g_dual)
        return;
    g_dual = false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (u32 i = 0; i < 2000 && __atomic_load_n(&g_dualIn, __ATOMIC_ACQUIRE); i++)
        svcSleepThread(5 * 1000 * 1000);
    if (g_dualFrames[0] + g_dualFrames[1])
        Log("converters: %lu frames on the system core (%lu us on average), %lu on the game's (%lu us), the game's one "
            "stepped aside %lu times",
            g_dualFrames[0], g_dualAvgUs[0], g_dualFrames[1], g_dualAvgUs[1], g_helperRests);
}

/* One round of converter `id` (0 system core, 1 game's core) with g_dual: a wait, or one frame. */
static void ConverterStepDual(u32 id)
{
    if (g_convHold)
    {
        svcSleepThread(2 * 1000 * 1000);
        return;
    }
    const bool helper = id != 0;
    if (helper && Ticks() < g_helperRestUntil)
    {
        svcSleepThread(5 * 1000 * 1000);
        return;
    }
    __atomic_add_fetch(&g_dualIn, 1u, __ATOMIC_SEQ_CST);
    if (g_convHold || !g_dual)
    {
        __atomic_sub_fetch(&g_dualIn, 1u, __ATOMIC_SEQ_CST);
        return;
    }
    Slot *next = NULL;
    Stage *st = NULL;
    u32 room = 0, ready = 0;
    bool running = false, wait = false, dropped = false;
    LightLock_Lock(&g_claimLock);
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
    {
        Slot *s = &g_slots[i];
        running |= s->state == 1;
        if (s->state != 2 || s->claimed || g_scBusy[s->screen & 1u])
            continue;
        ready++;
        if (!next || s->startTick < next->startTick || (s->startTick == next->startTick && s->screen != SecondScreen()))
            next = s;
    }
    /* the faster converter leads (each one's average time a frame; the system core's at first): the
       other takes a frame only while the leader is busy or more frames wait. MK7 on an O3DS keeps
       the system core busy: 31.5 ms a frame there, 7.8 on the game's (2026-12-01). */
    const u32 me = helper ? 1u : 0u;
    const u32 lead = g_dualAvgUs[1] && g_dualFrames[1] >= 8u && g_dualAvgUs[1] < g_dualAvgUs[0] &&
                     Ticks() >= g_helperRestUntil ? 1u : 0u;
    if (next && me != lead && !g_dualBusy[lead] && ready < 2u)
        next = NULL;
    if (next && g_stHead - g_stTail >= g_stageN)
    {
        next = NULL;   /* every stage taken: the packer first */
        wait = true;
    }
    if (next)
    {
        const int sc = next->screen & 1;
        const u32 words = (sc == 0 ? 400u : 320u) * 240u;
        const u32 maxLen = g_prev[sc] ? ((u32)codec_xr32_max_size(words) + 15u) & ~15u
                                      : ((u32)codec_c420_size(sc == 0 ? 400u : 320u, 240u) + 15u) & ~15u;
        const u32 need = sizeof(R3dRecHeader) + maxLen;
        room = g_ringOver ? need : 2u * need;
        if (RingFree() < room + (g_audioReserve ? g_audioReserveBytes : 0u))
        {
            Drop(DROP_RING, sc, 0);   /* SD behind: as EncodeSlot (the reference stays the last stored) */
            if (!ShotKeep(next))
                __atomic_store_n(&next->state, 0, __ATOMIC_RELEASE);
            next = NULL;
            dropped = true;
        }
        else
        {
            __atomic_add_fetch(&g_reserved, room, __ATOMIC_SEQ_CST);
            st = &g_stage[g_stHead % g_stageN];
            st->ready = 0;
            st->reserve = room;
            __atomic_store_n(&g_stHead, g_stHead + 1, __ATOMIC_RELEASE);
            next->claimed = 1;
            g_scBusy[sc] = true;
            g_dualBusy[me] = true;
        }
    }
    LightLock_Unlock(&g_claimLock);
    if (!next)
    {
        __atomic_sub_fetch(&g_dualIn, 1u, __ATOMIC_SEQ_CST);
        if (dropped)
            return;
        if (wait)
        {
            LightEvent_Signal(&g_packEvent);
            svcSleepThread(1000 * 1000);
        }
        else if (running || helper)
            svcSleepThread(helper ? 2 * 1000 * 1000 : 300 * 1000);
        else
            LightEvent_WaitTimeout(&g_convEvent, 100ull * 1000 * 1000);
        return;
    }
    const int sc = next->screen & 1;
    const u32 cols = sc == 0 ? 400u : 320u;
    svcInvalidateProcessDataCache(CUR_PROCESS_HANDLE, (u32)next->buf, next->size);
    const u64 t0 = Ticks();
    const u32 waited = TicksToUs(t0 - next->startTick);
    g_waitUs[sc] += waited;
    g_waitN[sc]++;
    if (waited > g_waitMaxUs[sc])
        g_waitMaxUs[sc] = waited;
    u32 fmt = next->fmt;
    if (next->wide)
    {
        g_wideStride = next->stride;   /* the top screen only */
        fmt |= WIDE_FMT;
    }
    const u32 words = cols * 240u;
    const u32 maxLen = g_prev[sc] ? ((u32)codec_xr32_max_size(words) + 15u) & ~15u
                                  : ((u32)codec_c420_size(cols, 240u) + 15u) & ~15u;
    R3dRecHeader hd = { R3D_MAGIC_YFRAME, 0, next->timeUs, (u8)sc, (u8)next->fmt, (u16)cols };
    u32 magic = 0;
    bool key = false;
    hd.len = EncodeFrame(sc, next->buf, fmt, cols, next->stride, st->buf, maxLen, &magic, &key, ready >= 3u);
    hd.magic = magic;
    hd.screen = (u8)(sc | (key ? R3D_SCREEN_KEY : 0));
    st->h = hd;
    /* the room held to what the record takes */
    const u32 rec = sizeof(R3dRecHeader) + ((hd.len + 15u) & ~15u), used = g_ringOver ? rec : 2u * rec;
    if (used < st->reserve)
    {
        __atomic_sub_fetch(&g_reserved, st->reserve - used, __ATOMIC_SEQ_CST);
        st->reserve = used;
    }
    const u32 us = TicksToUs(Ticks() - t0);
    const int codec = magic == R3D_MAGIC_CFRAME && hd.len ? 1 : magic == R3D_MAGIC_YFRAME ? 0 : 2;
    if (codec < 2)
    {
        __atomic_add_fetch(&g_codecUs[codec][sc], us, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_codecN[codec][sc], 1u, __ATOMIC_RELAXED);
    }
    if (us > g_encodeMaxUs[sc])
        g_encodeMaxUs[sc] = us;
    g_encodeSlow[sc] += us > 1000000u / 30u;
    g_encodeSumUs[sc] += us;
    g_dualFrames[id ? 1 : 0]++;
    g_dualAvgUs[id ? 1 : 0] = g_dualAvgUs[id ? 1 : 0] ? (g_dualAvgUs[id ? 1 : 0] * 7u + us) / 8u : us;
    __atomic_store_n(&st->ready, 1u, __ATOMIC_RELEASE);
    LightEvent_Signal(&g_packEvent);
    LightLock_Lock(&g_claimLock);
    next->claimed = 0;
    g_scBusy[sc] = false;
    g_dualBusy[me] = false;
    if (!ShotKeep(next))
        __atomic_store_n(&next->state, 0, __ATOMIC_RELEASE);
    LightLock_Unlock(&g_claimLock);
    __atomic_sub_fetch(&g_dualIn, 1u, __ATOMIC_SEQ_CST);
    if (helper)
    {
        /* the game leaves the helper too little: its frames hold up the system core's in the ring */
        const u32 sysUs = g_dualAvgUs[0] ? g_dualAvgUs[0] : us;
        g_helperSlowN = us > HELPER_SLOW_US && us > 3u * sysUs ? g_helperSlowN + 1u : 0u;
        if (g_helperSlowN >= 2u)
        {
            g_helperSlowN = 0;
            g_helperRests++;
            g_helperRestUntil = Ticks() + HELPER_REST_US * (SYSCLOCK_ARM11 / 1000000u);
        }
    }
    else if (g_boosted)
        svcSleepThread(BOOST_YIELD_US * 1000ull);
    LightEvent_Signal(&g_convEvent);   /* the other converter: a screen is free again */
}

/* Only one converter thread works at a time (g_convOwner): the active one can change while a
   frame is being encoded (a New 3DS program that keeps core 2 busy: main loop). */
static volatile u32 g_convOwner;

static void ConverterMain(void *arg)
{
    const u32 id = (u32)arg;
    for (;;)
    {
        if (g_dual)
        {
            ConverterStepDual(id);
            continue;
        }
        if (g_convActive != id)
        {
            svcSleepThread(20 * 1000 * 1000);
            continue;
        }
        u32 nobody = 0;
        if (!__atomic_compare_exchange_n(&g_convOwner, &nobody, id + 1u, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
        {
            svcSleepThread(1000 * 1000);   /* the other thread finishes its round */
            continue;
        }
        if (g_convActive == id)
            ConverterStep();
        __atomic_store_n(&g_convOwner, 0u, __ATOMIC_SEQ_CST);
    }
}

/* Packer thread (system core, lowest priority): staged frames and queued audio into the ring. */
static void PackerMain(void *arg)
{
    const u32 id = (u32)arg;
    for (;;)
    {
        if (g_packActive != id)
        {
            svcSleepThread(20 * 1000 * 1000);
            continue;
        }
        if (!PackerOn())
        {
            LightEvent_WaitTimeout(&g_packEvent, 100ull * 1000 * 1000);
            continue;
        }
        DrainAudio();
        if (g_stTail != __atomic_load_n(&g_stHead, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&g_stage[g_stTail % g_stageN].ready, __ATOMIC_ACQUIRE))
        {
            PackStage();
            continue;
        }
        LightEvent_WaitTimeout(&g_packEvent, 10ull * 1000 * 1000);   /* audio comes every ~5 ms: 16 queued wake it */
    }
}
