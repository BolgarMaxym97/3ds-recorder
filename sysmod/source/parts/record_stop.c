/* main.c, part: CPU boost, end record, replay clips, stopping.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */


/* New 3DS: the clock and L2 the running program chose (the converter's speed depends on them). */
/* New 3DS: 804 MHz and the L2 cache while recording (Rosalina's New 3DS menu changes them the same
   way while a game runs); what was set before comes back when the recording stops. A game in
   legacy mode runs at 268 MHz without L2, and the converter shares the system core there.
   ptm:sysm (rec3ds.rsf). */
static s32  g_cpuBefore = -1;   /* PTMSYSM_ConfigureNew3DSCPU value to restore, -1: nothing changed */
static u32  g_cpuPid;           /* the application that ran when the speed was changed (0: none) */
static bool g_cpuWait;          /* a program was starting when the recording began: the speed is set once it has loaded */

/* The speed is the whole console's, and NS sets it for each title as it starts. The recorder keeps
   out of that: nothing is changed while a program starts (the main loop asks again once it has
   loaded), and the value from before goes back only while the same program still runs
   (cpu_restore_ok, front.h): put back later, it would be another program's wrong speed. */
static void CpuBoost(bool on)
{
    if (!g_ptmSysm)
        return;
    if (on && !g_cfg.n3dsBoost)
    {
        static bool said;
        if (!said)
            Log("processor speed left as the program set it (n3ds_boost=off): %s", CpuState());
        said = true;
        return;
    }
    if (on && g_cpuBefore < 0)
    {
        /* not in HOME Menu and not while a program starts (front.h cpu_boost_now): the main loop
           asks again once a program runs and has loaded */
        g_cpuWait = !cpu_boost_now(ApplicationPid(), FrontQuiet());   /* g_frontPid: not kept up while idle */
        if (g_cpuWait)
            return;
        s64 mhz = 0, l2 = 0;
        if (R_FAILED(svcGetSystemInfo(&mhz, 0x10001, 0)) || R_FAILED(svcGetSystemInfo(&l2, 0x10001, 2)))
            return;
        const s32 before = (mhz > 300 ? 1 : 0) | (l2 ? 2 : 0);
        if (before == 3)
            return;   /* the game runs that way already */
        const u32 pid = ApplicationPid();
        if (R_SUCCEEDED(PTMSYSM_ConfigureNew3DSCPU(3)))
        {
            g_cpuBefore = before;
            g_cpuPid = pid;
        }
    }
    else if (!on)
    {
        g_cpuWait = false;
        if (g_cpuBefore < 0)
            return;
        if (g_powerOffNow)   /* ptm is powering off: not asked now (the next start resets the speed) */
        {
            g_cpuBefore = -1;
            return;
        }
        s64 mhz = 0, l2 = 0;
        const bool known = R_SUCCEEDED(svcGetSystemInfo(&mhz, 0x10001, 0)) && R_SUCCEEDED(svcGetSystemInfo(&l2, 0x10001, 2));
        const int state = known ? (mhz > 300 ? 1 : 0) | (l2 ? 2 : 0) : -1;
        const u32 pid = ApplicationPid();
        if (cpu_restore_ok(g_cpuPid, pid, state))
            PTMSYSM_ConfigureNew3DSCPU((u8)g_cpuBefore);
        else
            Log("processor speed left as it is (%s): set for pid %lu, now pid %lu runs", CpuState(), g_cpuPid, pid);
        g_cpuBefore = -1;
    }
}

static const char *CpuState(void)
{
    static char buf[48];
    s64 mhz = 0, l2 = 0;
    if (R_SUCCEEDED(svcGetSystemInfo(&mhz, 0x10001, 0)) && R_SUCCEEDED(svcGetSystemInfo(&l2, 0x10001, 2)))
        snprintf(buf, sizeof(buf), "CPU %lld MHz, L2 %s", (long long)mhz, l2 ? "on" : "off");
    else
        snprintf(buf, sizeof(buf), "CPU 268 MHz (Old 3DS)");
    return buf;
}

/* One log line per drop kind that happened, then the bursts (time, screen, count). */
static void LogDrops(void)
{
    Log("video drops: ring full %lu, no free slot %lu, DMA timeout %lu, DMA error %lu, DMA start failed %lu (last rc %08lX), "
        "slots busy %lu, DMA limit %lu (most running at once %lu); not taken: program starting %lu, screens unsettled %lu, "
        "bottom behind the top %lu, not the application's memory %lu (CTRPF menu frames read %lu); encode avg %lu / %lu us, max %lu / %lu us, over 33 ms %lu / %lu (top / bottom); %s",
        g_drops[DROP_RING], g_drops[DROP_NO_SLOT], g_drops[DROP_DMA_TIMEOUT], g_drops[DROP_DMA_ERROR],
        g_drops[DROP_DMA_START], (u32)g_dmaStartRc, g_drops[DROP_SLOTS_BUSY], g_drops[DROP_DMA_LIMIT], g_dmaMaxRunning,
        g_launchHeld, g_unsettled, g_bottomGap, g_notAppSkips, g_ctrpfFrames,
        g_shared.framesTop ? (u32)(g_encodeSumUs[0] / g_shared.framesTop) : 0,
        g_shared.framesBot ? (u32)(g_encodeSumUs[1] / g_shared.framesBot) : 0, g_encodeMaxUs[0], g_encodeMaxUs[1],
        g_encodeSlow[0], g_encodeSlow[1], CpuState());
    for (u32 i = 0; i < g_dropBurstCount; i++)
    {
        const DropBurst *b = &g_dropBursts[i];
        Log("  drop burst %lu.%03lu-%lu.%03lu s, %s, %s x%lu, rc %08lX", b->startUs / 1000000u, b->startUs / 1000u % 1000u,
            b->endUs / 1000000u, b->endUs / 1000u % 1000u, b->screen ? "bottom" : "top", DROP_NAMES[b->kind], b->count,
            (u32)b->rc);
    }
    if (g_dropBurstsLost)
        Log("  drop bursts not listed: %lu drops", g_dropBurstsLost);
}

/* The R3DE record: the gallery reads length, frames and drops from the file's last 32 bytes. */
/* The list of programs and the end record, in one write. */
static void WriteEnd(u32 duration)
{
    const struct {
        R3dRecHeader h;
        R3dEndInfo e;
    } end = {
        {R3D_MAGIC_END, sizeof(R3dEndInfo), duration, 0, 0, 0},
        {g_shared.framesTop, g_shared.framesBot, g_dropped, 0},
    };
    if (R_FAILED(g_writeRc))
        return;
    static u8 buf[R3D_GAMES_TAIL + sizeof(end)];
    u32 done = 0, size = r3d_games_put(buf, g_games, g_gamesN, duration);
    memcpy(buf + size, &end, sizeof(end));
    size += sizeof(end);
    g_writeRc = WriterGrow(g_written + size);
    if (R_FAILED(g_writeRc)) return;
    g_writeRc = FSFILE_Write(g_file, &done, g_written, buf, size, FS_WRITE_FLUSH);
    g_writeRc = checked_write(g_writeRc, done, size);
    g_written += done;
}

/* HOME in a game that needs extra memory (Old 3DS): HOME Menu wants SYSTEM memory a moment after
   the button, sooner than the ring reaches the SD (0.5-2.6 s). The capture buffers, the previous
   frames and the audio queue go back at once (~1.9 MB, light profile); the ring follows when it is
   written. Allocation order: arenas and previous frames, the audio queue (since 1.6.0; or after the ring when
   it did not fit first), then the ring. */
