/* main.c, part: starting a recording.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

static R3dFileHeader g_fileHdr;   /* this recording's file header (a clip's .r3d gets it too) */


/* replay: the replay buffer (the stream goes round in a replay file), else a recording of its own. */
/* A recording's start, stage by stage (ticks; RecFromReplay logs them): the card's free space,
   the set-up, the memory, the file, the cut-off info file. */
static u64 g_stT[5];

static bool StartRecordingAs(bool replay)
{
    if (g_shutdownSeen)   /* powering off / rebooting: nothing new */
        return false;
    if (g_recoveryPending && !replay)   /* NEXT_FS still holds a cut-off recording (the buffer has files of its own) */
    {
        RecoverCutOff();
        if (g_recoveryPending)
        {
            g_shared.lastError = CUT_KEPT_RC;
            Log("start refused: the cut-off recording in %s can be neither recovered nor put aside", NEXT_FS);
            return false;
        }
    }
    ShotTick(SHOT_FINISH);   /* a screenshot being written gives its memory back first */
    const u64 startTick = Ticks();
    const u32 growSteps0 = g_growSteps, grow0 = g_growing;
    u32 sdFree = SdFreeMb();
#if REC_OLD30 == 2
    if (!replay && sdFree < MIN_SD_FREE_MB + 16 && ReserveRelease())   /* the recorder's own spares fill the card */
        sdFree = SdFreeMb();
#endif
    g_stT[0] = Ticks();
    if (replay)
    {
        if (!g_rpReady[g_rpCur])
            g_rpCur ^= 1u;
        if (!g_sd || !g_rpReady[g_rpCur])
            return false;   /* its files are being made (ReplayPrepare), or the card has no room */
    }
    else
    {
        g_shared.lastError = 0;
        if (!g_sd || sdFree == UINT32_MAX || sdFree < MIN_SD_FREE_MB + 16)
        {
            g_shared.lastError = (s32)0xE0000001;   /* SD missing or full */
            Log("start refused: SD free %lu MB", sdFree);
            return false;
        }
    }
    const u32 memMode = OS_KernelConfig->app_memtype;
    /* A game that needs extra memory (Old 3DS): the buffer only in the launcher plugin's memory, while
       the plugin runs in the game (SYSTEM memory there belongs to HOME Menu). Ultra Moon 12 + 11,
       Smash 18 + 15 frames a second there, as a recording of its own gets (O3DS 2026-11-15). */
    const bool extMem = memMode != 0 && memMode < 6;
    const u32 plgNow = *(const volatile u32 *)0x1FF800F0 & 0xFFFFu;
    /* no launcher plugin of ours in it (the no-plugin list): the buffer light in SYSTEM memory */
    const bool sysExt = extMem && !g_plgTid;
    const u32 sysFree = osGetMemRegionFree(MEMREGION_SYSTEM);
    if (replay && (sysExt ? sysFree < REPLAY_EXT_MIN : extMem ? plgNow != 1 || g_plgNoGood : sysFree < LITE_BELOW))
    {
        g_shared.replayError = REC_REPLAY_NO_MEMORY;
        return false;
    }
    /* Never reuse a cached mapping while the launcher is swapped out or closing. */
    if (extMem && g_plgTid && plgNow != 1 && (plgNow || g_plgSize)) {
        Log("start deferred: launcher status %lu", plgNow);
        return false;
    }
    g_inPlg = MapPluginMemory();
    if (replay && extMem && !sysExt && !g_inPlg)
    {
        g_plgNoGood = true;   /* until the plugin's status changes: no try (and log line) every 3 s */
        g_shared.replayError = REC_REPLAY_NO_MEMORY;
        return false;
    }
    g_plgTop = 0;
    /* next to an applet: light, and 4 MB always left (appletguard.h) */
    const bool agLite = ag_lite(&g_guard) && !g_inPlg && !IsNew3ds();
    const bool lite = g_inPlg || sysExt || osGetMemRegionFree(MEMREGION_SYSTEM) < LITE_BELOW || agLite;
    g_lite = lite;
    const u32 ringMax = lite ? LITE_RING_MAX : 8u * MB;
    g_keepFree = lite && !agLite ? KEEP_FREE_LITE : lite ? KEEP_FREE : KEEP_FREE_HOME;
    g_aqCap = g_inPlg ? AUDIO_QUEUE_PLG : lite ? AUDIO_QUEUE_LITE : AUDIO_QUEUE;
    /* A/B test: this recording's variant (the writer is idle: it is not recording) */
    const u32 ab = g_cfg.abTest ? g_abNext++ % AB_VARIANTS : AB_DEFAULT;
    g_abVariant = ab;
    g_block = lite ? BLOCK_LITE : BLOCK;   /* 1 MB blocks: +2%, within the noise (MK7, O3DS 2026-11-09) */
    /* Q565 (g_intraOn, set above): off on an Old 3DS (intra=on for tests): in ARM assembly it still
       took ~2.2x XR32's time (start-up bench: 76 vs 35 ms without a game; ~1 frame in 3 got it in
       Mario Kart 7, the rest fell back to XR32, and the bottom screen was jerkier, O3DS 2026-11-09). */
    g_bottomKeep = 2u;
    g_paced = ab == AB_DEFAULT || ab == AB_LOSSLESS;
    g_paceCut = g_paceCutMax = g_paceFill = g_paceTicks = 0;
    g_paceWaiting = g_paceByBacklog = 0;
    g_paceAcc[0] = g_paceAcc[1] = PACE_FULL - 1u;   /* the first capture is kept */
    g_paceUs = g_paceCutSum = 0;
    g_intraFrames[0] = g_intraFrames[1] = g_intraMiss = g_intraBusy = 0;
    g_intraBytes = 0;
    g_writeFlags = FS_WRITE_FLUSH;   /* without it: +2%, within the noise (MK7, O3DS 2026-11-09) */
    s64 isN3ds = 0;
    svcGetSystemInfo(&isN3ds, 0x10000, 0x201);
    /* C420: on an Old 3DS, where the card cannot take a 3D game's frames whole; a New 3DS has the
       processor for the exact codecs (Q565), so it stays as it was until measured there. */
    g_c420On = !g_cfg.lossless && ab != AB_LOSSLESS && ab != AB_LOSSLESS_STEPS && (g_cfg.c420 >= 0 ? g_cfg.c420 != 0 : !isN3ds);
    g_intraOn = (g_cfg.intra || isN3ds) && !g_c420On;   /* New 3DS: the processor has the time (804 MHz, L2: CpuBoost) */
    /* Plugin C420 normally omits both references. A bottom reference is optional
       after allocating the three top and two bottom DMA slots. */
    /* New 3DS test: this recording's variant decides the codecs and the cores */
    g_testVar = NULL;
    if (g_cfg.n3dsTest && isN3ds)
    {
        for (u32 i = 0; i < TEST_VAR_COUNT && !g_testVar; i++)
        {
            const TestVar *v = &TEST_VARS[g_testNext++ % TEST_VAR_COUNT];
            if ((!v->convExtra || g_convCount > 1) && (!v->packExtra || g_packCount > 1 || g_convCount > 1))
                g_testVar = v;   /* a variant for extra cores is left out where there are none */
        }
    }
    /* New 3DS: the converter on core 2 when there is one, unless it fell behind there before.
       Old 3DS: on the system core (index 0), but on the game's core (index 1) in the launcher
       plugin's memory. Side by side, O3DS 2026-11-17: MH4G 6 -> 28 fps on the system core (115-190
       ms a top frame on the game's core in play, which leaves it hardly idle), Kirby 12 -> 23;
       Smash in the plugin a little better on the game's core (13 / 9 against 19 / 16 ms a frame,
       242 against 425 drops in ~45 s), as 0.9.14 found. */
    /* Old 3DS, a recording in the normal profile: both converters at once (g_dual; ConverterStepDual).
       Not the replay buffer (StoreAgain writes the ring itself), not the light profiles (no memory
       for the staging buffers), not with o3ds_core / o3ds_dual=off / a test variant. */
    const bool dual = !isN3ds && g_convCount > 1 && !replay && !lite && !g_inPlg && g_cfg.o3dsDual && g_cfg.o3dsCore < 0 &&
                      !g_testVar;
    g_dual = false;
    if (isN3ds)
        g_convActive = g_convCount > 1 && !(g_core2Behind && g_core2BehindPid == ApplicationPid()) ? 1u : 0u;
    else if (dual)
    {
        g_convActive = 0;   /* the system core's (boost, BOOST_YIELD_US); the game's one helps */
        g_probeStep = 0;
        for (u32 i = 0; i < g_convCount; i++)
            svcSetThreadPriority(threadGetHandle(g_convThreads[i]), CONVERTER_PRIO);
    }
    else
    {
        g_convActive = ConvProbeBegin();
        for (u32 i = 0; i < g_convCount; i++)   /* not boosted yet (SetBoost after 8 s) */
            svcSetThreadPriority(threadGetHandle(g_convThreads[i]), CONVERTER_PRIO);
    }
    g_convOnGameCore = g_convCores[g_convActive] == 0;
    if (!isN3ds && g_convCount > 1 && !dual)
        ConvUse(g_convActive, g_cfg.o3dsCore >= 0 ? "o3ds_core in config.ini" : "to begin with, the cores are measured next");
    AxiQos();
    g_packActive = 0;
    if (g_testVar)
    {
        g_intraOn = g_testVar->intra;
        g_c420On = g_testVar->c420;
        g_paced = true;
        g_convActive = g_testVar->convExtra ? 1u : 0u;
        g_packActive = g_testVar->packExtra && g_packCount > 1 ? 1u : 0u;
    }
    g_convThread = g_convThreads[g_convActive];
    g_packThread = g_packThreads[g_packActive];
    g_c420Always = g_inPlg && g_c420On;
    if (g_c420Always && !replay)   /* the buffer keeps each screen's last frame instead (g_c420Keep, 260 KB) */
        g_aqCap = AUDIO_QUEUE_PLG_C420;
    for (int sc = 0; sc < 2; sc++)
    {
        g_c420Mode[sc] = g_sampled[sc] = false;
        g_c420Hot[sc] = g_c420Calm[sc] = g_c420Frames[sc] = 0;
        g_waitUs[sc] = 0;
        g_waitN[sc] = 0;
        g_waitMaxUs[sc] = 0;
        g_codecUs[0][sc] = g_codecUs[1][sc] = 0;
        g_prevPa[sc] = g_samePa[sc] = g_samePaSame[sc] = g_sameFrames[sc] = g_seenFrames[sc] = 0;
        g_sameUs[sc] = 0;
        g_codecN[0][sc] = g_codecN[1][sc] = 0;
    }
    g_c420Switches = 0;
    g_c420ArmFrames = g_colArmFrames = 0;
    /* Half in the plugin's small ring: with the full 256 KB Smash lost as much sound (queue full 376
       vs 364: the converter's stalls, not the ring) and 2.4x more video frames (ring full 851 vs 361),
       O3DS 2026-11-08. */
    g_audioReserveBytes = g_inPlg ? AUDIO_RESERVE / 2u : AUDIO_RESERVE;
    g_stT[1] = Ticks();
#if REC_OLD30 == 2
    const bool hybrid = g_c420Always && !replay && g_cfg.bottom && !g_cfg.audioDebug && !g_cfg.abTest &&
                        g_cfg.c420 < 0 && !g_cfg.lossless && !g_intraOn && g_mirrorSize;
    /* Two 284 KiB BGR8 frames need one more page than three RGB565
       frames. Spend it only when all other allocations still fit. */
    const u32 both = ARENA_CAP_PLG_C420[0] + ARENA_CAP_PLG_C420[1] + 4096u;
    const bool extra = hybrid && g_cfg.top && g_plgSize - g_plgTop >= both &&
        compact_fits(g_plgSize - g_plgTop - both, sizeof(AudioItem), g_cfg.audio, PLG_RING_BYTES);
    /* Spend spare plugin pages on a second top DMA destination in Replay.
       Never take pages from the audio queue, the two keys or the ring. */
    const u32 replayTop = 2u * PAGE_UP(400u * 240u * 3u);
    const bool doubleTop = replay && g_inPlg && g_c420Always && g_mirrorSize &&
        !isN3ds && !g_isNew3ds && g_cfg.top && g_cfg.bottom && g_cfg.c420 < 0 &&
        !g_cfg.abTest && !g_cfg.audioDebug && !g_cfg.mainBottom && !g_testVar &&
        g_plgTid == 0x001B5100u && g_cfg.fps == 30 && !g_cfg.bottomFps &&
        replay_two_top(g_plgSize - g_plgTop, replayTop, ARENA_CAP_PLG[1], PLG_RING_BYTES,
                       g_cfg.audio ? g_aqCap * sizeof(AudioItem) : 0);
    const u32 botPair = 2u * PAGE_UP(320u * 240u * 3u);
    const u32 pairBytes = both - ARENA_CAP_PLG_C420[1] + botPair;
    g_bgrPair = extra && !isN3ds && !g_isNew3ds && g_plgTid == 0x001B5100u &&
        !g_cfg.mainBottom && !g_cfg.bottomFps && g_cfg.fps == 30 && g_cfg.o3dsCore < 0 &&
        g_convCores[g_convActive] == 1 && (REG32(PDC_VA(1) + 0x70) & 7u) == FB_BGR8 &&
        REG32(PDC_VA(1) + 0x90) == 720u && g_plgSize - g_plgTop >= pairBytes &&
        compact_budget(g_plgSize - g_plgTop - pairBytes, sizeof(AudioItem), g_cfg.audio,
                       PLG_RING_BYTES, COMPACT_BGR_QUEUE);
    const u32 compactQueue = g_bgrPair ? COMPACT_BGR_QUEUE : COMPACT_QUEUE;
    g_quietCuts = g_refHeld = 0;
#endif
    for (int sc = 0; sc < 2; sc++)
    {
        g_arenaCap[sc] = g_inPlg ? plg_arena(g_c420Always && !replay ? ARENA_CAP_PLG_C420 : ARENA_CAP_PLG,
                                               sc, g_cfg.top, g_cfg.bottom)
                                 : lite ? ARENA_CAP_LITE[sc] : ARENA_CAP[sc];
#if REC_OLD30 == 2
        if (doubleTop && !sc) g_arenaCap[sc] = replayTop;
        if (g_bgrPair && sc) g_arenaCap[sc] = botPair;
        g_noSlotByScreen[sc] = g_ringByScreen[sc] = g_maxBusy[sc] = 0;
        if (extra && !sc) g_arenaCap[sc] += 4096u;
        g_dmaPeak[sc] = g_readyPeak[sc] = g_readySlow[sc] = g_stale[sc] = 0;
#endif
        g_arena[sc] = BigAlloc(g_arenaCap[sc]);
        g_prev[sc] = g_c420Always ? NULL : BigAlloc((sc == 0 ? 400u : 320u) * 240u * 2u);
        g_c420Keep[sc] = replay && g_c420On ? BigAlloc((u32)codec_c420_size(sc == 0 ? 400u : 320u, 240u)) : NULL;
        g_slotCount[sc] = g_slotSize[sc] = 0;
        g_codecFrames[sc] = 0;
        g_codecWords[sc] = 0;
    }
    g_compact = (Compact){0};
    g_bottomDelta = false;
#if REC_OLD30 == 2
    /* No increase in the game's heap or SYSTEM allocation. A missing mirror,
       Replay, explicit codec choices and small heaps keep the original plan. */
    if (hybrid && g_arena[0] && g_arena[1] &&
        compact_budget(g_plgSize - g_plgTop, sizeof(AudioItem), g_cfg.audio, PLG_RING_BYTES, compactQueue)) {
        g_prev[1] = BigAlloc(COMPACT_REF);
        g_bottomDelta = g_prev[1] != NULL;
        if (g_bottomDelta && g_cfg.audio) g_aqCap = compactQueue;
    }
    g_flowN = g_flowPeak = 0;
    g_sourceN = g_sourceGaps = 0;
    g_prevSecond = g_windowCount = 0;
    memset(g_windows, 0, sizeof(g_windows));
    g_cardRead = g_cardProgressUs = 0;
    g_lightFrames = g_quickRestore = 0;
    g_cardCap = 256;
    g_cardSkips = g_cardWorst = g_cardRelief = g_audioPeak = 0;
#endif
    g_otherEndUs = 0;
    g_againBuf = replay && !g_c420Always ? BigAlloc(400u * 240u * 2u) : NULL;   /* C420 only: StoreAgain copies g_c420Keep */
    const bool prevOk = g_c420Always || (g_prev[0] && g_prev[1]);
    /* before the ring: given back with the encoder's memory (ReleaseEncoderMemory) */
    const u32 recMax = RecMax();
    /* staging buffers for the packer (Huffman on): three in the normal profile, one in the light
       ones (no memory to spare there: the ring gets less) */
    /* not in the replay buffer: the converter is the ring's producer there (StoreAgain) */
    /* A C420-only stream produces no XR32 frames for the packer. */
    g_huffOn = !replay && !g_c420Always && (g_testVar ? g_testVar->huff != 0 : g_cfg.huff);
    u32 stages = g_huffOn || dual ? (lite ? 1u : STAGES_MAX) : 0u;
    for (u32 i = 0; i < stages; i++)
        if (!(g_stage[i].buf = BigAlloc(recMax)))
            stages = i;
    for (u32 i = 0; i < stages; i++)
        g_stage[i].ready = 0;
    /* two converters need two staging buffers at least (one each), else one converter as before */
    const bool dualOn = dual && stages >= 2u;
    if (dual && !dualOn)
        g_convActive = ConvProbeBegin();
    g_scBusy[0] = g_scBusy[1] = false;
    g_dualIn = 0;
    g_dualFrames[0] = g_dualFrames[1] = g_helperRests = g_helperSlowN = 0;
    g_dualAvgUs[0] = g_dualAvgUs[1] = 0;
    g_dualBusy[0] = g_dualBusy[1] = false;
    g_helperRestUntil = 0;
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
        g_slots[i].claimed = 0;
    g_stHead = g_stTail = 0;
    g_reserved = 0;
    g_convWaiting = false;
    g_packTicks = 0;
    g_huffFrames = g_huffKept = g_huffBusy = 0;
    g_huffIn = g_huffOut = 0;
    g_torn[0] = g_torn[1] = 0;
    g_launchHeld = g_unsettled = g_bottomGap = 0;
    g_notAppSkips = g_skipLoggedN = g_ctrpfFrames = 0;
    memset(&g_paBackoff, 0, sizeof(g_paBackoff));
    /* the overhang only in the normal profile: the light ones have no memory to spare */
    const u32 over = lite && !g_inPlg ? 0u : RingOver();   /* the plugin's: mirrored, no memory */
    /* 8 MB rides out ~3 s of SD stall at 2.5 MB/s */
    static const u32 ringSizes[] = { 8u * MB, 6u * MB, 4u * MB, 3u * MB, 2u * MB, 1u * MB };
    g_ring = NULL;
    void *plgAq = NULL;
    if (g_inPlg && g_arena[0] && g_arena[1] && prevOk)
    {
        /* the audio queue first, then the ring in whole write blocks at the end of the plugin's
           memory, where its mirror is: the same place for a recording and for the replay buffer
           (plgring.h), so the mirror mapped with the plugin's memory serves both */
        if (g_cfg.audio)
            g_aqCap = plg_audio_capacity(g_plgSize - g_plgTop, g_block, sizeof(AudioItem), g_aqCap);
        plgAq = g_cfg.audio && g_aqCap ? BigAlloc(g_aqCap * sizeof(AudioItem)) : NULL;
        const u32 left = g_plgSize - g_plgTop;
        const u32 size = plg_ring_size(left, g_block);
        if (size >= 4u * g_block && (!g_cfg.audio || plgAq))
        {
            g_plgTop = g_plgSize - size;
            g_ring = BigAlloc(size);
            g_ringSize = size;
            g_ringMirror = MirrorRing(over);
        }
    }
    /* New 3DS: ~60 MB of SYSTEM memory free with a game running (tester's logs, 2026-11-08); a
       bigger ring rides out a slow card's long spells (Flashback's notes: ~220 frames a minute lost
       on a SanDisk Ultra with ~3 MB, none with ~25 MB). 24 MB stays free for HOME and applets. */
    /* the sound's queue before the ring: the ring takes what is left, and the sound went without when
       little was (Mario Kart 7 with a CTRPF plugin, 5 MB less SYSTEM memory: the replay buffer's extra
       buffers left none, "audio off (no memory)", O3DS 2026-11-22) */
    void *aqFirst = !g_inPlg && g_cfg.audio && g_arena[0] && g_arena[1] && prevOk ? BigAlloc(g_aqCap * sizeof(AudioItem)) : NULL;
    static const u32 bigRings[] = { 24u * MB, 16u * MB, 12u * MB };
    for (u32 i = 0; i < (REC_OLD30 == 2 ? 3u : 2u) && isN3ds && !lite && !g_ring && g_arena[0] && g_arena[1] && prevOk; i++)
        if ((g_ring = BigAllocChunked(bigRings[i] + over, 24u * MB)) != NULL)
            g_ringSize = bigRings[i];
    for (u32 i = 0; !g_inPlg && i < sizeof(ringSizes) / sizeof(ringSizes[0]) && !g_ring && g_arena[0] && g_arena[1] && prevOk; i++)
        if (ringSizes[i] <= ringMax && (g_ring = BigAlloc(ringSizes[i] + over)) != NULL)
            g_ringSize = ringSizes[i];
    if (!g_ring && aqFirst && (u32)aqFirst + ((g_aqCap * sizeof(AudioItem) + 0xFFFu) & ~0xFFFu) == g_bigTop)
    {
        /* no ring beside the queue: the ring first, as before 1.6.0 (the sound then goes without
           rather than the recording) */
        u32 out = 0;
        svcControlMemoryUnsafe(&out, (u32)aqFirst, g_bigTop - (u32)aqFirst, MEMOP_FREE, (MemPerm)0);
        g_bigTop = (u32)aqFirst;
        aqFirst = NULL;
        for (u32 i = 0; i < sizeof(ringSizes) / sizeof(ringSizes[0]) && !g_ring && g_arena[0] && g_arena[1] && prevOk; i++)
            if (ringSizes[i] <= ringMax && (g_ring = BigAlloc(ringSizes[i] + over)) != NULL)
                g_ringSize = ringSizes[i];
    }
    if (g_bottomDelta && !g_ringMirror) {
        g_bottomDelta = false;
        g_prev[1] = NULL;
    }
#if REC_OLD30 == 2
    /* Smash EUR lost both audio and video for seconds with its cached
       game core. Ignore only that verdict, without touching .cores.
       Other games keep their choice until real starvation is observed. */
    if (g_bottomDelta && !isN3ds && g_cfg.o3dsCore < 0 && g_convCount == 2 &&
        (g_bgrPair || ApplicationTid() == 0x00040000000EE000ull)) {
        g_probeStep = 0;
        ConvUse(g_convCores[0] == 1 ? 0u : 1u, "compact217 system core");
    }
#endif
    g_ringOver = !g_ring ? 0u : g_ringMirror ? over : !g_inPlg ? over : 0u;
    if (!g_ring)
    {
        BigFreeAll();
        if (replay)
            g_shared.replayError = REC_REPLAY_NO_MEMORY;
        else
            g_shared.lastError = (s32)0xE0000002;   /* not enough SYSTEM memory */
        if (!replay)   /* the buffer tries again every few seconds: no line each time */
            Log("start refused: SYSTEM free %lu KB%s", osGetMemRegionFree(MEMREGION_SYSTEM) / KB,
                sysExt && plgNow == 1 ? "; another plugin (not ours) is in the game and took that memory" : "");
        return false;
    }
    g_stT[2] = Ticks();
    memset(g_slots, 0, sizeof(g_slots));
    memset(g_track, 0, sizeof(g_track));
    g_fpsCap = g_cfg.fps;
    g_fpsBadSince = 0;
    g_fpsDrops = 0;
    g_fpsLowered = 0;
    g_fpsRaised = 0;
    g_fpsGoodSince = 0;
    g_fpsUpUs = FPS_UP_US;
    g_lastPollUs = g_fastUntil = 0;
    g_old30 = old30_enabled(g_cfg.old30 && !g_cfg.abTest && !dual, g_isNew3ds || isN3ds,
                            replay, g_c420On, g_cfg.fps);
#if REC_OLD30 == 2
    /* The sparse A/B pass cost more than XR32 on identical battle frames. */
    g_sparse = (SparseTrial){.disabled = g_bgrPair};
    g_delta = (MapDelta){0};
    g_lastGapN = 0;
    const bool automatic = g_cfg.top && g_cfg.bottom && !g_cfg.mainBottom && !g_cfg.bottomFps &&
        !g_cfg.abTest && !g_testVar && !g_cfg.audioDebug && !g_cfg.lossless && g_cfg.c420 < 0 &&
        g_paced && !g_cfg.intra && !g_cfg.o3dsDual && g_cfg.o3dsCore < 0;
    g_guard216 = (Guard216){0};
    g_burst = (CardBurst){0};
    g_topRecovered = g_replayYield = g_mapRelief = 0;
    g_captureBudget = (CaptureBudget){0};
    g_captureBudget.monitor = automatic && (isN3ds || g_isNew3ds || g_cfg.old30) && !lite && g_cfg.fps >= 30;
    const u64 game = g_captureBudget.monitor && !isN3ds && !g_isNew3ds ? ApplicationTid() : 0;
    g_captureBudget.metro = game == 0x00040000001BFB00ull && g_cfg.fps == 30;
    /* Replay keeps both C420 keys and its original arenas. Share only
       the pacing and audio policy, never the hybrid delta references. */
    g_captureBudget.replayPair = replay && g_cfg.old30 && automatic && g_inPlg && g_c420Always &&
        !isN3ds && !g_isNew3ds && g_cfg.fps == 30 && g_ringMirror && g_ringSize == PLG_RING_BYTES &&
        (g_plgTid == 0x001B5100u || g_plgTid == 0x000EE000u);
    if (g_captureBudget.replayPair && g_convCount == 2) {
        /* Ignore a cached game-core verdict just as in normal capture.
           Do not probe or persist a choice while buffering a clip. */
        g_probeStep = 0;
        ConvUse(g_convCores[0] == 1 ? 0u : 1u, "replay215 system core");
    }
    g_smashPair = (g_bottomDelta || g_captureBudget.replayPair) && g_inPlg && !isN3ds && !g_isNew3ds &&
        g_plgTid == 0x000EE000u && g_cfg.top && !g_cfg.mainBottom && !g_cfg.bottomFps &&
        g_cfg.fps == 30 && g_cfg.o3dsCore < 0 && !g_cfg.o3dsDual;
    g_mapPlay = (g_bgrPair && g_bottomDelta && g_paced && !g_cfg.o3dsDual && !g_testVar) ||
        (g_captureBudget.replayPair && !g_smashPair);
    g_captureBudget.nominal = (g_mapPlay || g_smashPair) && !g_manualRace;
    g_map = (MapPace){.baseline = g_captureBudget.nominal ? (g_smashPair ? 60u : 30u) :
        (g_mapPlay || g_smashPair) && g_manualRace ? g_refHz : 0};
    g_bottomCost = g_pollRequested = g_wakeLate = g_wakePeak = 0;
    g_sleepStart = 0;
    g_timingMetrics = !replay && !g_cfg.audioDebug;
    g_old30 = g_old30 && g_cfg.top && g_cfg.bottom && !g_cfg.bottomFps && !g_cfg.audioDebug &&
              !g_lite && g_paced && !g_inPlg && g_cfg.o3dsCore < 0 && g_convCount == 2;
    g_fastPair = g_isNew3ds && (g_timingMetrics || g_captureBudget.monitor) && g_cfg.fps >= 30 && g_cfg.top && g_cfg.bottom && !g_cfg.bottomFps &&
                 !g_cfg.abTest && !g_testVar && !g_lite && !g_inPlg && g_paced && !g_cfg.lossless;
    g_idleFast = g_fastPair && !g_cfg.mainBottom && g_cfg.c420 < 0;
    g_idleProbe = g_idleFast || ((g_old30 || (replay && g_captureBudget.monitor && g_cfg.fps == 30)) && !g_cfg.mainBottom && g_cfg.c420 < 0 &&
        !g_testVar && game == 0x000400000005EE00ull);
    g_budget = (PlayBudget){0};
    g_sound = (SoundWatch){0};
    g_inputUntil = g_solidFrames = g_extraRoom = g_slowPollAt = g_slowPollKB = 0;
    g_pressureTicks = g_lend = g_lendTicks = g_maxPollUs = g_late50 = g_pollAtMax = g_audioCatchups = 0;
    g_gapNear5[0] = g_gapNear5[1] = g_earlyGap[0] = g_earlyGap[1] = 0;
    g_pairs = g_sdBusyMs = g_dspHoles = g_dspPrevious = 0;
    g_pairOn = false;
#endif
    TrialStart();
#if REC_OLD30 == 2
    g_compareAudio = (g_timingMetrics || g_captureBudget.replayPair || g_captureBudget.metro) && !g_isNew3ds && !g_cfg.abTest && !g_cfg.audioPollUs;
    g_audioRecover = false;
#endif
    g_oldPolls = g_extraPolls = g_stillSkips = g_secondRepeats = 0;
    for (int sc = 0; sc < 2; sc++)
        g_gapMax[sc] = g_gap50[sc] = g_gap100[sc] = g_paceSkips[sc] = 0;
    g_aq = !g_cfg.audio ? NULL : g_inPlg ? plgAq : aqFirst ? aqFirst : BigAlloc(g_aqCap * sizeof(AudioItem));
#if REC_OLD30 == 2
    Log("pace30 memory lite=%u plugin=%u mirror=%u ringKB=%lu audioQueue=%lu arenasKB=%lu/%lu",
        (unsigned)lite, (unsigned)g_inPlg, (unsigned)g_ringMirror, g_ringSize / KB,
        g_aq ? g_aqCap : 0ul, g_arenaCap[0] / KB, g_arenaCap[1] / KB);
#endif
    g_audioReserve = g_aq != NULL;
    g_aqHead = g_aqTail = 0;
    g_audioFrames = g_audioDropped = g_dspSnaps = g_dspOffPolls = g_audioPolls = 0;
    g_dspCntSeen = g_audioInStall = false;
    g_dspCntChanges = g_audioStalls = 0;
    g_dspOffOr = g_dspOffLast = 0;
    g_dspCacheRc = 0;
    g_lastSnapUs = 0;
    memset(g_audioLast, 0, sizeof(g_audioLast));
    memset(g_audioPrev, 0, sizeof(g_audioPrev));
    g_audioActive[0] = g_audioActive[1] = false;
    g_audioQueueFull = 0;
    g_audioUnstable = g_audioBoth = g_audioMaxGapUs = g_audioGapsOver4ms = g_audioGapSinceFrame = 0;
    g_audioLastFrameTick = g_audioLastPollTick = 0;

    u64 takenSize = !replay && g_preFile ? g_preSize : 0;
    const char *fileHow = !replay && g_preFile ? g_preHow : " prepared";
    g_file = replay ? 0 : g_preFile ? g_preFile : TakePrepared();
    if (!replay)
        g_preFile = 0;
    if (!replay && !g_file && (extMem || (REC_OLD30 == 2 && g_cfg.replay && !g_cfg.abTest)) && (g_file = TakeLeftFile(&takenSize)))
        fileHow = " inherited";
#if REC_OLD30 == 2
    if (g_inPlg && !replay && (!g_cfg.replay || !g_file) && !isN3ds && !g_isNew3ds && !g_cfg.abTest &&
        g_plgTid && (u32)ApplicationTid() == g_plgTid)
        g_file = TakeReserve(g_file, &takenSize, &fileHow, g_plgTid);
    else if (!g_inPlg && !extMem && !replay && !takenSize && !g_cfg.abTest &&
             (!g_cfg.replay || (g_resuming && g_pauseRoot[0]))) {
        /* A regular title can only take its own slots or the regular pool.
           Never displace a file already prepared by the user. */
        if (!g_file) g_file = TakeLeftFile(&takenSize);
        if (!g_file) {
            const u64 tid = game ? game : ApplicationTid();
            if ((tid >> 32) == 0x00040000u && (u32)tid < 0xfffffffeu)
                g_file = TakeOwned(&takenSize, &fileHow, (u32)tid);
            if (!g_file) g_file = TakeReserve(0, &takenSize, &fileHow, 0xfffffffeu);
        }
    }
    if (!replay) {
        g_shared.prepState = PREP_IDLE;
        g_shared.prepMb = 0;
    }
#endif
    const bool prepared = g_file != 0;
    u64 deleted = 0, opened = 0, allocated = 0;
    u64 initial = 0;
    if (replay)
    {
        if (R_FAILED(FSUSER_OpenFile(&g_file, g_sd, fsMakePath(PATH_ASCII, REPLAY_FS[g_rpCur]), FS_OPEN_WRITE, 0)))
        {
            g_file = 0;
            g_rpReady[g_rpCur] = false;   /* gone (the card was changed, the file deleted): made again */
            BigFreeAll();
            return false;
        }
    }
    else if (!g_file)
    {
        const FS_Path p = fsMakePath(PATH_ASCII, NEXT_FS);
        const u64 beforeDelete = Ticks();
        FSUSER_DeleteFile(g_sd, p);
        deleted = Ticks() - beforeDelete;
        const u64 beforeOpen = Ticks();
        if (R_FAILED(FSUSER_OpenFile(&g_file, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        {
            g_file = 0;
            BigFreeAll();
            g_shared.lastError = (s32)0xE0000003;
            Log("start refused: cannot create %s", NEXT_FS);
            return false;
        }
        opened = Ticks() - beforeOpen;
        const u64 beforeAlloc = Ticks();
        u32 target = lite ? 16u : FIRST_ALLOC / MB;
#if REC_OLD30 == 2
        /* Fresh FAT allocation stalled 6-9 s at 128 MiB. A normal
           ring absorbs incremental growth. Keep the smaller first
           extent even after lid resume. */
        if (!g_cfg.abTest && !g_testVar) {
            if (g_inPlg && !g_cfg.replay)
                target = plugin_target(sdFree, MIN_SD_FREE_MB, g_cfg.maxFileMb);
            else if (!lite && g_ringSize >= 4u * MB)
                target = 16;
        }
#endif
        initial = (u64)first_file_mb(sdFree, MIN_SD_FREE_MB, target) * MB;
        Result rc = initial ? FSFILE_SetSize(g_file, initial) : (Result)0xE0000001;
        if (R_FAILED(rc) && lite && initial > 16ull * MB) {
            initial = 16ull * MB;
            rc = FSFILE_SetSize(g_file, initial);
        }
        allocated = Ticks() - beforeAlloc;
        if (R_FAILED(rc))
        {
            FSFILE_Close(g_file);
            g_file = 0;
            FSUSER_DeleteFile(g_sd, p);
            BigFreeAll();
            g_shared.lastError = rc;
            Log("start refused: cannot allocate %lu MB, SD free %lu MB, rc %08lX", (u32)(initial / MB), sdFree, (u32)rc);
            return false;
        }
    }
    g_stT[3] = Ticks();
    g_allocated = replay ? REPLAY_FILE_BYTES : takenSize ? takenSize : prepared ? g_prepReached : initial;
    g_replay = replay;
    if (replay)
        g_replaySecNow = g_cfg.replaySec;   /* the files were made for this length (ReplayPrepMain) */
    g_joinGapMs = g_firstVideoUs = 0;
    g_keyN = g_replayAgain = 0;
    for (int sc = 0; sc < 2; sc++)
    {
        g_keyMarked[sc] = g_hasFrame[sc] = g_lastC420[sc] = false;
        g_keyUs[sc] = g_storedUs[sc] = 0;
    }
    g_sdStop = g_noGrowth = false;
    g_shared.sdFreeMb = sdFree >= initial / MB ? sdFree - (u32)(initial / MB) : 0;
    /* A fresh small file already has a free-space snapshot. */
    g_checkedExtent = initial && initial <= CHUNK_ALLOC ? initial : 0;
    g_noGrowth = initial && g_shared.sdFreeMb < MIN_SD_FREE_MB + 16u;
    g_io = (WriterTiming){0};
    g_freeChecks = g_freeMaxUs = g_infoMaxUs = g_infoFailures = g_logMaxUs = 0;
    g_growCount = g_growMaxMs = 0;
    g_writeTicks = 0;
    g_writeMaxMs = 0;
    g_writeMaxGrow = g_writeGrowBlocks = g_writeGrowMs = 0;
    g_written = 0;
    g_writeRc = 0;
    g_w = g_r = 0;
    g_dropped = g_throttled = g_ringMax = 0;
    memset(g_drops, 0, sizeof(g_drops));
    g_dropBurstCount = g_dropBurstsLost = 0;
    g_dmaMaxRunning = 0;
    g_convHold = false;
    memset(g_encodeMaxUs, 0, sizeof(g_encodeMaxUs));
    memset(g_encodeSlow, 0, sizeof(g_encodeSlow));
    memset(g_encodeSumUs, 0, sizeof(g_encodeSumUs));
    g_shared.framesTop = g_shared.framesBot = 0;
    g_appSwapUs = 0;
    g_appSwapSeen = false;

    InputStart(g_cfg.inputs && !g_cfg.audioDebug);
    MicStart(g_cfg.mic && !replay && !g_cfg.audioDebug);
    R3dFileHeader *fh = (R3dFileHeader *)g_ring;
    memset(fh, 0, sizeof(*fh));
    fh->magic = R3D_MAGIC_FILE;
    fh->version = R3D_VERSION;
    fh->titleId = ApplicationTid();
    g_gameLast = fh->titleId;
    g_gamesN = 0;
    r3d_games_note(g_games, &g_gamesN, fh->titleId, 0);
    fh->isNew3ds = isN3ds != 0;
    fh->mode = !g_cfg.bottom ? R3D_MODE_FULL_TOP : !g_cfg.top ? R3D_MODE_FULL_BOTTOM : R3D_MODE_FULL_BOTH;
    fh->fps = (u8)g_cfg.fps;
    fh->audioRate = g_aq || g_micOpen ? R3D_AUDIO_RATE_MHZ : 0;   /* the voice alone: the readers put the game's silence in */
    fh->flags = (g_inOn ? R3D_FILE_INPUT : 0) | (g_micOpen ? R3D_FILE_VOICE : 0) |
                (g_cfg.mainBottom && fh->mode == R3D_MODE_FULL_BOTH ? R3D_FILE_MAIN_BOTTOM : 0);
    g_recStartMs = osGetTime();
    fh->startTimeMs = g_recStartMs;
    g_fileHdr = *fh;
    g_w = sizeof(*fh);
#if REC_OLD30 == 2
    g_io.pendingMarker = parallel_marker(!replay && g_preInfo && prepared && g_clipRoot[0],
        lite || g_inPlg, g_ringSize, g_cfg.abTest || g_testVar);
#endif
    if (!replay)   /* a buffer cut off by power loss is not a recording to recover */
        OpenInfo();
    g_stT[4] = Ticks();

    CpuBoost(true);
    g_recStartTick = Ticks();
    g_lastInfoTick = g_recStartTick;
#if REC_OLD30 == 2
    if (g_old30 && g_probeStep == 1) PaceWatchBegin();
#endif
    g_stageN = stages;   /* the packer takes over the ring (audio too) */
    g_dual = dualOn;
    if (dualOn && !replay)
        Log("converters: both at once, the system core's and the game's (it helps when the system core is busy); %lu staging buffers",
            stages);
    g_writerActive = true;
#if REC_OLD30 == 2
    Log("start216b prepared=%u initialMB=%lu replayTop2=%u fileMB=%lu", (unsigned)prepared,
        (u32)(initial / MB), (unsigned)doubleTop, (u32)(g_allocated / MB));
#endif
    g_recording = true;
#if REC_OLD30 == 2
    if (g_old30)
        Log("pace30 start core=%ld cached=%u", g_convCores[g_convActive], (unsigned)g_cachedCore);
#endif
    MicGo();
    g_batStart = BatteryNow();   /* after the capture began: the MCU's answer is no part of the start */
    g_shared.ringKb = g_ringSize / KB;
    g_shared.sysFreeKb = osGetMemRegionFree(MEMREGION_SYSTEM) / KB;
    g_shared.state = replay ? REC_STATE_REPLAY : REC_STATE_RECORDING;
    if (replay)
    {
        g_shared.replayError = REC_REPLAY_OK;
        LedReplay();
    }
    else
        LedRecording();
    Log("%s started (%sfile %llu MB%s, PDN_DSP_CNT %02X, fps %lu, %s, main screen %s, second screen fps %lu (0: same), audio %s, "
        "buttons %s, ring %lu KB, %s memory profile%s, SYSTEM free %lu KB, SD free %lu MB, %s)",
        replay ? "replay buffer" : "recording", g_cfg.audioDebug ? "AUDIO DEBUG: no video, raw DSP polls; " : "", g_allocated / MB, prepared ? fileHow : "",
        *(const volatile u8 *)PDN_DSP_CNT_VA, g_cfg.fps, ScreensName(), g_cfg.mainBottom ? "bottom" : "top",
        g_cfg.top && g_cfg.bottom && g_cfg.bottomFps && g_cfg.bottomFps < g_cfg.fps ? g_cfg.bottomFps : 0u,
        g_aq ? "on" : g_cfg.audio ? "off (no memory)" : "off", g_inOn ? "on" : g_cfg.inputs ? "off (no HID)" : "off",
        g_ringSize / KB, lite ? "light" : "normal",
        g_inPlg ? " in the launcher plugin's memory" : "",
        g_shared.sysFreeKb, sdFree,
        CpuState());
    {
        /* its own file work waits for a step of a file being made (1.7 s instead of 0.2, O3DS 2026-11-15) */
        const u32 ms = TicksToUs(Ticks() - startTick) / 1000u;
        if (!replay)
            Log("start216 totalMs=%lu freeUs=%lu setupUs=%lu memoryUs=%lu fileUs=%lu deleteUs=%lu openUs=%lu allocUs=%lu infoUs=%lu delta=%u",
                ms, TicksToUs(g_stT[0]-startTick), TicksToUs(g_stT[1]-g_stT[0]), TicksToUs(g_stT[2]-g_stT[1]),
                TicksToUs(g_stT[3]-g_stT[2]), TicksToUs(deleted), TicksToUs(opened), TicksToUs(allocated),
                TicksToUs(g_stT[4]-g_stT[3]), (unsigned)g_bottomDelta);
        if (ms >= 400u)
            Log("the start took %lu ms; %s", ms,
                GROW_NAMES[grow0 ? grow0 : g_growing ? g_growing : g_growSteps != growSteps0 ? g_growLast : 0u]);
    }
    if (!replay)
    {
        /* a continuation only when the recorder itself goes on after its own pause */
        g_curTight = false;
        g_ownStart = false;   /* the main loop sets it after a start of its own */
        if (g_resuming && g_pauseRoot[0])
        {
            memcpy(g_curRoot, g_pauseRoot, sizeof(g_curRoot));
            Log("the recording goes on after a pause: it will be joined to %s", g_curRoot);
        }
        else if (g_clipRoot[0])
        {
            memcpy(g_curRoot, g_clipRoot, sizeof(g_curRoot));
            g_curTight = true;
            Log("the recording goes on from the replay clip %s: it will be joined to it", g_curRoot);
        }
        else
            g_curRoot[0] = 0;
        g_pauseRoot[0] = 0;
        g_clipRoot[0] = 0;
    }
    if (g_testVar)
    {
        Log("test variant %lu of %u: %s; converter on core %ld, packer on core %ld", (g_testNext - 1) % TEST_VAR_COUNT + 1,
            (unsigned)TEST_VAR_COUNT, g_testVar->name, g_convCores[g_convActive], g_packCores[g_packActive]);
        IdleProbe("recording starts");
    }
    if (!replay)
        C420hBenchStart();
    return true;
}

static bool StartRecording(void) { return StartRecordingAs(false); }
