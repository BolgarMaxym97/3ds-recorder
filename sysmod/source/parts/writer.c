/* main.c, part: the writer thread.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ writer */

static void WriteInfo(void);

/* Where the stream's byte `at` goes in the file. The replay buffer's file is a ring of REPLAY_BYTES
   (a multiple of every write block, and writes start at multiples of the block: none crosses its end). */
static u64 FileOffset(u64 at)
{
    return g_replay ? REPLAY_DATA_OFF + at % REPLAY_BYTES : at;
}

/* The writer owns the free-space snapshot. No synchronous filesystem
   calls from the capture loop. Space inside an allocated file is already
   paid for; query near its end and always before another allocation. */
typedef struct { u32 at, ms, mb, kb; } GrowSample;
typedef struct {
    u32 slow, worstAt, worstKB, growAt, early;
    bool pairSlow;
#if REC_OLD30 == 2
    u32 events, earlyInfo, markerUs, slowPairs;
    bool pendingMarker;
    struct { u32 at, ms, kind; } timeline[64];
    bool fixedStall;
    u32 step, fast, slowGrows;
    GrowSample samples[16];
    struct { u32 at, ms, beforeKB, afterKB; } stalls[8];
#endif
} WriterTiming;
static WriterTiming g_io;
#if REC_OLD30 == 2
static void WriterEvent(u64 tick, u32 ms, u32 kind)
{
    if ((!g_bgrPair && !g_smashPair) || !g_bottomDelta) return;
    const u32 i = g_io.events++;
    if (i >= 64) return;
    g_io.timeline[i].at = (u32)(TicksToUs64(tick - g_recStartTick) / 1000);
    g_io.timeline[i].ms = ms;
    g_io.timeline[i].kind = kind;
}
#endif
static volatile bool g_sdStop;
static bool g_noGrowth;
static u32 g_freeChecks, g_freeMaxUs, g_infoMaxUs, g_infoFailures, g_logMaxUs;
static u64 g_checkedExtent, g_lastInfoTick;
/* For a normal-memory Replay handoff the writer can flush the marker
   while the first frames accumulate. No media byte may reach NEXT_FS
   before this barrier, including an immediate stop before one block. */
static void WriterMarker(void)
{
#if REC_OLD30 == 2
    if (g_io.pendingMarker) {
        const u64 start = Ticks();
        WriteInfo();
        g_io.markerUs = TicksToUs(Ticks() - start);
        g_io.pendingMarker = false;
    }
#endif
}

static u32 WriterSpace(void)
{
    const u64 start = Ticks();
    const u32 mb = SdFreeMb();
    const u32 us = TicksToUs(Ticks() - start);
    if (us > g_freeMaxUs) g_freeMaxUs = us;
    g_freeChecks++;
    if (mb != UINT32_MAX) g_shared.sdFreeMb = mb;
    return mb;
}

static Result WriterGrow(u64 required)
{
    if (g_replay || required <= g_allocated) return 0;
    const u32 mb = WriterSpace();
    u32 chunk = CHUNK_ALLOC / MB;
#if REC_OLD30 == 2
    const bool small = g_block == 128u * KB;
    if (small) {
        /* On cards with a long fixed allocation stall, issuing
           repeated 4 MiB requests can be worse than one large request. */
        chunk = g_io.step ? g_io.step : 16;
        const u64 need = (required - g_allocated - 1) / MB + 1;
        if (need > UINT32_MAX) return (Result)0xE0000001;
        if (chunk < need) chunk = (u32)need;
    }
    const u32 kb = (u32)((__atomic_load_n(&g_w, __ATOMIC_ACQUIRE) - g_r) / KB);
#endif
    const u32 add = growth_mb(mb, MIN_SD_FREE_MB, chunk);
    const u64 next = g_allocated + (u64)add * MB;
    if (required > next) return (Result)0xE0000001;
    const u64 t0 = Ticks();
    const Result rc = FSFILE_SetSize(g_file, next);
    if (R_FAILED(rc)) return rc;
    g_allocated = next;
    g_checkedExtent = next;
    if (mb != UINT32_MAX) {
        g_shared.sdFreeMb = mb - add;
        if (mb - add < MIN_SD_FREE_MB + 16u) g_noGrowth = true;
    }
    const u32 ms = TicksToUs(Ticks() - t0) / 1000u;
    g_growCount++;
#if REC_OLD30 == 2
    if (small) {
        if (ms >= 350) g_io.fixedStall = true;
        g_io.step = g_io.fixedStall ? 32u : next_extent_mb(g_io.step ? g_io.step : 16, ms, &g_io.fast);
    }
    if (ms >= 65 && g_io.slowGrows++ < 16)
        g_io.samples[g_io.slowGrows - 1] = (GrowSample){
            (u32)(TicksToUs64(t0 - g_recStartTick) / 1000u), ms, add, kb };
#endif
    if (ms > g_growMaxMs) {
        g_growMaxMs = ms;
        g_io.growAt = (u32)(TicksToUs64(t0 - g_recStartTick) / 1000u);
    }
    return 0;
}