static void ReleaseEncoderMemory(void *aq)
{
    u32 out = 0;
    const u32 ringVa = (u32)g_ring;
    if (ringVa > g_bigLow)
        svcControlMemoryUnsafe(&out, g_bigLow, ringVa - g_bigLow, MEMOP_FREE, (MemPerm)0);
    if (aq && (u32)aq > ringVa && (u32)aq < g_bigTop)   /* (a queue made before the ring went with the first part) */
    {
        svcControlMemoryUnsafe(&out, (u32)aq, g_bigTop - (u32)aq, MEMOP_FREE, (MemPerm)0);
        g_bigTop = (u32)aq;
    }
    g_bigLow = ringVa;
    for (int sc = 0; sc < 2; sc++)
    {
        g_arena[sc] = NULL;
        g_prev[sc] = NULL;
        g_slotCount[sc] = g_slotSize[sc] = 0;
    }
    memset(g_slots, 0, sizeof(g_slots));
}

/* Where a clip of the buffer's last REPLAY_CLIP_US starts: for each screen its last key frame not
   later than that (else its first one the file still holds), and the earlier of the two in the
   stream, so each screen's picture is known from the clip's start (r3d_unwrap drops what comes
   before a screen's key frame). false: no key frame in the file yet. */
static bool ReplayClipStart(u64 end, u64 endUs, KeyMark *out)
{
    const u64 low = end > REPLAY_BYTES ? end - REPLAY_BYTES : sizeof(R3dFileHeader);
    const u64 target = endUs > REPLAY_CLIP_US ? endUs - REPLAY_CLIP_US : 0;
    const u32 n = g_keyN < KEYMARKS ? g_keyN : KEYMARKS;
    bool found = false;
    for (u32 sc = 0; sc < 2; sc++)
    {
        const KeyMark *best = NULL;
        for (u32 i = 0; i < n; i++)
        {
            const KeyMark *k = &g_keys[i];
            if (k->screen != sc || k->at < low || k->at >= end)
                continue;
            if (!best || (k->us <= target ? best->us > target || k->us > best->us : best->us > target && k->us < best->us))
                best = k;
        }
        if (best && (!found || best->at < out->at))
        {
            *out = *best;
            found = true;
        }
    }
    return found;
}

static bool g_saveClip;      /* this stop of the replay buffer saves a clip (else the buffer is just left) */
/* RecFromReplay: the clip is the recording's start (no "saved" light: the recording's comes next), and
   the times of the stop's steps for its log line */
static bool g_clipForRec;
static u32  g_hoTailMs, g_hoClipMs;
static bool g_replayFailed;  /* the card refused the buffer's writes: off until the settings are read again */
static u32  g_clipSpanMs;     /* the saved clip's length, from its first key frame to the stop (its log line) */

/* The replay buffer stops (its tail is on the card). A clip: the ring's header goes to the file's
   start and the file gets a recording's name with .rpl (the app makes the .r3d: r3d_unwrap); the
   buffer goes on in the other file. Otherwise the file stays as it is for the next round. */
static bool CloseReplay(bool save, u64 endUs, char *name, u32 nameSize)
{
    bool ok = false;
    KeyMark k;
    if (save && R_SUCCEEDED(g_writeRc) && g_w == g_r && ReplayClipStart(g_written, endUs, &k))
    {
        R3dRingInfo info;
        memset(&info, 0, sizeof(info));
        info.magic = R3D_MAGIC_RING;
        info.version = R3D_RING_VERSION;
        info.dataOff = REPLAY_DATA_OFF;
        info.startUs = k.timeUs;
        info.ringBytes = REPLAY_BYTES;
        info.start = k.at;
        info.end = g_written;
        info.endUs = (u32)endUs;
        info.file = g_fileHdr;
        info.file.titleId = g_gameLast;
        info.file.startTimeMs = g_recStartMs + k.us / 1000u;
        g_clipSpanMs = (u32)((endUs > k.us ? endUs - k.us : 0) / 1000u);
        u32 done = 0;
        ok = R_SUCCEEDED(FSFILE_Write(g_file, &done, 0, &info, sizeof(info), FS_WRITE_FLUSH)) && done == sizeof(info);
        if (ok)
        {
            FormatName(name, nameSize, info.file.startTimeMs);
            const size_t len = strlen(name);
            if (len > 3)
                memcpy(name + len - 3, "rpl", 3);   /* .r3d -> .rpl: the app's lists of recordings leave it out */
        }
    }
    FSFILE_Close(g_file);
    g_file = 0;
    if (ok)
    {
        char path[96];
        snprintf(path, sizeof(path), REC_DIR_FS "/%s", name);
        ok = R_SUCCEEDED(FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, REPLAY_FS[g_rpCur]), g_sd, fsMakePath(PATH_ASCII, path)));
        if (ok)
        {
            g_rpReady[g_rpCur] = false;   /* ReplayPrepare makes a new one */
            g_rpCur ^= 1u;
        }
    }
    return ok;
}

/* rec_from_replay=on: the record hotkey while the replay buffer runs. The buffer's last replay_sec
   is saved as a clip (as replay_hotkey does) and a recording starts at once, linked to it ("tight"):
   the app makes the clip a recording and joins this one to it a frame apart, one recording from
   replay_sec before the press. Kept short: no line goes onto the card until the recording runs
   (g_logHold), no "saved" light. No clip (no key frame yet, the card): the recording stands alone. */
static void RecFromReplay(void)
{
    const u64 t0 = Ticks();
    const bool replayNormal = !g_lite;
    const u32 clips = g_shared.clips;
    if (g_shutdownSeen) return;
    if (g_recoveryPending)
    {
        g_shared.lastError = CUT_KEPT_RC;
        Log("recording from the replay buffer refused: %s holds a cut-off recording", NEXT_FS);
        LED_SIGNAL(LED_EV_ERROR);
        return;
    }
    g_logHold = true;
    __atomic_store_n(&g_clipSwitch, true, __ATOMIC_RELEASE);
    PreTakeFiles();
    const u64 tPre = Ticks();
    g_saveClip = true;
    g_clipForRec = true;
    StopRecording("a recording starts from the replay buffer", false);
    g_clipForRec = false;
    /* the last frame the clip holds (the later screen's; read with the capture stopped) */
    const u64 lastUs = g_storedUs[0] > g_storedUs[1] ? g_storedUs[0] : g_storedUs[1];
    const u64 lastTick = g_recStartTick + lastUs * (SYSCLOCK_ARM11 / 1000000u);
    const bool clip = g_shared.clips != clips;
    char root[JOIN_NAME_LEN + 1] = "";
    if (clip && strlen((const char *)g_shared.lastClip) == JOIN_NAME_LEN)
    {
        memcpy(root, (const char *)g_shared.lastClip, JOIN_NAME_LEN);
        memcpy(root + JOIN_NAME_LEN - 3, "r3d", 3);   /* .rpl -> the recording the app makes of it */
        memcpy(g_clipRoot, root, sizeof(g_clipRoot));
    }
    const u64 t1 = Ticks();
    if (replayNormal)
        WaitMemoryBack();
    const u64 t2 = Ticks();
    const bool ok = StartRecording();
    g_ownStart = ok;   /* asked for by the user: the low space warning counts anew (SpaceTick) */
    const u64 t3 = Ticks();
    if (ok && clip && lastUs && g_recStartTick > lastTick)
        g_joinGapMs = (u32)(TicksToUs64(g_recStartTick - lastTick) / 1000u);
    g_clipRoot[0] = 0;   /* (a start that failed before taking it) */
    PreTakeDrop();
    __atomic_store_n(&g_clipSwitch, false, __ATOMIC_RELEASE);
    g_logHold = false;
    if (!ok)
        LED_SIGNAL(LED_EV_ERROR);
#define HO_MS(a, b) ((u32)(TicksToUs64((b) - (a)) / 1000u))
    Log("recording from the replay buffer: %s%s; files before the stop %lu ms (the capture runs on), stop %lu ms (tail to the card %lu, clip %lu), memory %lu ms, start %lu ms "
        "(card free %lu, set-up %lu, memory %lu, file %lu, info file %lu, rest %lu), the clip's last frame to the recording's start %lu ms",
        clip ? "goes on from the clip " : "NO CLIP (stands alone)", root, HO_MS(t0, tPre), HO_MS(tPre, t1), g_hoTailMs, g_hoClipMs, HO_MS(t1, t2),
        HO_MS(t2, t3), ok ? HO_MS(t2, g_stT[0]) : 0u, ok ? HO_MS(g_stT[0], g_stT[1]) : 0u, ok ? HO_MS(g_stT[1], g_stT[2]) : 0u,
        ok ? HO_MS(g_stT[2], g_stT[3]) : 0u, ok ? HO_MS(g_stT[3], g_stT[4]) : 0u, ok ? HO_MS(g_stT[4], g_recStartTick) : 0u,
        ok && lastUs ? HO_MS(lastTick, g_recStartTick) : 0u);
#undef HO_MS
}

/* The converter leaves the frame it is in. It used to be given 10 s, and the buffers were freed
   under it after that (a data abort in the module): on the game's core, at the lowest priority, a
   busy game can keep it out that long. Raised for the rest of that frame, then lowered again. */
static void ConvWaitOut(void)
{
    for (u32 i = 0; i < 400 && ConvIn(); i++)
        svcSleepThread(5 * 1000 * 1000);
    if (!ConvIn())
        return;
    if (g_dual)
    {
        /* two converters: both raised for the rest of their frames */
        for (u32 i = 0; i < g_convCount; i++)
            svcSetThreadPriority(threadGetHandle(g_convThreads[i]), CONVERTER_PRIO_BOOST);
        for (u32 i = 0; i < 6000 && ConvIn(); i++)
            svcSleepThread(5 * 1000 * 1000);
        for (u32 i = 0; i < g_convCount; i++)
            svcSetThreadPriority(threadGetHandle(g_convThreads[i]), CONVERTER_PRIO);
        Log("stop: the converters took over 2 s to leave their frames%s", ConvIn() ? ", still in them after 30 s more" : "");
        return;
    }
    /* the thread inside the frame: after a probe's switch it is the one before g_convThread */
    const u32 owner = __atomic_load_n(&g_convOwner, __ATOMIC_SEQ_CST);
    const Handle t = threadGetHandle(owner >= 1 && owner <= g_convCount ? g_convThreads[owner - 1] : g_convThread);
    svcSetThreadPriority(t, CONVERTER_PRIO_BOOST);
    for (u32 i = 0; i < 6000 && g_convInSlot; i++)
        svcSleepThread(5 * 1000 * 1000);
    const bool sysCore = t == threadGetHandle(g_convThreads[0]) && g_convCores[0] == 1;
    svcSetThreadPriority(t, g_boosted && sysCore && t == threadGetHandle(g_convThread) ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
    Log("stop: the converter took over 2 s to leave its frame%s", ConvIn() ? ", still in it after 30 s more" : "");
}

/* The console powers off (0x108) with a recording or the replay buffer running: capture and card
   writes stop, nothing more is written (g_powerOffQuiet). The recording's file (NEXT_FS) and its
   safe length (INFO_FS) stay on the card as they are; RecoverCutOff at the next start keeps every
   whole record up to there (under a second of the end is lost). A replay buffer is just dropped. */
static void PowerOffLeave(void)
{
    const bool replay = g_replay;
    g_recording = false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_writerActive = false;
    for (u32 i = 0; i < 500 && g_writerBusy; i++)   /* the block being written (~50-300 ms) */
        svcSleepThread(2 * 1000 * 1000);
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
    {
        Slot *sl = &g_slots[i];
        if (sl->state == 1 && sl->dma)
        {
            svcStopDma(sl->dma);
            svcCloseHandle(sl->dma);
            sl->dma = 0;
        }
    }
    g_replay = false;
    g_shared.state = REC_STATE_IDLE;
    Log("power-off: %s left as it is on the card (the next start recovers it), no more card writes",
        replay ? "the replay buffer" : "the recording");
}

/* Once a second while a recording runs: under ten minutes of room on the card, the LED says it, once
   for a recording (its later parts, after HOME or a full file, do not say it again). */
static void SpaceTick(void)
{
    static u32 checkedAt;
    static bool told;
    const u32 sec = g_shared.recSeconds;
    if (g_ownStart && sec < 2)
        told = false;
    if (told || sec == checkedAt)
        return;
    checkedAt = sec;
    if (!space_low(g_shared.sdFreeMb, MIN_SD_FREE_MB, g_allocated, g_written, sec, LOW_SPACE_MIN))
        return;
    told = true;
    Log("SD space for under %u minutes: %lu MB free, %lu MB written in %lu s", LOW_SPACE_MIN, g_shared.sdFreeMb,
        (u32)(g_written / MB), sec);
    LedLowSpace();
}

static void StopRecording(const char *why, bool releaseFirst)
{
    ShotTick(releaseFirst || g_shutdownSeen ? SHOT_ABORT : SHOT_FINISH);   /* (going down: the recording's file first) */   /* the slots a screenshot holds are the recording's (HOME: at once) */
    g_savedOk = false;
#if REC_OLD30 == 2
    if (g_prepThread)   /* made under the replay buffer: not while the clip goes to the card */
        g_prepStop = true;
    const u32 slotsAtStop[2] = {g_slotCount[0], g_slotCount[1]};
#endif
    const bool replay = g_replay, saveClip = g_replay && g_saveClip;
    const u64 endUs = TicksToUs64(Ticks() - g_recStartTick);
    g_saveClip = false;
    g_shared.state = REC_STATE_SAVING;
    g_recording = false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    /* pending DMAs finish or time out, the converter empties the slots, the packer the stages.
       Not for releaseFirst (HOME, an applet): their memory is wanted within ~0.15 s, the frames
       still queued (up to 4, 35-190 ms each to encode) are dropped instead */
    for (u32 i = 0; i < (releaseFirst ? 0u : 400u) && (!SlotsIdle() || !StagesIdle()); i++)
    {
        ReapDmas();   /* this thread closes finished DMAs */
        LightEvent_Signal(&g_packEvent);
        svcSleepThread(5 * 1000 * 1000);
    }
    /* releaseFirst: the packer's stages (Huffman on) still go into the ring, briefly; the memory
       is given back at once only with them empty */
    for (u32 i = 0; releaseFirst && i < 40u && !StagesIdle(); i++)
    {
        ReapDmas();   /* this thread closes finished DMAs */
        LightEvent_Signal(&g_packEvent);
        svcSleepThread(5 * 1000 * 1000);
    }
    if (!SlotsIdle())
    {
        /* the converter is starved (the game's core busy): it leaves the slots alone from here, and
           DMAs still running are stopped before their buffers are given back (they used to be freed
           with the DMA still writing into them, the handles left open) */
        g_convHold = true;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        ConvWaitOut();
        u32 stopped = 0;
        for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
        {
            Slot *sl = &g_slots[i];
            if (sl->state == 1 && sl->dma)
            {
                svcStopDma(sl->dma);
                svcCloseHandle(sl->dma);
                sl->dma = 0;
                stopped++;
            }
            sl->state = 0;
        }
        Log("stop: converter starved, %lu DMAs stopped, slots cleared%s", stopped,
            ConvIn() ? " (converter still inside a frame)" : "");
    }
    /* the replay buffer's converter may be storing a still screen's picture again (StoreAgain) */
    if (replay)
        ConvWaitOut();
    while (g_audioInPoll)   /* the audio thread sees g_recording == false from its next poll */
        svcSleepThread(1 * 1000 * 1000);
    for (u32 i = 0; i < (releaseFirst ? 0u : 100u) &&
                    ((g_aq && g_aqTail != g_aqHead) || (g_inOn && g_inTail != g_inHead)); i++)   /* queued audio and buttons into the ring */
    {
        LightEvent_Signal(&g_convEvent);
        LightEvent_Signal(&g_packEvent);
        svcSleepThread(5 * 1000 * 1000);
    }
    void *const aq = g_aq;
    g_aq = NULL;   /* the converter stops touching the ring for audio ... */
    const bool hadInputs = g_inOn;
    g_inOn = false;   /* ... and for the buttons ... */
    g_micOn = false;  /* ... and the microphone ... */
    g_audioReserve = false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    while (g_convInAudio)   /* ... once it leaves DrainAudio */
        svcSleepThread(1 * 1000 * 1000);
    if (hadInputs || g_inRc)
        Log("buttons: %s, %lu samples in %lu records (%lu KB), %lu lost (%s)", hadInputs ? "kept" : "no HID", g_inSamples,
            g_inRecords, (g_inSamples * 8u + g_inRecords * 24u) / KB, g_inLost, g_hidName);
    if (g_inRc)
        Log("buttons: hid:USER refused (%08lX)", (unsigned long)g_inRc);
    HidClose();   /* a session only while recording */
    MicClose();   /* its thread and memory too: only while recording */
    bool ringDropped = false;
    u64 dropFrom = 0;
    if (releaseFirst && SlotsIdle() && StagesIdle())
    {
        ReleaseEncoderMemory(aq);
        /* The ring too, without waiting for the SD: HOME Menu took the memory within 0.4 s while
           the ring was still being written, and crashed (O3DS 2026-11-08, 2nd HOME). The writer
           ends its current block (~50 ms); the file is cut at the last frame start written; the
           unwritten tail (under a second) is lost. */
        g_writerActive = false;
        while (g_writerBusy)
            svcSleepThread(2 * 1000 * 1000);
        const u64 r = g_r;
        u64 cut = 0;
        const u32 n = __atomic_load_n(&g_boundN, __ATOMIC_ACQUIRE);
        for (u32 i = n > BOUNDS ? n - BOUNDS : 0; i < n; i++)
            if (g_bound[i % BOUNDS] <= r && g_bound[i % BOUNDS] > cut)
                cut = g_bound[i % BOUNDS];
        if (r == g_w)
            cut = r;
        if (cut >= sizeof(R3dFileHeader) && cut <= g_written)
        {
            dropFrom = cut;
            g_written = cut;
            g_r = g_w;
            u32 out = 0;
            svcControlMemoryUnsafe(&out, g_bigLow, g_bigTop - g_bigLow, MEMOP_FREE, (MemPerm)0);
            g_bigLow = g_bigTop = BIG_VA;
            g_ring = NULL;
            g_ringOver = 0;
            ringDropped = true;
        }
        Log("recording memory given back at once (ring %s), SYSTEM free %lu KB",
            ringDropped ? "dropped" : "still being written", osGetMemRegionFree(MEMREGION_SYSTEM) / KB);
    }
#if REC_OLD30 == 2
    Log("rc216 over12=%lu sdEvents=%lu secondarySkip=%lu repeat=%lu homeSkip=%lu emergency=%lu",
        g_guard216.overruns, g_guard216.busy, g_guard216.slowed, g_guard216.saved,
        g_guard216.homeSkips, g_guard216.emergency);
    Log("rc215 candidate=%u replay=%u pair=%u metro=%u nominal=%u ageUs=%lu slow=%lu defer=%lu/%lu gap100=%lu/%lu guarded=%lu audioFast=%lu",
        (unsigned)REC_RC, (unsigned)replay, (unsigned)g_captureBudget.replayPair, (unsigned)g_captureBudget.metro,
        (unsigned)g_captureBudget.nominal, g_captureBudget.peakUs, g_captureBudget.slow,
        g_captureBudget.deferred[0], g_captureBudget.deferred[1], g_gap100[0], g_gap100[1],
        g_map.guarded, g_audioCatchups);
#endif
    if (replay && !saveClip)
    {
        /* the buffer is just left: what is still in memory need not reach the card */
        g_writerActive = false;
        while (g_writerBusy)
            svcSleepThread(2 * 1000 * 1000);
        g_r = g_w;
    }
    /* writer: whole blocks first, then the tail from here */
    const u64 tailTick = Ticks();
    for (u32 i = 0; i < 2000 && !ringDropped && g_w - g_r >= g_block; i++)
        svcSleepThread(5 * 1000 * 1000);
    g_writerActive = false;
    while (g_writerBusy)   /* a block write may take ~0.3 s */
        svcSleepThread(5 * 1000 * 1000);
    if (!ringDropped)
        WriterFlushTail();
    g_hoTailMs = (u32)(TicksToUs64(Ticks() - tailTick) / 1000u);
#if REC_OLD30 == 2
    if (g_mapPlay)
        Log("rc218 bursts=%lu topDeferred=%lu bottomDeferred=%lu topRestored=%lu",
            g_burst.bursts, g_burst.skipped, g_burst.yielded, g_burst.restored);
    Log("rc217 markerUs=%lu topRecovered=%lu replayYield=%lu mapRelief=%lu",
        g_io.markerUs, g_topRecovered, g_replayYield, g_mapRelief);
#endif
    char name[32] = "";
    Result rn = 0;
    const u32 seconds = (u32)(endUs / 1000000u);
    const Battery batEnd = g_shutdownSeen ? g_batStart : BatteryNow();   /* no mcu call while the system goes down */
    if (replay)
    {
        const u64 clipTick = Ticks();
        g_clipSpanMs = 0;
        const bool clip = CloseReplay(saveClip, endUs, name, sizeof(name));
        g_hoClipMs = (u32)(TicksToUs64(Ticks() - clipTick) / 1000u);
        Log("replay buffer stopped: %lu s, %llu KB, frames %lu + %lu (%lu stored again), dropped %lu (ring full %lu, "
            "no free slot %lu, DMA limit %lu, DMA timeout %lu), throttled %lu, ring max %lu KB, slowest block %lu ms, "
            "encode avg %lu / %lu us, pacer cut %lu on average (most %lu, %lu of %lu steps by the converter's backlog), "
            "battery %u%% -> %u%% (%lu -> %lu mV%s), write rc %08lX, %s%s, reason: %s",
            seconds, g_written / KB, g_shared.framesTop, g_shared.framesBot, g_replayAgain, g_dropped, g_drops[DROP_RING],
            g_drops[DROP_NO_SLOT], g_drops[DROP_DMA_LIMIT], g_drops[DROP_DMA_TIMEOUT], g_throttled,
            g_ringMax / KB, g_writeMaxMs,
            g_shared.framesTop ? (u32)(g_encodeSumUs[0] / g_shared.framesTop) : 0u,
            g_shared.framesBot ? (u32)(g_encodeSumUs[1] / g_shared.framesBot) : 0u,
            g_paceTicks ? (u32)(g_paceCutSum / g_paceTicks) : 0u, g_paceCutMax, g_paceByBacklog, g_paceTicks,
            g_batStart.pct, batEnd.pct, g_batStart.mv, batEnd.mv, g_batStart.charger || batEnd.charger ? ", ON THE CHARGER" : "",
            (u32)g_writeRc, clip ? "clip saved: " : saveClip ? "CLIP NOT SAVED" : "no clip",
            clip ? name : "", why);
        if (g_cfg.audio)   /* frames lost to a slower poll show up here (2.1.0: 2 ms on an Old 3DS) */
            Log("replay audio: poll %s%lu us, %lu polls a second, frames %lu (queue full %lu, still-writing polls %lu, "
                "poll gap max %lu us, gaps > 4 ms %lu, no new frame for 1 s %lu times)",
                g_cfg.audioPollUs || g_isNew3ds ? "every " : "1000 us while a frame is half seen, else ",
                g_cfg.audioPollUs ? (u32)g_cfg.audioPollUs : g_isNew3ds ? AUDIO_POLL_US : AUDIO_POLL_O3DS_US,
                seconds ? g_audioPolls / seconds : 0u, g_audioFrames, g_audioQueueFull, g_audioUnstable, g_audioMaxGapUs, g_audioGapsOver4ms, g_audioStalls);
        /* New 3DS at 45 / 60 fps: the buffer's file is sized by the second (main.c ReplayBytesFor), not by
           the fps, so a busy 60 fps clip may hold less than replay_sec: its real length, and the fps steps */
        if (clip)
            Log("replay: fps %lu set, %lu at the end (%lu steps down, %lu up); clip %lu.%lu s of %lu s asked",
                g_cfg.fps, g_fpsCap, g_fpsLowered, g_fpsRaised, g_clipSpanMs / 1000u, g_clipSpanMs % 1000u / 100u,
                g_replaySecNow);
        else
            Log("replay: fps %lu set, %lu at the end (%lu steps down, %lu up); no clip",
                g_cfg.fps, g_fpsCap, g_fpsLowered, g_fpsRaised);
        LogWriteGrow();
        if (clip)
        {
            snprintf((char *)g_shared.lastClip, sizeof(g_shared.lastClip), "%s", name);
            g_shared.clips++;
        }
        if (R_FAILED(g_writeRc))
        {
            g_replayFailed = true;
            g_shared.replayError = REC_REPLAY_WRITE_ERROR;
        }
        g_ledReplay = false;
        if (saveClip || R_FAILED(g_writeRc))
        {
            if (clip && !g_clipForRec)
                LED_SIGNAL(LED_EV_SAVED);
            else if (!clip)
                LED_SIGNAL(LED_EV_ERROR);
        }
        else if (!g_ledSeqLen)
            LedOff();
        CpuBoost(false);
        SetBoost(false, "replay buffer stopped");
        if (!g_logHold)   /* not between a clip and its recording (RecFromReplay): no SD work there */
            CoresFlush();
        g_replay = false;
        g_ring = NULL;
        g_stageN = 0;
        g_ringOver = 0;
        g_ringMirror = false;
        BigFreeAll();
        g_appPid = g_appBase = 0;
        g_convHold = false;
        g_shared.state = REC_STATE_IDLE;
        return;
    }
    /* Writer has stopped. Batch the many summary lines in one flush
       instead of opening and flushing recorder.log for each line. */
    const bool holdWas = g_logHold;
    g_logHold = true;
    /* Finish at the stop request or the last media timestamp, never at
       the time the SD finally finished draining. */
    const u32 duration = stream_end((u32)endUs, (u32)g_storedUs[0], (u32)g_storedUs[1], g_otherEndUs);
    const u64 beforeEnd = Ticks();
    WriteEnd(duration);
    const u64 afterEnd = Ticks();

    /* a recording going on from its replay clip never takes the clip's name (the clip is still an
       .rpl the app has not made a recording of: a buffer started under a second before the press) */
    u32 later = 0;
    FormatName(name, sizeof(name), g_recStartMs);
    while (g_curTight && later < 9 && strncmp(name, g_curRoot, 15) <= 0)
        FormatName(name, sizeof(name), g_recStartMs + 1000ull * ++later);
    char path[96];
    snprintf(path, sizeof(path), REC_DIR_FS "/%s", name);
    const u64 beforeTrim = Ticks();
    const Result trimRc = FSFILE_SetSize(g_file, g_written);
    const u64 afterTrim = Ticks();
    const Result closeRc = FSFILE_Close(g_file);
    const u64 afterClose = Ticks();
    if (R_SUCCEEDED(g_writeRc))
        g_writeRc = R_FAILED(trimRc) ? trimRc : closeRc;
    g_file = 0;
    /* skip_short: a start and stop within 3 s by the hotkey is not kept. Only a recording of its own:
       never the end of one that goes on after a pause, a full file or its replay clip. */
    const bool skipped = g_cfg.skipShort && g_hotkeyStop && g_ownStart && !g_curRoot[0] && endUs < SHORT_REC_US &&
                         R_SUCCEEDED(g_writeRc) && R_SUCCEEDED(FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, NEXT_FS)));
    rn = skipped ? 0
       : g_written ? FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, NEXT_FS), g_sd, fsMakePath(PATH_ASCII, path))
                   : (Result)0xE0000006;
    /* the name taken (two recordings in one second, the clock set back): a second later, up to 9
       (the same yyyymmdd_hhmmss.r3d form the app and the joins know), else the next file made over
       NEXT_FS would take this recording with it */
    for (u32 i = later + 1; g_written && R_FAILED(rn) && i < 10 + later; i++)
    {
        FormatName(name, sizeof(name), g_recStartMs + 1000ull * i);
        snprintf(path, sizeof(path), REC_DIR_FS "/%s", name);
        rn = FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, NEXT_FS), g_sd, fsMakePath(PATH_ASCII, path));
    }
    const u64 afterRename = Ticks();
    if (g_written && R_FAILED(rn)) {
        g_recoveryPending = true;
        if (g_infoFile) FSFILE_Close(g_infoFile);
        g_infoFile = 0;
        Log("rename failed: keeping %s for recovery, recording blocked until restart", NEXT_FS);
    } else {
        CloseInfo();
    }
    /* A header and audio alone are not a successful video. Keep the
       file for inspection, but do not link it to a good Replay. */
    if (!skipped && R_SUCCEEDED(g_writeRc) && !g_hasFrame[0] && !g_hasFrame[1] && !g_cfg.audioDebug) {
        Log("recording has no video frames");
        g_writeRc = (Result)0xE0000017;
    }
    if (!skipped && R_SUCCEEDED(g_writeRc) && R_SUCCEEDED(rn) && strlen(name) == JOIN_NAME_LEN)
    {
        g_savedOk = true;
        if (g_curRoot[0] && strcmp(g_curRoot, name) != 0)
        {
            /* after the recording is in place: the app never sees the link before the file */
            char joinPath[96];
            snprintf(joinPath, sizeof(joinPath), REC_DIR_FS "/%.15s.join", name);
            char link[JOIN_NAME_LEN + 20];
            const int len = g_curTight && g_joinGapMs && (g_hasFrame[0] || g_hasFrame[1]) ?
                snprintf(link, sizeof(link), "%s tight %lu", g_curRoot,
                         (unsigned long)(g_joinGapMs + g_firstVideoUs / 1000u)) :
                snprintf(link, sizeof(link), "%s%s", g_curRoot, g_curTight ? " tight" : "");
            const bool linked = WriteSmall(joinPath, link, (u32)len);
            Log("%s continues %s: %s", name, g_curRoot, linked ? "the app joins them" : "LINK NOT WRITTEN (kept apart)");
        }
        memcpy(g_lastRoot, g_curRoot[0] ? g_curRoot : name, sizeof(g_lastRoot));
        g_lastRoot[JOIN_NAME_LEN] = 0;
    }
    g_curRoot[0] = 0;
    g_curTight = false;
    if (g_old30)
        Log("old30: polls %lu, held fast %lu, pacer skips %lu/%lu (quiet second %lu), gaps >=50 ms %lu/%lu, >=100 ms %lu/%lu, max ms %lu/%lu",
            g_oldPolls, g_extraPolls, g_paceSkips[0], g_paceSkips[1], g_stillSkips,
            g_gap50[0], g_gap50[1], g_gap100[0], g_gap100[1], g_gapMax[0] / 1000, g_gapMax[1] / 1000);