static void WriterMain(void *arg)
{
    (void)arg;
    u64 lastLog = 0;
    for (;;)
    {
        g_writerBusy = true;
        if (!g_writerActive)
        {
            g_writerBusy = false;
            svcSleepThread(20 * 1000 * 1000);
            continue;
        }
        if (g_powerOffQuiet) {
            g_writerBusy = false;
            svcSleepThread(4 * 1000 * 1000);
            continue;
        }
        WriterMarker();
        const u64 w = __atomic_load_n(&g_w, __ATOMIC_ACQUIRE);
        const u64 avail = w - g_r;
        if (avail < g_block)
        {
#if REC_OLD30 == 2
            const bool wake = g_bottomDelta || g_captureBudget.replayPair;
#endif
            g_writerBusy = false;
#if REC_OLD30 == 2
            if (wake) LightEvent_WaitTimeout(&g_writerEvent, 4000000ull);
            else
#endif
                svcSleepThread(4 * 1000 * 1000);
            continue;
        }
        u32 batch = g_block;
#if REC_OLD30 == 2
        const bool newPair = g_fastPair && !g_io.pairSlow && avail >= 3ull * batch && g_ringSize >= 8u * MB;
        if (((g_old30 && g_pairOn) || newPair) && !g_replay && !g_cfg.sdLimitKb && g_allocated >= g_written &&
            pace_pair(batch, avail, g_ringSize - (u32)(g_r % g_ringSize), g_allocated - g_written))
        {
            batch *= 2;
            g_pairs++;
        }
#endif
        if (R_SUCCEEDED(g_writeRc))
        {
            if (!g_replay && g_checkedExtent != g_allocated && g_written + CHUNK_ALLOC >= g_allocated)
            {
                g_checkedExtent = g_allocated;
                const u32 mb = WriterSpace();
                if (mb != UINT32_MAX && mb < MIN_SD_FREE_MB + 16u) g_noGrowth = true;
            }
            /* Leave room to drain queued frames even on a low-space stop.
               Do not immediately stop a newly allocated 16 MiB file. */
            if (!g_replay && g_noGrowth && w + 4ull * MB >= g_allocated)
                g_sdStop = true;
            g_writeRc = WriterGrow(g_written + batch);
            if (R_FAILED(g_writeRc)) continue;
            u32 done = 0;
            const u32 grow0 = g_growing, growSteps0 = g_growSteps;
            const u64 w0 = Ticks();
            g_writeRc = FSFILE_Write(g_file, &done, FileOffset(g_written), g_ring + (g_r % g_ringSize), batch, g_writeFlags);
            g_writeRc = checked_write(g_writeRc, done, batch);
            g_written += done;
            if (g_cfg.sdLimitKb)
            {
                /* test: a slow card (the block takes at least as long as at sdLimitKb KB/s) */
                const u32 wantUs = (u32)((u64)batch * 1000000u / ((u64)g_cfg.sdLimitKb * KB));
                const u32 tookUs = TicksToUs(Ticks() - w0);
                if (tookUs < wantUs)
                    svcSleepThread((s64)(wantUs - tookUs) * 1000);
            }
            const u64 now = Ticks();
            g_writeTicks += now - w0;
            const u32 wms = TicksToUs(now - w0) / 1000u;
#if REC_OLD30 == 2
            if (g_old30) g_sdBusyMs += wms;
#endif
            /* a file being made grew while this block waited for the card */
            const u32 grow = grow0 ? grow0 : g_growing ? g_growing : g_growSteps != growSteps0 ? g_growLast : 0u;
            if (grow)
            {
                g_writeGrowBlocks++;
                g_writeGrowMs += wms;
            }
#if REC_OLD30 == 2
            if (wms >= 80) WriterEvent(w0, wms, 0);
            if (wms >= 80 && g_io.slow < 8) {
                const u32 i = g_io.slow;
                g_io.stalls[i].at = TicksToUs64(w0 - g_recStartTick) / 1000u;
                g_io.stalls[i].ms = wms;
                g_io.stalls[i].beforeKB = avail / KB;
                g_io.stalls[i].afterKB = (__atomic_load_n(&g_w, __ATOMIC_ACQUIRE) - g_r - batch) / KB;
            }
#endif
            if (wms >= 80) g_io.slow++;
            if (batch > g_block && wms >= 250) g_io.pairSlow = true;
#if REC_OLD30 == 2
            /* Fast dual-screen New 3DS: stop batching on repeatedly
               expensive 1 MiB writes, even below the hard cutoff. */
            if (g_fastPair && batch > g_block) {
                if (wms >= 180) {
                    if (++g_io.slowPairs >= 2) g_io.pairSlow = true;
                } else g_io.slowPairs = 0;
            }
#endif
            if (wms > g_writeMaxMs)
            {
                g_writeMaxMs = wms;
                g_writeMaxGrow = grow;
                g_io.worstAt = (u32)(TicksToUs64(w0 - g_recStartTick) / 1000u);
                g_io.worstKB = batch / KB;
            }
            /* The DMA source is no longer in use. Return this block before
               metadata I/O, especially on a six-block plugin ring. Stop still
               waits for g_writerBusy through both operations. */
            __atomic_store_n(&g_r, g_r + batch, __ATOMIC_RELEASE);
            /* Recovery takes priority. Never stack a log flush on the same
               block. Do not postpone the recovery checkpoint under load. */
            const u64 due = (u64)INFO_EVERY_US * (SYSCLOCK_ARM11 / 1000000u);
            bool checkpoint = now - g_lastInfoTick > due;
#if REC_OLD30 == 2
            const bool early = !checkpoint && (g_bgrPair || g_smashPair) && g_bottomDelta && wms < 50 &&
                               now - g_lastInfoTick >= due * 9 / 10 &&
                               __atomic_load_n(&g_w, __ATOMIC_ACQUIRE) - g_r < g_block / 2u;
            checkpoint |= early;
#endif
            if (R_SUCCEEDED(g_writeRc) && g_recording && g_infoFile && !g_powerOffQuiet && checkpoint)
            {
                g_lastInfoTick = now;
                WriteInfo();
                const u32 us = TicksToUs(Ticks() - now);
#if REC_OLD30 == 2
                g_io.earlyInfo += early;
                WriterEvent(now, us / 1000, 1);
#endif
                if (us > g_infoMaxUs) g_infoMaxUs = us;
            }
            /* A small ring cannot absorb a long allocation plus a queued block.
               Grow just after draining it, up to 2 MiB early. A failed
               speculative extension leaves the existing extent writable. */
            else if (g_block == 128u * KB && g_recording && !g_replay && !g_powerOffQuiet &&
                     R_SUCCEEDED(g_writeRc) && !g_noGrowth && g_allocated >= g_written &&
                     g_allocated - g_written <= (REC_OLD30 == 2 ? 2u : 1u) * MB &&
                     __atomic_load_n(&g_w, __ATOMIC_ACQUIRE) - g_r < g_block / 2u)
            {
                if (R_FAILED(WriterGrow(g_allocated + 1u))) {
                    g_noGrowth = true;
                    g_sdStop = true;
                } else g_io.early++;
            }
            else if (R_SUCCEEDED(g_writeRc) && g_recording && !g_powerOffQuiet && g_logLen && now - lastLog > 2ull * SYSCLOCK_ARM11 &&
#if REC_OLD30 == 2
                     /* Leave routine diagnostics for stop, but retain
                        headroom for the end-of-recording report. */
                     ((!g_bgrPair && !g_smashPair) || !g_bottomDelta || g_logLen >= LOG_BUF / 4u) &&
#endif
                     ((__atomic_load_n(&g_w, __ATOMIC_ACQUIRE) - g_r <= g_ringSize / 4u &&
                       (!g_bottomDelta || (now - lastLog > 8ull * SYSCLOCK_ARM11 &&
                        __atomic_load_n(&g_w, __ATOMIC_ACQUIRE) - g_r < g_block / 2u))) ||
                      g_logLen >= LOG_BUF * 3u / 4u))
            {
                lastLog = now;
                LogFlush();
                const u32 us = TicksToUs(Ticks() - now);
#if REC_OLD30 == 2
                WriterEvent(now, us / 1000, 2);
#endif
                if (us > g_logMaxUs) g_logMaxUs = us;
            }
        }
        else
            __atomic_store_n(&g_r, g_r + batch, __ATOMIC_RELEASE);
        g_writerBusy = false;
    }
}

/* Final partial block, from the main thread once capture and converter are idle. */
static void WriterFlushTail(void)
{
    WriterMarker();
    /* in pieces that end where the ring in memory does (and the replay file's ring): after a card
       that stood still for long the tail can be more than a block, and one write of it read past
       the ring's end */
    while (g_w != g_r && R_SUCCEEDED(g_writeRc))
    {
        const u32 pos = (u32)(g_r % g_ringSize);
        u64 n = g_w - g_r;
        if (n > g_ringSize - pos)
            n = g_ringSize - pos;
        if (g_replay && n > REPLAY_BYTES - g_written % REPLAY_BYTES)
            n = REPLAY_BYTES - g_written % REPLAY_BYTES;
        u32 done = 0;
        g_writeRc = WriterGrow(g_written + n);
        if (R_FAILED(g_writeRc)) break;
        g_writeRc = FSFILE_Write(g_file, &done, FileOffset(g_written), g_ring + pos, (u32)n, FS_WRITE_FLUSH);
        g_written += done;
        g_writeRc = checked_write(g_writeRc, done, (u32)n);
        g_r += n;
    }
    g_r = g_w;
}