#if REC_OLD30 == 2
    if (g_old30 || g_timingMetrics)
        Log("pace30 summary core=%ld gap50=%lu/%lu gap100=%lu/%lu maxUs=%lu/%lu dsp12=%lu pair=%lu guard=%lu",
            g_convCores[g_convActive], g_gap50[0], g_gap50[1], g_gap100[0], g_gap100[1], g_gapMax[0], g_gapMax[1],
            g_dspHoles, g_pairs, g_guardSkips);
    if (g_old30 || g_timingMetrics)
        Log("pace30 timing firstUs=%lu/%lu gap65near5s=%lu/%lu maxPollUs=%lu atMs=%lu poll50=%lu lendTicks=%lu dspCatchup=%lu",
            g_earlyGap[0], g_earlyGap[1], g_gapNear5[0], g_gapNear5[1], g_maxPollUs, g_pollAtMax, g_late50,
            g_lendTicks, g_audioCatchups);
#endif
    Log("stop216 stopUs=%lu endUs=%lu drainMs=%lu footerUs=%lu trimUs=%lu closeUs=%lu renameUs=%lu slow80=%lu worstAtMs=%lu worstKB=%lu growAtMs=%lu early=%lu pairSlow=%u",
        (u32)endUs, duration, g_hoTailMs, TicksToUs(afterEnd-beforeEnd), TicksToUs(afterTrim-beforeTrim),
        TicksToUs(afterClose-afterTrim), TicksToUs(afterRename-afterClose), g_io.slow, g_io.worstAt,
        g_io.worstKB, g_io.growAt, g_io.early, (unsigned)g_io.pairSlow);
#if REC_OLD30 == 2
    Log("capture218 bgrPair=%u slots=%lu/%lu peakBusy=%lu/%lu noSlot=%lu/%lu ring=%lu/%lu pace=%lu/%lu quiet=%lu",
        (unsigned)g_bgrPair, slotsAtStop[0], slotsAtStop[1], g_maxBusy[0], g_maxBusy[1],
        g_noSlotByScreen[0], g_noSlotByScreen[1], g_ringByScreen[0], g_ringByScreen[1],
        g_paceSkips[0], g_paceSkips[1], g_quietCuts);
    if (g_bottomDelta)
        Log("delta219 samples=%lu first=%lu probes=%lu waitSpace=%lu waitCPU=%lu",
            (u32)g_compact.samples, (u32)g_compact.first, (u32)g_compact.probes,
            (u32)g_compact.waitKey, (u32)g_compact.waitBusy);
    for (u32 i = 0; i < g_io.slow && i < 8; i++)
        Log("sd219 atMs=%lu ms=%lu queuedKB=%lu/%lu", g_io.stalls[i].at, g_io.stalls[i].ms,
            g_io.stalls[i].beforeKB, g_io.stalls[i].afterKB);
    Log("pace219 quickRestore=%lu", g_quickRestore);
    if (g_timingMetrics && g_cfg.audio)
        Log("sound214 slow=%lu quick=%lu gaps20=%lu low=%lu maxUs=%lu endMs=%lu pollUs=%lu changes=%lu",
            (u32)g_sound.slow, (u32)g_sound.quick, (u32)g_sound.holes, (u32)g_sound.nearSilent,
            (u32)g_sound.peakGap, (u32)g_sound.peakAt, (u32)g_sound.peakPoll, (u32)g_sound.peakTicks);
    if (g_mapPlay || g_idleProbe)
        Log("budget214 map=%u idle=%u new=%u softSec=%lu hard=%lu held=%lu extra=%lu predicted=%lu backlog=%lu quiet=%lu probes=%lu input=%lu flat=%lu room=%lu pollMs=%lu pollKB=%lu",
            (unsigned)g_mapPlay, (unsigned)g_idleProbe, (unsigned)g_idleFast,
            (u32)g_budget.economy, (u32)g_budget.hard, (u32)g_budget.held, (u32)g_budget.debt,
            (u32)g_budget.forecast, (u32)g_budget.backlog, (u32)g_budget.saves, (u32)g_budget.probes,
            (u32)g_budget.wakes, g_solidFrames, g_extraRoom, g_slowPollAt, g_slowPollKB);
    if (g_timingMetrics) Log("wake211 late2=%lu peakUs=%lu", g_wakeLate, g_wakePeak);
    if ((g_bgrPair || g_smashPair) && g_bottomDelta) {
        Log("play213 smash=%u ref=%lu guardSec=%lu first=%lu transitions=%lu cadence=%lu quiet=%lu pressure=%lu lateTake=%lu io=%lu",
            (unsigned)g_smashPair, (u32)g_map.baseline, (u32)g_map.guarded, (u32)g_map.firstGuard,
            (u32)g_map.transitions, (u32)g_map.cadence, (u32)g_map.quiet, (u32)g_map.pressure,
            (u32)g_map.recovered, g_io.events);
        Log("delta212 tries=%lu patches=%lu keys=%lu rejected=%lu savedKB=%llu packUs=%llu peakUs=%lu slow=%lu breaks=%lu",
            (u32)g_delta.attempts, (u32)g_delta.patches, (u32)g_delta.keys, (u32)g_delta.rejected,
            (u64)(g_delta.saved / KB), (u64)g_delta.totalUs, (u32)g_delta.peakUs, (u32)g_delta.slow,
            (u32)g_delta.breaks);
        for (u32 i = 0; i < g_lastGapN; ++i)
            Log("gap212 endMs=%lu gapUs=%lu queuedKB=%lu bottomBytes=%lu",
                g_lastGaps[i].at, g_lastGaps[i].gap, g_lastGaps[i].kb, g_lastGaps[i].cost);
        Log("map211 ref=%lu guardSec=%lu forecast=%lu shifted=%lu earlyInfo=%lu events=%lu",
            (u32)g_map.baseline, (u32)g_map.guarded, (u32)g_map.forecast, (u32)g_map.shifted,
            g_io.earlyInfo, g_io.events);
        Log("first20s211 delta=%lu initial=%lu motion=%lu tight=%lu busy=%lu other=%lu",
            (u32)g_sparse.reasons[0], (u32)g_sparse.reasons[1], (u32)g_sparse.reasons[2],
            (u32)g_sparse.reasons[3], (u32)g_sparse.reasons[4], (u32)g_sparse.reasons[5]);
        Log("sparse211 activity=%lu/%lu/%lu/%lu runs=%lu sparse=%lu cols=%lu full=%lu oldUs=%lu/%lu newUs=%lu/%lu off=%u",
            (u32)g_sparse.activity[0], (u32)g_sparse.activity[1], (u32)g_sparse.activity[2], (u32)g_sparse.activity[3],
            (u32)g_sparse.runs, (u32)g_sparse.sparse, (u32)g_sparse.columns, (u32)g_sparse.full,
            (u32)g_sparse.us[0], (u32)g_sparse.n[0], (u32)g_sparse.us[1], (u32)g_sparse.n[1], g_sparse.disabled);
        /* Bounded output even on a persistently slow card. */
        for (u32 i = 0; i < g_io.events && i < 64;) {
            char line[128];
            u32 n = 0;
            do {
                n += snprintf(line + n, sizeof(line) - n, " %c%lu+%lu", "WIL"[g_io.timeline[i].kind],
                              g_io.timeline[i].at, g_io.timeline[i].ms);
                ++i;
            } while (n < sizeof(line) - 24 && i < g_io.events && i < 64);
            Log("io211%s", line);
        }
    }
    Log("queue217 dmaObservedUs=%lu/%lu readyUs=%lu/%lu ready50=%lu/%lu stale=%lu/%lu heldRef=%lu",
        g_dmaPeak[0], g_dmaPeak[1], g_readyPeak[0], g_readyPeak[1], g_readySlow[0], g_readySlow[1],
        g_stale[0], g_stale[1], g_refHeld);
    Log("extent217 slow65=%lu nextMB=%lu", g_io.slowGrows, g_io.step);
    for (u32 j = 0; j < g_io.slowGrows && j < 16; j++) {
        const GrowSample *s = &g_io.samples[j];
        Log("grow217 atMs=%lu ms=%lu addMB=%lu fillKB=%lu", s->at, s->ms, s->mb, s->kb);
    }
    Log("compact216 bottom=%u xr=%lu keys=%lu bytes=%lu switches=%lu misses=%lu cardSkips=%lu relief=%lu blockedMs=%lu audioPeak=%lu/%lu",
        (unsigned)g_bottomDelta, g_compact.frames, g_compact.keys, (u32)g_compact.bytes, g_compact.switches,
        g_compact.rejected, g_cardSkips, g_cardRelief, g_cardWorst, g_audioPeak, aq ? g_aqCap : 0ul);
    for (u32 i = 0; i < 8 && g_windows[i].sec; ++i)
        Log("dip212 end=%lu swaps=%lu wakeTotal=%lu endKB=%lu", g_windows[i].sec,
            g_windows[i].swaps, g_windows[i].late, g_windows[i].fill);
    for (u32 j = 0; j < g_sourceN; ++j) {
        const SourceWindow prev = j ? g_source[j-1] : (SourceWindow){0};
        const SourceWindow v = g_source[j];
        Log("src219 end=%lu swaps=%lu gap50=%lu late12=%lu", (j+1u)*6u,
            v.swaps-prev.swaps, v.gaps-prev.gaps, v.late-prev.late);
    }
    for (u32 j = 0; j < g_flowN; ++j) {
        const FlowSample *v = &g_flow[j];
        Log("flow216 ms=%lu swaps=%lu/%lu frames=%lu/%lu KB=%lu drops=%lu skipped=%lu peakKB=%lu",
            v->ms, v->swaps[0], v->swaps[1], v->frames[0], v->frames[1], v->kb, v->drops, v->skipped, v->peak);
    }
#endif
    Log("IO: spaceQueries=%lu spaceMaxUs=%lu recoveryMaxUs=%lu recoveryErrors=%lu logMaxUs=%lu reservedMB=%lu lowSpace=%u",
        g_freeChecks, g_freeMaxUs, g_infoMaxUs, g_infoFailures, g_logMaxUs, (u32)(g_allocated / MB), (unsigned)g_sdStop);
    C420hBenchEnd(seconds);
    if (g_testVar)
        IdleProbe("recording ends");
    Log("recording %s: %s, %lu s, %llu KB, frames %lu + %lu, dropped %lu, throttled %lu, ring max %lu KB, "
        "file grown %lu times (max %lu ms), audio frames %lu (ring full %lu, queue full %lu, still-writing polls %lu, both-changed %lu, poll gap max %lu us, gaps > 4 ms %lu), "
        "DSP snapshots %lu, DSP off polls %lu, DSP cache rc %08lX, write rc %08lX, rename rc %08lX, reason: %s",
        skipped ? "not kept (skip_short)" : g_savedOk ? "saved" : "failed", name, seconds, g_written / KB, g_shared.framesTop, g_shared.framesBot, g_dropped, g_throttled,
        g_ringMax / KB, g_growCount, g_growMaxMs, g_audioFrames, g_audioDropped, g_audioQueueFull, g_audioUnstable, g_audioBoth, g_audioMaxGapUs, g_audioGapsOver4ms,
        g_dspSnaps, g_dspOffPolls, (u32)g_dspCacheRc, (u32)g_writeRc, (u32)rn, why);
    if (g_cfg.audio)
        Log("audio: DSP counters %04X/%04X -> %04X/%04X, changed in %lu polls; no new frame for 1 s (silence or a stall) %lu times, the last "
            "frame %lu ms before the end; DSP state while off: last %02X, any %02X",
            g_dspCntFirst[0], g_dspCntFirst[1], g_dspCntPrev[0], g_dspCntPrev[1], g_dspCntChanges, g_audioStalls,
            g_audioLastFrameTick && TicksToUs64(g_audioLastFrameTick - g_recStartTick) < endUs ?
                (u32)((endUs - TicksToUs64(g_audioLastFrameTick - g_recStartTick)) / 1000u) : 0, g_dspOffLast, g_dspOffOr);
    {
        /* the card's speed while it wrote (throttling means it was slower than the video) */
        const u64 us = g_writeTicks / (SYSCLOCK_ARM11 / 1000000u);
        Log("SD writes: %llu KB at %lu KB/s while writing, slowest block %lu ms; video %lu KB/s on average",
            g_written / KB, us ? (u32)(g_written * 1000000ull / us / KB) : 0, g_writeMaxMs,
            seconds ? (u32)(g_written / KB / seconds) : 0);
        LogWriteGrow();
    }
    if (ringDropped)
        Log("  file cut at %llu KB: the part not yet on the SD was dropped for HOME", dropFrom / KB);
    {
        const u32 packed = g_huffFrames + g_huffBusy, packUs = TicksToUs(g_packTicks);
        Log("compression: Q565 %lu + %lu frames (%llu KB, %lu not smaller, %lu left to XR32: converter behind)",
            g_intraFrames[0], g_intraFrames[1], g_intraBytes / KB, g_intraMiss, g_intraBusy);
        Log("compression: %s, %lu staging buffers, Huffman %lu frames (%lu kept as XR32, %lu skipped: converter "
            "waiting) %llu -> %llu KB (%lu%%), packer %lu us a frame; ring %lu KB + overhang %lu KB, write block %lu KB%s; "
            "maybe-torn frames %lu / %lu",
            AB_NAMES[g_abVariant], g_stageN, g_huffFrames, g_huffKept, g_huffBusy, g_huffIn / KB, g_huffOut / KB,
            g_huffIn ? (u32)(g_huffOut * 100u / g_huffIn) : 0u, packed ? packUs / packed : 0u, g_ringSize / KB,
            g_ringOver / KB, g_block / KB, g_writeFlags ? "" : " (no flush)", g_torn[0], g_torn[1]);
#define AVG(sum, n) ((n) ? (u32)((sum) / (n)) : 0u)
        {
            /* the game's own pace next to the recording's: how far the recording is from the game */
            u32 gameX10[2], recX10[2];
            for (int sc = 0; sc < 2; sc++)
            {
                const Track *t = &g_track[sc];
                gameX10[sc] = t->swaps > 1u && t->swapsUs ? (u32)((u64)(t->swaps - 1u) * 10000000ull / t->swapsUs) : 0u;
                const u32 frames = sc ? g_shared.framesBot : g_shared.framesTop;
                recX10[sc] = endUs ? (u32)((u64)frames * 10000000ull / endUs) : 0u;
            }
            Log("pace: the game showed %lu.%lu / %lu.%lu frames a second (top / bottom swaps), recorded %lu.%lu / %lu.%lu; "
                "frame times on the refresh grid; fps %lu set, %lu at the end (%lu steps down, %lu up)",
                gameX10[0] / 10u, gameX10[0] % 10u, gameX10[1] / 10u, gameX10[1] % 10u, recX10[0] / 10u, recX10[0] % 10u,
                recX10[1] / 10u, recX10[1] % 10u, g_cfg.fps, g_fpsCap, g_fpsLowered, g_fpsRaised);
        }
        Log("repeated frames (a measurement): top %lu of %lu the same as the frame before (%llu ms encoding them), %lu "
            "read from the same framebuffer address as the last (%lu of those the same); bottom %lu of %lu (%llu ms), "
            "%lu same address (%lu the same)",
            g_sameFrames[0], g_seenFrames[0], g_sameUs[0] / 1000u, g_samePa[0], g_samePaSame[0], g_sameFrames[1],
            g_seenFrames[1], g_sameUs[1] / 1000u, g_samePa[1], g_samePaSame[1]);
        Log("codecs: C420 %s, %lu + %lu frames (top / bottom), %lu from BGR8 in ARM assembly, %lu switches; XR32 from BGR8 through ARM columns %lu; encode XR32 %lu / %lu us (%lu + %lu frames), "
            "C420 %lu / %lu us; capture to encode %lu / %lu ms on average, longest %lu / %lu ms",
            g_c420On ? "on" : "off", g_c420Frames[0], g_c420Frames[1], g_c420ArmFrames, g_c420Switches, g_colArmFrames,
            AVG(g_codecUs[0][0], g_codecN[0][0]), AVG(g_codecUs[0][1], g_codecN[0][1]), g_codecN[0][0], g_codecN[0][1],
            AVG(g_codecUs[1][0], g_codecN[1][0]), AVG(g_codecUs[1][1], g_codecN[1][1]),
            AVG(g_waitUs[0], g_waitN[0]) / 1000u, AVG(g_waitUs[1], g_waitN[1]) / 1000u,
            g_waitMaxUs[0] / 1000u, g_waitMaxUs[1] / 1000u);
        if (g_paced)
            Log("pacer: frames kept at the end %lu%% / %lu%% (top / bottom), cut %lu on average, most %lu of %u; "
                "%lu of %lu steps by the converter's backlog",
                PaceRate(0) * 100u / PACE_FULL, PaceRate(1) * 100u / PACE_FULL, AVG(g_paceCutSum, g_paceTicks), g_paceCutMax,
                PACE_CUT_MAX, g_paceByBacklog, g_paceTicks);
        else
            Log("pacer: off (throttle steps at %u%% and %u%%)", THROTTLE_PCT, THROTTLE_HARD_PCT);
#undef AVG
    }
    LogDrops();
    Log("battery %u%% -> %u%% (%lu -> %lu mV%s) in %lu s", g_batStart.pct, batEnd.pct, g_batStart.mv, batEnd.mv,
        g_batStart.charger || batEnd.charger ? ", ON THE CHARGER" : "", seconds);
    CoresFlush();
    CpuBoost(false);
    SetBoost(false, "recording stopped");
    if (g_savedOk)
    {
        snprintf((char *)g_shared.lastFile, sizeof(g_shared.lastFile), "%s", name);
        g_shared.files++;
    }
    if (R_FAILED(g_writeRc) || R_FAILED(rn))
        g_shared.lastError = R_FAILED(g_writeRc) ? g_writeRc : rn;

    DualOff();
    g_ring = NULL;
    g_stageN = 0;   /* the stages are empty (waited for above) */
    g_ringOver = 0;
    g_ringMirror = false;   /* the mapping stays for the game's next recordings; UnmapPluginMemory removes it */
    BigFreeAll();
    g_appPid = g_appBase = 0;
    g_convHold = false;
    g_shared.state = REC_STATE_IDLE;
    if (R_FAILED(g_shared.lastError))
        LED_SIGNAL(LED_EV_ERROR);
    else if (skipped)
    {
        g_ledSeqLen = 0;
        LedOff();   /* no "saved" light: it just goes out */
    }
    else
        LED_SIGNAL(LED_EV_SAVED);
    /* A light recording's game is a heavy one: longer. Else the next recording should find its file
       (2.1.0 made it at once); HOME pressed meanwhile holds it anyway (HomeEvent). */
    const u32 rest = REC_OLD30 == 2 && !g_lite ? 20u : 60u;
    Log("stop: %llu ms to idle, next file deferred %lu s", (TicksToUs64(Ticks() - g_recStartTick) - endUs) / 1000u, rest);
    g_logHold = holdWas;
    if (!holdWas) LogFlush();
    /* Do not race a return to HOME or the post-recording control sample.
       A manual restart can still make its own file immediately. */
    g_nextAfter = Ticks() + (u64)rest * SYSCLOCK_ARM11;
    if (g_savedOk || skipped)
        PrepareNext();
}

/* The app says why a recording stopped when it is opened next (recorder_take_system_stop). */
static void WriteSystemStop(bool gameClosed)
{
    Handle f = 0;
    const FS_Path p = fsMakePath(PATH_ASCII, STOPPED_FS);
    FSUSER_DeleteFile(g_sd, p);
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        return;
    u32 done = 0;
    char what[64];
    /* "game": an extended-memory game closed and rebooted the Old 3DS back to HOME */
    snprintf(what, sizeof(what), "%s%s", (const char *)g_shared.lastFile, gameClosed ? "\ngame" : "");
    FSFILE_Write(f, &done, 0, what, strlen(what), FS_WRITE_FLUSH);
    FSFILE_Close(f);
}
